/**
 * @file tests/gpu_open_unrestricted.cpp
 * @brief Every GPU stays usable in programs that link the PyroWave library without the host.
 */
#include "src/platform/linux/gpu_open.h"

namespace platf::gpu_selection {
  std::vector<std::filesystem::path> nodes_to_refuse() {
    return {};
  }

  void log_refuse_error(int) {}

  void prepare_cuda() {}
}  // namespace platf::gpu_selection
