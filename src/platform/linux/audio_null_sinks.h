/**
 * @file src/platform/linux/audio_null_sinks.h
 * @brief Naming, ownership and recovery of the virtual sinks streams are captured from.
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace platf::null_sinks {
  inline constexpr std::uint32_t no_module = UINT32_MAX;  ///< Same as PA_INVALID_INDEX.
  inline constexpr std::size_t count = 3;
  inline constexpr std::array<std::string_view, count> standard_names {
    "sink-sunshine-stereo",
    "sink-sunshine-surround51",
    "sink-sunshine-surround71",
  };
  inline constexpr std::uint16_t standard_port = 47989;

  /// A sink in the sound server's list, and the module that provides it.
  struct listed_t {
    std::string name;
    std::uint32_t module;
  };

  /**
   * The three virtual sinks of this host.
   *
   * Every Sunshine-based host uses the standard names, and removes sinks with
   * those names when it's done. A second host on the same PC has to use another
   * port, so its sinks are named after that port and neither touches the other's.
   */
  class set_t {
  public:
    /**
     * @param port Base port of this host.
     * @param configured Sink names from the configuration. One that asks for a
     *        standard name keeps the standard names.
     */
    explicit set_t(std::uint16_t port, const std::vector<std::string> &configured = {}) {
      bool standard = port == standard_port;
      for (const auto &name : configured) {
        for (const auto &standard_name : standard_names) {
          standard = standard || name == standard_name;
        }
      }
      for (std::size_t i = 0; i < count; ++i) {
        names_[i] = standard_names[i];
        if (!standard) {
          names_[i] += "-" + std::to_string(port);
        }
      }
      private_names_ = !standard;
    }

    const std::string &name(std::size_t i) const {
      return names_[i];
    }

    bool contains(std::string_view name) const {
      for (const auto &own : names_) {
        if (own == name) {
          return true;
        }
      }
      return false;
    }

    /**
     * @brief Create the sinks that aren't in the sound server's list.
     * @param listed Every sink there is now.
     * @param load Creates sink `i` and returns its module, or `no_module`.
     * @return True if all of them exist afterwards.
     */
    template<class Load>
    bool ensure(const std::vector<listed_t> &listed, Load &&load) {
      bool complete = true;
      for (std::size_t i = 0; i < count; ++i) {
        const listed_t *existing = nullptr;
        for (const auto &sink : listed) {
          if (sink.name == names_[i]) {
            existing = &sink;
          }
        }
        if (!existing) {
          modules_[i] = load(i);
          complete = complete && modules_[i] != no_module;
        } else if (private_names_) {
          // Only this host uses the name, so it's left over from a run that was killed.
          modules_[i] = existing->module;
        } else if (existing->module != modules_[i]) {
          // Another host's. Use it, but leave it alone afterwards.
          modules_[i] = no_module;
        }
      }
      return complete;
    }

    /// Modules to remove when this host is done.
    const std::array<std::uint32_t, count> &modules() const {
      return modules_;
    }

  private:
    std::array<std::string, count> names_;
    std::array<std::uint32_t, count> modules_ {no_module, no_module, no_module};
    bool private_names_ {false};
  };
}  // namespace platf::null_sinks
