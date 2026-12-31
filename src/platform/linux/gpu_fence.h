/**
 * @file src/platform/linux/gpu_fence.h
 * @brief Keep NVIDIA's libraries off the NVIDIA GPUs the user didn't choose.
 *
 * NVML, CUDA and NVIDIA's Vulkan and EGL drivers open every GPU the kernel
 * driver runs, whichever one is used. They do without a GPU whose device files
 * they may not open, so they are opened from a thread that Landlock (Linux
 * 5.13) refuses those files. Threads it starts are refused them too; the rest
 * of the process isn't affected.
 *
 * NVENC opens them with every encoder session, so those are opened there too.
 * It also needs a second measure, see card_list.
 */
#pragma once

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <future>
#include <spawn.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <thread>
#include <type_traits>
#include <unistd.h>
#include <vector>

#include "gpu_selection.h"

extern char **environ;

namespace platf::gpu_selection {
  struct nvidia_gpu_t {
    std::string pci_address;  ///< dddd:bb:dd.f
    std::string name;
    int minor = -1;  ///< N in /dev/nvidiaN
  };

  /// The GPUs NVIDIA's kernel driver runs now; none is opened.
  inline std::vector<nvidia_gpu_t> nvidia_gpus(const std::filesystem::path &driver = "/proc/driver/nvidia/gpus") {
    std::vector<nvidia_gpu_t> gpus;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(driver, ec), end; !ec && it != end; it.increment(ec)) {
      nvidia_gpu_t gpu {it->path().filename().string(), {}, -1};
      std::ifstream information(it->path() / "information");
      for (std::string line; std::getline(information, line);) {
        const auto value = [&line](const std::string &key) -> std::string {
          const auto start = line.starts_with(key) ? line.find_first_not_of(" \t", key.size()) : std::string::npos;
          return start == std::string::npos ? std::string {} : line.substr(start);
        };
        if (const auto name = value("Model:"); !name.empty()) {
          gpu.name = name;
        } else if (const auto minor = value("Device Minor:"); !minor.empty()) {
          gpu.minor = std::atoi(minor.c_str());
        }
      }
      gpus.push_back(std::move(gpu));
    }
    std::ranges::sort(gpus, {}, &nvidia_gpu_t::pci_address);
    return gpus;
  }

  /// The device files of every NVIDIA GPU but the selected one. Empty unless
  /// an NVIDIA GPU is selected and NVIDIA's driver runs it.
  inline std::vector<std::filesystem::path> unselected_nvidia_nodes(
    const selection_t &selected,
    const std::vector<nvidia_gpu_t> &gpus,
    const std::filesystem::path &pci_devices = "/sys/bus/pci/devices"
  ) {
    std::vector<std::filesystem::path> nodes;
    if (selected.kind != kind_e::nvidia || std::ranges::find(gpus, selected.pci_address, &nvidia_gpu_t::pci_address) == gpus.end()) {
      return nodes;
    }
    for (const auto &gpu : gpus) {
      if (gpu.pci_address == selected.pci_address) {
        continue;
      }
      if (gpu.minor >= 0) {
        nodes.push_back("/dev/nvidia" + std::to_string(gpu.minor));
      }
      std::error_code ec;
      for (std::filesystem::directory_iterator it(pci_devices / gpu.pci_address / "drm", ec), end; !ec && it != end; it.increment(ec)) {
        nodes.push_back("/dev/dri/" + it->path().filename().string());
      }
    }
    return nodes;
  }

  namespace landlock {
    // The first version of the kernel's interface, spelled out because older
    // kernel headers don't have it.
    constexpr long create_ruleset = 444;
    constexpr long add_rule = 445;
    constexpr long restrict_self = 446;
    constexpr int rule_path_beneath = 1;
    /// LANDLOCK_ACCESS_FS_WRITE_FILE and _READ_FILE: opening a file to write or read.
    constexpr std::uint64_t open_file = 1 << 1 | 1 << 2;

    struct __attribute__((packed)) path_beneath_t {
      std::uint64_t allowed;
      std::int32_t parent;
    };

    /// @return 0 or an errno value.
    inline int allow_beside(int ruleset, const std::filesystem::path &directory, const std::vector<std::filesystem::path> &denied) {
      std::error_code ec;
      std::filesystem::directory_iterator it(directory, ec);
      if (ec) {
        return ec.value();
      }
      for (const std::filesystem::directory_iterator end; it != end; it.increment(ec)) {
        const auto &path = it->path();
        std::error_code ignored;
        // A link gives no access itself; its target is allowed where it is.
        if (std::ranges::find(denied, path) != denied.end() || it->is_symlink(ignored)) {
          continue;
        }
        const auto prefix = path.string() + '/';
        if (std::ranges::any_of(denied, [&](const auto &node) {
              return node.string().starts_with(prefix);
            })) {
          if (const int error = allow_beside(ruleset, path, denied)) {
            return error;
          }
          continue;
        }
        // One that has gone, or that this user can't reach, needs no rule.
        const int parent = open(path.c_str(), O_PATH | O_CLOEXEC);
        if (parent < 0) {
          continue;
        }
        const path_beneath_t rule {open_file, parent};
        const int error = syscall(add_rule, ruleset, rule_path_beneath, &rule, 0) ? errno : 0;
        close(parent);
        if (error) {
          return error;
        }
      }
      return ec.value();
    }

    /**
     * @brief Refuse the calling thread, and threads it starts, to open `denied`.
     *
     * Landlock only knows what is allowed, so that is everything next to those
     * files, up to the root.
     * @return 0 or an errno value.
     */
    inline int refuse(const std::vector<std::filesystem::path> &denied) {
      const std::uint64_t handled = open_file;
      const int ruleset = static_cast<int>(syscall(create_ruleset, &handled, sizeof(handled), 0));
      if (ruleset < 0) {
        return errno;
      }
      int error = allow_beside(ruleset, "/", denied);
      if (!error && (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || syscall(restrict_self, ruleset, 0))) {
        error = errno;
      }
      close(ruleset);
      return error;
    }
  }  // namespace landlock

  /**
   * @brief Leave the refused GPUs out of the driver's list of GPUs.
   *
   * Works around a fault in NVIDIA's driver since version 570 (still in
   * 620.85.02): NVENC and NVDEC always open the listed GPU with the lowest
   * UUID, and fail if they may not, whichever GPU they are used on. See
   * https://github.com/NVIDIA/nvidia-container-toolkit/issues/1249. This part
   * can go once a driver has it fixed.
   *
   * The layouts are those of NVIDIA's open-gpu-kernel-modules.
   */
  namespace card_list {
    /// The driver's ids of the GPUs that libraries on this thread don't see.
    inline thread_local std::vector<std::uint32_t> hidden;

    /// The driver's id of a GPU: its PCI domain, bus and device.
    inline std::uint32_t id(const std::string &pci_address) {
      unsigned domain = 0, bus = 0, device = 0;
      std::sscanf(pci_address.c_str(), "%x:%x:%x", &domain, &bus, &device);
      return (domain & 0xffff) << 16 | bus << 8 | device;
    }

    inline std::vector<std::uint32_t> ids(const std::vector<std::filesystem::path> &refused, const std::vector<nvidia_gpu_t> &gpus) {
      std::vector<std::uint32_t> ids;
      for (const auto &gpu : gpus) {
        if (std::ranges::find(refused, std::filesystem::path("/dev/nvidia" + std::to_string(gpu.minor))) != refused.end()) {
          ids.push_back(id(gpu.pci_address));
        }
      }
      return ids;
    }

    struct control_t {
      std::uint32_t client, object, command, flags;
      std::uint64_t parameters;
      std::uint32_t size, status;
    };

    struct wrapped_t {
      std::uint32_t request, size;
      std::uint64_t argument;
    };

    /// Shorten the answer of a successful ioctl(), if it is a list of GPUs.
    inline void shorten(unsigned long request, void *argument) {
      constexpr std::uint32_t control = 0x2a, wrapped = 0xd3;
      constexpr std::uint32_t attached = 0x201, probed = 0x214;
      constexpr std::size_t slots = 32;
      constexpr std::uint32_t end = 0xffffffff;
      if (hidden.empty() || !argument || _IOC_TYPE(request) != 'F') {
        return;
      }
      control_t *call = nullptr;
      if (_IOC_NR(request) == control && _IOC_SIZE(request) == sizeof(control_t)) {
        call = static_cast<control_t *>(argument);
      } else if (_IOC_NR(request) == wrapped && _IOC_SIZE(request) == sizeof(wrapped_t)) {
        const auto *inner = static_cast<const wrapped_t *>(argument);
        if (inner->request == control && inner->size == sizeof(control_t)) {
          call = reinterpret_cast<control_t *>(inner->argument);
        }
      }
      if (!call || call->status || !call->parameters) {
        return;
      }
      // Both start with the ids; the second has the excluded GPUs and each id's flags after them.
      auto *ids = reinterpret_cast<std::uint32_t *>(call->parameters);
      std::uint32_t *flags = nullptr;
      if (call->command == probed && call->size == 3 * slots * sizeof(*ids)) {
        flags = ids + 2 * slots;
      } else if (call->command != attached || call->size != slots * sizeof(*ids)) {
        return;
      }
      std::size_t kept = 0;
      for (std::size_t i = 0; i < slots && ids[i] != end; ++i) {
        if (std::ranges::find(hidden, ids[i]) == hidden.end()) {
          ids[kept] = ids[i];
          if (flags) {
            flags[kept] = flags[i];
          }
          ++kept;
        }
      }
      for (; kept < slots && ids[kept] != end; ++kept) {
        ids[kept] = end;
        if (flags) {
          flags[kept] = 0;
        }
      }
    }
  }  // namespace card_list

  /**
   * @brief Load the kernel module CUDA needs, if it isn't.
   *
   * CUDA does this itself with a setuid program, which a refused thread can't run.
   */
  inline void load_nvidia_uvm() {
    if (access("/dev/nvidia-uvm", F_OK) == 0) {
      return;
    }
    char program[] = "nvidia-modprobe", create[] = "-c0", uvm[] = "-u";
    char *arguments[] {program, create, uvm, nullptr};
    pid_t child;
    if (posix_spawnp(&child, program, nullptr, nullptr, arguments, environ) == 0) {
      while (waitpid(child, nullptr, 0) < 0 && errno == EINTR) {}
    }
  }

  /**
   * @brief Run `open`, which opens an NVIDIA library, without access to `refused`.
   *
   * With nothing to refuse, or without Landlock, it runs as usual.
   * @param failed Called with an errno value if the files can't be refused.
   */
  template<class Open, class Failed>
  auto without_nodes(const std::vector<std::filesystem::path> &refused, Open &&open, Failed &&failed) {
    using result_t = std::invoke_result_t<Open &>;
    if (refused.empty()) {
      return open();
    }
    load_nvidia_uvm();
    std::packaged_task<result_t()> task {[&]() -> result_t {
      if (const int error = landlock::refuse(refused)) {
        failed(error);
      } else {
        card_list::hidden = card_list::ids(refused, nvidia_gpus());
      }
      return open();
    }};
    auto result = task.get_future();
    std::thread {std::move(task)}.join();
    return result.get();
  }
}  // namespace platf::gpu_selection
