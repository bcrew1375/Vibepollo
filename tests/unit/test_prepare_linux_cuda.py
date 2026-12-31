"""Exercise CUDA package setup, cache reuse and rejection without downloading CUDA."""
import hashlib
import io
import os
from pathlib import Path
import platform
import shutil
import subprocess
import tarfile
import tempfile
import unittest

SCRIPT = Path(__file__).resolve().parents[2] / "scripts" / "prepare-linux-cuda.sh"
BASH = shutil.which("bash") or r"C:\Program Files\Git\bin\bash.exe"
PACKAGES = ("nvcc", "cudart", "cuobjdump")
TARGET = "targets/sbsa-linux" if platform.machine() == "aarch64" else "targets/x86_64-linux"
PATCH = (
    f"--- a/cuda/{TARGET}/include/crt/header.h\n+++ b/cuda/{TARGET}/include/crt/header.h\n"
    "@@ -1 +1 @@\n-unpatched\n+patched\n"
)


def package(path, files):
    with tarfile.open(path, "w:xz") as archive:
        for name, (text, mode) in files.items():
            info = tarfile.TarInfo("package-1.0-archive/" + name)
            info.size, info.mode = len(text), mode
            archive.addfile(info, io.BytesIO(text.encode()))


class PrepareCudaTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        shutil.copyfile(SCRIPT, self.root / "prepare.sh")
        (self.root / "headers.patch").write_text(PATCH, encoding="utf-8", newline="\n")
        self.write_packages("12.9")

    def write_packages(self, release):
        package(self.root / "nvcc.tar.xz", {
            "bin/nvcc": (f'#!/bin/sh\necho "release {release}, V{release}.86"\n', 0o755),
            "include/crt/header.h": ("unpatched\n", 0o644),
            "lib/libnvptxcompiler_static.a": ("compiler library\n", 0o644),
            "nvvm/bin/cicc": ("device compiler\n", 0o755),
        })
        package(self.root / "cudart.tar.xz", {
            "include/cuda_runtime.h": ("runtime header\n", 0o644),
            "lib/libcudart_static.a": ("runtime library\n", 0o644),
        })
        package(self.root / "cuobjdump.tar.xz", {"bin/cuobjdump": ("#!/bin/sh\n", 0o755)})
        self.checksums = "".join(
            f"{hashlib.sha256((self.root / f'{name}.tar.xz').read_bytes()).hexdigest()}  {name}.tar.xz\n"
            for name in PACKAGES)

    def run_prepare(self):
        # makepkg verifies the archives before prepare().
        (self.root / "packages.sha256").write_text(self.checksums, encoding="utf-8", newline="\n")
        return subprocess.run(
            [BASH, "-c", "set -e; sha256sum --check packages.sha256; "
             "bash prepare.sh destination headers.patch nvcc.tar.xz cudart.tar.xz cuobjdump.tar.xz"],
            cwd=self.root, env=dict(os.environ, CUDA_CACHE_DIR="cache"), capture_output=True, text=True)

    def fresh_destination(self):
        # Git Bash may emulate ln with a directory copy on Windows.
        destination = self.root / "destination"
        if destination.is_dir() and not destination.is_symlink():
            shutil.rmtree(destination)
        else:
            destination.unlink()

    def test_packages_combine_into_the_full_toolkit_layout(self):
        result = self.run_prepare()
        self.assertEqual(result.returncode, 0, result.stderr)
        toolkit = self.root / "cache/toolkit"
        self.assertEqual((toolkit / TARGET / "include/crt/header.h").read_text(), "patched\n")
        for name in ("include/crt/header.h", "include/cuda_runtime.h", "lib/libcudart_static.a",
                     "lib64/libcudart_static.a", "lib64/libnvptxcompiler_static.a",
                     "nvvm/bin/cicc", "bin/cuobjdump", ".verified-recipe"):
            self.assertTrue((toolkit / name).is_file(), name)

    def test_cold_then_warm_reuses_verified_toolkit(self):
        self.assertEqual(self.run_prepare().returncode, 0)
        self.fresh_destination()
        warm = self.run_prepare()
        self.assertEqual(warm.returncode, 0, warm.stderr)
        self.assertIn("Reusing exact verified", warm.stdout)

    def test_changed_patch_or_package_rejects_cached_toolkit(self):
        self.assertEqual(self.run_prepare().returncode, 0)
        (self.root / "headers.patch").write_text(PATCH + "\n", encoding="utf-8", newline="\n")
        failure = self.run_prepare()
        self.assertNotEqual(failure.returncode, 0)
        self.assertIn("receipt mismatch", failure.stderr)
        (self.root / "headers.patch").write_text(PATCH, encoding="utf-8", newline="\n")
        self.write_packages("12.9.1")
        failure = self.run_prepare()
        self.assertNotEqual(failure.returncode, 0)
        self.assertIn("receipt mismatch", failure.stderr)

    def test_wrong_compiler_is_rejected(self):
        self.write_packages("13.0")
        self.assertNotEqual(self.run_prepare().returncode, 0)
        self.assertFalse((self.root / "cache/toolkit/.verified-recipe").exists())

    def test_wrong_cached_compiler_rejects_entry(self):
        self.assertEqual(self.run_prepare().returncode, 0)
        (self.root / "cache/toolkit/bin/nvcc").write_text('#!/bin/sh\necho "release 13.0"\n')
        failure = self.run_prepare()
        self.assertNotEqual(failure.returncode, 0)
        self.assertIn("receipt mismatch", failure.stderr)

    def test_modified_and_partial_packages_are_rejected_before_extraction(self):
        original = (self.root / "nvcc.tar.xz").read_bytes()
        for name, data in (("modified", original + b"tampered\n"), ("partial", original[:80])):
            with self.subTest(package=name):
                (self.root / "nvcc.tar.xz").write_bytes(data)
                result = self.run_prepare()
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("FAILED", result.stdout)
                self.assertFalse((self.root / "cache").exists())


if __name__ == "__main__":
    unittest.main()
