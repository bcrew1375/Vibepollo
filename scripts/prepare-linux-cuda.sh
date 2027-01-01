#!/bin/bash
set -euo pipefail
# Usage: prepare-linux-cuda.sh DESTINATION PATCH ARCHIVE...
# The archives are NVIDIA's separate CUDA packages. Together they hold what the
# build uses (nvcc, the runtime and cuobjdump) at a fraction of the full toolkit.
# makepkg already verifies the pinned archive checksums. Re-check them here to
# bind reuse to the actual archives, patch and host architecture, never a build dir.
destination=$1
patch_file=$(realpath "$2")
shift 2
recipe=$( { sha256sum "$@" "$patch_file" | cut -d' ' -f1; uname -m; } | sha256sum | cut -d' ' -f1)
toolkit=${CUDA_CACHE_DIR:-$destination}
if [[ -n "${CUDA_CACHE_DIR:-}" ]]; then
  toolkit="$CUDA_CACHE_DIR/toolkit"
fi
if [[ -f "$toolkit/.verified-recipe" ]] &&
   [[ "$(cat "$toolkit/.verified-recipe")" == "$recipe" ]] &&
   "$toolkit/bin/nvcc" --version | grep -Fq 'release 12.9,'; then
  echo 'Reusing exact verified CUDA toolkit'
else
  # A mismatched entry fails instead of silently reusing incompatible headers.
  if [[ -e "$toolkit/.verified-recipe" ]]; then
    echo 'CUDA cache receipt mismatch; use a fresh cache namespace' >&2
    exit 1
  fi
  case "$(uname -m)" in
    aarch64) target=targets/sbsa-linux ;;
    *) target=targets/x86_64-linux ;;
  esac
  # Same layout as the full toolkit, which the patch and nvcc expect.
  mkdir -p "$toolkit/$target/include" "$toolkit/$target/lib"
  ln -sfn "$target/include" "$toolkit/include"
  ln -sfn "$target/lib" "$toolkit/lib"
  ln -sfn "$target/lib" "$toolkit/lib64"
  for archive in "$@"; do
    tar -xf "$archive" -C "$toolkit" --strip-components=1 --keep-directory-symlink --no-same-owner
  done
  patch -p2 --forward --directory="$toolkit" < "$patch_file"
  "$toolkit/bin/nvcc" --version | grep -Fq 'release 12.9,'
  printf '%s\n' "$recipe" > "$toolkit/.verified-recipe"
fi
if [[ "$toolkit" != "$destination" ]]; then
  if [[ ! -L "$destination" ]] || [[ "$(readlink "$destination")" != "$toolkit" ]]; then
    ln -s "$toolkit" "$destination"
  fi
fi
