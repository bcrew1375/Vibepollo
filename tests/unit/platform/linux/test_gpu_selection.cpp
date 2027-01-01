#include "src/platform/linux/encoder_probe_process.h"
#include "src/platform/linux/gpu_fence.h"

#include <array>
#include <cstdlib>
#include <gtest/gtest.h>
#include <sys/stat.h>

using platf::gpu_selection::kind_e;
using platf::gpu_selection::vulkan_without_nvidia_t;

namespace {
  constexpr const char *disable = "VK_LOADER_DRIVERS_DISABLE";

  class GpuSelection: public testing::Test {
  protected:
    std::filesystem::path root;

    void SetUp() override {
      char path[] = "/tmp/vibepollo-gpu-selection-XXXXXX";
      const auto created = mkdtemp(path);
      ASSERT_NE(created, nullptr);
      root = std::filesystem::canonical(created);
      std::filesystem::create_directories(root / "class");
      std::filesystem::create_directories(root / "dri/by-path");
      gpu("renderD128", "0000:00:02.0", "0x8086");
      gpu("renderD129", "0000:01:00.0", "0x10de");
      gpu("renderD130", "0000:09:00.0", "0x10de");
    }

    void TearDown() override {
      std::filesystem::remove_all(root);
    }

    void gpu(const std::string &node, const std::string &address, const std::string &vendor) {
      const auto device = root / "devices" / address;
      std::filesystem::create_directories(device);
      std::ofstream(device / "vendor") << vendor << '\n';
      std::filesystem::create_directories(root / "class" / node);
      std::filesystem::create_directory_symlink(device, root / "class" / node / "device");
      // Opening it would block on this FIFO: a selection may only be looked up.
      ASSERT_EQ(mkfifo((root / "dri" / node).c_str(), 0600), 0);
      std::filesystem::create_symlink("../" + node, root / "dri/by-path" / ("pci-" + address + "-render"));
    }

    platf::gpu_selection::selection_t resolve(const std::string &name) {
      return platf::gpu_selection::resolve(name, root / "class");
    }
  };
}  // namespace

TEST_F(GpuSelection, IntelNeedsNoNvidiaLibraries) {
  const auto selected = resolve((root / "dri/renderD128").string());
  EXPECT_EQ(selected.kind, kind_e::other);
  EXPECT_EQ(selected.pci_address, "0000:00:02.0");
  EXPECT_TRUE(selected.avoids_nvidia());
}

TEST_F(GpuSelection, EitherNvidiaGpuIsIdentifiedByItsAddress) {
  const auto first = resolve((root / "dri/renderD129").string());
  const auto second = resolve((root / "dri/by-path/pci-0000:09:00.0-render").string());
  EXPECT_EQ(first.kind, kind_e::nvidia);
  EXPECT_EQ(first.pci_address, "0000:01:00.0");
  EXPECT_EQ(second.kind, kind_e::nvidia);
  EXPECT_EQ(second.pci_address, "0000:09:00.0");
  EXPECT_FALSE(second.avoids_nvidia());
}

TEST_F(GpuSelection, AutomaticAndNamedAdaptersAreUnrestricted) {
  EXPECT_FALSE(resolve("").avoids_nvidia());
  EXPECT_FALSE(resolve("GeForce").avoids_nvidia());
  EXPECT_EQ(resolve("0").kind, kind_e::automatic);
}

TEST_F(GpuSelection, AMissingGpuIsNotReplacedByAnNvidiaOne) {
  const auto selected = resolve((root / "dri/renderD131").string());
  EXPECT_EQ(selected.kind, kind_e::missing);
  EXPECT_TRUE(selected.avoids_nvidia());
}

TEST_F(GpuSelection, ANodeWithoutPciIdentityIsUnrestricted) {
  std::filesystem::remove(root / "devices/0000:00:02.0/vendor");
  EXPECT_EQ(resolve((root / "dri/renderD128").string()).kind, kind_e::automatic);
}

TEST(VulkanWithoutNvidia, AppliesOnlyInScope) {
  unsetenv(disable);
  {
    vulkan_without_nvidia_t scope {true};
    EXPECT_STREQ(std::getenv(disable), "*nvidia*");
  }
  EXPECT_EQ(std::getenv(disable), nullptr);
  {
    vulkan_without_nvidia_t scope {false};
    EXPECT_EQ(std::getenv(disable), nullptr);
  }
}

TEST(VulkanWithoutNvidia, KeepsTheUsersOwnDriverChoice) {
  setenv("VK_DRIVER_FILES", "/usr/share/vulkan/icd.d/mine.json", 1);
  {
    vulkan_without_nvidia_t scope {true};
    EXPECT_EQ(std::getenv(disable), nullptr);
  }
  unsetenv("VK_DRIVER_FILES");
  setenv(disable, "mine*", 1);
  {
    vulkan_without_nvidia_t scope {true};
    EXPECT_STREQ(std::getenv(disable), "mine*");
  }
  EXPECT_STREQ(std::getenv(disable), "mine*");
  unsetenv(disable);
}

TEST_F(GpuSelection, OnlyTheOtherNvidiaGpusAreRefused) {
  const auto driver = root / "nvidia";
  const auto pci = root / "pci";
  for (const auto &[address, minor, node] : {std::tuple {"0000:01:00.0", 0, "renderD129"}, std::tuple {"0000:09:00.0", 1, "renderD130"}}) {
    std::filesystem::create_directories(driver / address);
    std::ofstream(driver / address / "information") << "Model: \t\t NVIDIA GeForce RTX 3060\nIRQ:   \t\t 172\nDevice Minor: \t " << minor << '\n';
    std::filesystem::create_directories(pci / address / "drm" / node);
  }
  const auto gpus = platf::gpu_selection::nvidia_gpus(driver);
  ASSERT_EQ(gpus.size(), 2u);
  EXPECT_EQ(gpus[1].name, "NVIDIA GeForce RTX 3060");
  EXPECT_EQ(gpus[1].minor, 1);

  const auto refused = [&](const std::string &node, const std::vector<platf::gpu_selection::nvidia_gpu_t> &present) {
    return platf::gpu_selection::unselected_nvidia_nodes(resolve((root / "dri" / node).string()), present, pci);
  };
  EXPECT_EQ(refused("renderD129", gpus), (std::vector<std::filesystem::path> {"/dev/nvidia1", "/dev/dri/renderD130"}));
  EXPECT_EQ(refused("renderD130", gpus), (std::vector<std::filesystem::path> {"/dev/nvidia0", "/dev/dri/renderD129"}));
  EXPECT_TRUE(refused("renderD128", gpus).empty()) << "an Intel GPU says nothing about which NVIDIA GPU";
  EXPECT_TRUE(refused("renderD130", {gpus[1]}).empty()) << "nothing else to refuse";
  EXPECT_TRUE(refused("renderD130", {gpus[0]}).empty()) << "the driver doesn't run the selected GPU";
}

TEST(CardList, LeavesOutTheRefusedGpus) {
  namespace card_list = platf::gpu_selection::card_list;
  constexpr std::uint32_t first = 0x100, second = 0x900, end = 0xffffffff;
  const auto hidden = card_list::ids({"/dev/nvidia0", "/dev/dri/renderD129"}, {{"0000:01:00.0", "", 0}, {"0000:09:00.0", "", 1}});
  ASSERT_EQ(hidden, std::vector {first});

  const unsigned long direct = _IOWR('F', 0x2a, card_list::control_t);
  const unsigned long wrapped = _IOWR('F', 0xd3, card_list::wrapped_t);
  // Runs one answered request and returns the start of its list and of its flags.
  const auto ask = [&](std::uint32_t command, std::uint32_t size, unsigned long request, std::uint32_t status = 0) {
    std::array<std::uint32_t, 96> list;
    list.fill(end);
    list[0] = first;
    list[1] = second;
    std::fill(list.begin() + 64, list.end(), 0);
    list[64] = 7;
    list[65] = 8;
    card_list::control_t call {0, 0, command, 0, reinterpret_cast<std::uint64_t>(list.data()), size, status};
    card_list::wrapped_t outer {0x2a, sizeof(call), reinterpret_cast<std::uint64_t>(&call)};
    card_list::shorten(request, request == wrapped ? static_cast<void *>(&outer) : &call);
    return std::array {list[0], list[1], list[64], list[65]};
  };
  const std::array whole {first, second, 7u, 8u};

  EXPECT_EQ(ask(0x201, 128, direct), whole) << "nothing is hidden outside the fence";
  card_list::hidden = hidden;
  EXPECT_EQ(ask(0x201, 128, direct), (std::array {second, end, 7u, 8u}));
  EXPECT_EQ(ask(0x201, 128, wrapped), (std::array {second, end, 7u, 8u}));
  EXPECT_EQ(ask(0x214, 384, direct), (std::array {second, end, 8u, 0u}));
  EXPECT_EQ(ask(0x202, 128, direct), whole) << "another request";
  EXPECT_EQ(ask(0x201, 64, direct), whole) << "an unknown layout";
  EXPECT_EQ(ask(0x201, 128, direct, 1), whole) << "a failed request";
  EXPECT_EQ(ask(0x201, 128, _IOWR('G', 0x2a, card_list::control_t)), whole) << "another driver";
  card_list::hidden.clear();
}

TEST(GpuFence, RefusesOnlyItsOwnThreadAndItsChildren) {
  const auto opens = [](const char *path) {
    const int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd >= 0) {
      close(fd);
    }
    return fd >= 0;
  };
  int error = 0;
  const auto [zero, child, null] = platf::gpu_selection::without_nodes({"/dev/zero"}, [&] {
    bool child = true;
    std::thread {[&] {
      child = opens("/dev/zero");
    }}.join();
    return std::tuple {opens("/dev/zero"), child, opens("/dev/null")};
  }, [&](int failure) {
    error = failure;
  });
  EXPECT_TRUE(opens("/dev/zero")) << "the other threads keep it";
  if (error) {
    GTEST_SKIP() << "no Landlock here: " << std::strerror(error);
  }
  EXPECT_FALSE(zero);
  EXPECT_FALSE(child);
  EXPECT_TRUE(null);
}

namespace {
  std::optional<std::string> run_shell(const char *script, std::chrono::milliseconds timeout, bool cancelled = false) {
    std::string shell = "sh", option = "-c", text = script;
    char *arguments[] {shell.data(), option.data(), text.data(), nullptr};
    return platf::encoder_probe_process::run("/bin/sh", arguments, timeout, [cancelled] {
      return cancelled;
    });
  }
}  // namespace

TEST(EncoderProbeProcess, ReturnsWhatACompleteTestReported) {
  using namespace std::chrono_literals;
  EXPECT_EQ(run_shell("printf \"$METEOR_ENCODER_PROBE done\" >&3", 5s), "1 done");
  EXPECT_FALSE(platf::encoder_probe_process::is_child());
}

TEST(EncoderProbeProcess, GivesNothingForAFailedOrEndlessTest) {
  using namespace std::chrono_literals;
  EXPECT_EQ(run_shell("printf partial >&3; exit 1", 5s), std::nullopt);
  EXPECT_EQ(run_shell("printf partial >&3; kill -SEGV $$", 5s), std::nullopt);
  const auto started = std::chrono::steady_clock::now();
  EXPECT_EQ(run_shell("exec sleep 30", 200ms), std::nullopt);
  EXPECT_EQ(run_shell("exec sleep 30", 30s, true), std::nullopt);
  EXPECT_LT(std::chrono::steady_clock::now() - started, 5s);
}
