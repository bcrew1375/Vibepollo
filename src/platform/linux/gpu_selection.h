/**
 * @file src/platform/linux/gpu_selection.h
 * @brief Keep the NVIDIA driver closed when `adapter_name` selects another GPU.
 *
 * NVIDIA's libraries hold the device files of its GPUs open while they are
 * initialized, even idle. That stops another process from taking such a GPU,
 * for example a virtual machine with PCI passthrough. Everything here is
 * answered from sysfs, without opening a device.
 */
#pragma once

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>

namespace platf::gpu_selection {
  enum class kind_e {
    automatic,  ///< No adapter_name, or not one that names a DRM device. Nothing is restricted.
    missing,  ///< A device path that doesn't exist now, e.g. a GPU given to a virtual machine.
    nvidia,
    other,
  };

  struct selection_t {
    kind_e kind = kind_e::automatic;
    std::string pci_address;  ///< dddd:bb:dd.f, for nvidia and other.

    /// Whether the user chose a GPU that needs none of NVIDIA's libraries.
    /// A missing GPU is not replaced by an NVIDIA one either.
    bool avoids_nvidia() const {
      return kind == kind_e::other || kind == kind_e::missing;
    }
  };

  /// Whether NVIDIA GPUs must be left closed while nothing streams (Meteor's release_idle_gpus).
  inline bool releases_idle_gpus() {
    const char *value = std::getenv("METEOR_RELEASE_IDLE_GPUS");
    return value && std::string {value} == "1";
  }

  /// Whether a stream has started. Meteor restarts the host after the last one.
  inline std::atomic_bool stream_started {false};

  /**
   * @brief Resolve adapter_name: a node in /dev/dri, or a link to one such as /dev/dri/by-path/.
   */
  inline selection_t resolve(const std::string &adapter_name, const std::filesystem::path &drm_class = "/sys/class/drm") {
    namespace fs = std::filesystem;
    if (!adapter_name.starts_with('/')) {
      return {};
    }
    std::error_code ec;
    const auto node = fs::canonical(adapter_name, ec);
    if (ec) {
      return {ec == std::errc::no_such_file_or_directory ? kind_e::missing : kind_e::automatic, {}};
    }
    const auto device = fs::canonical(drm_class / node.filename() / "device", ec);
    if (ec) {
      return {};
    }
    std::string vendor;
    if (!(std::ifstream(device / "vendor") >> vendor)) {
      return {};  // Not a PCI device.
    }
    return {vendor == "0x10de" ? kind_e::nvidia : kind_e::other, device.filename().string()};
  }

  /**
   * @brief Hides NVIDIA's driver from the Vulkan loader while in scope.
   *
   * The loader reads its environment whenever it creates an instance or lists
   * extensions, and opens every driver it finds. The variable is put back so
   * that started applications can still use every GPU. A user's own driver
   * choice is left alone.
   */
  class vulkan_without_nvidia_t {
  public:
    explicit vulkan_without_nvidia_t(bool enable) {
      if (!enable) {
        return;
      }
      for (const char *name : {variable, "VK_LOADER_DRIVERS_SELECT", "VK_DRIVER_FILES", "VK_ICD_FILENAMES"}) {
        if (std::getenv(name)) {
          return;
        }
      }
      active = setenv(variable, "*nvidia*", 1) == 0;
    }

    ~vulkan_without_nvidia_t() {
      if (active) {
        unsetenv(variable);
      }
    }

    vulkan_without_nvidia_t(const vulkan_without_nvidia_t &) = delete;
    vulkan_without_nvidia_t &operator=(const vulkan_without_nvidia_t &) = delete;

  private:
    static constexpr const char *variable = "VK_LOADER_DRIVERS_DISABLE";
    bool active = false;
  };
}  // namespace platf::gpu_selection
