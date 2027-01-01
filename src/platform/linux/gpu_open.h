/**
 * @file src/platform/linux/gpu_open.h
 * @brief Open GPU libraries on the GPU `adapter_name` selects.
 */
#pragma once

#ifdef __linux__
  #include "gpu_fence.h"
#endif

namespace platf::gpu_selection {
#ifdef __linux__
  /// The device files of the NVIDIA GPUs to leave closed.
  std::vector<std::filesystem::path> nodes_to_refuse();

  /// Log that they can't be left closed.
  void log_refuse_error(int error);

  /**
   * @brief Initialize CUDA for the selected GPU; call before any other use of it.
   *
   * CUDA only looks for GPUs once in a process. With the others refused, the
   * selected GPU is its only device, number 0. Does nothing if there are no
   * others. An error is left for the caller's own cuInit() to report.
   */
  void prepare_cuda();
#else
  inline void prepare_cuda() {}
#endif

  /// Run `open` without access to the NVIDIA GPUs that aren't selected.
  template<class Open>
  auto open_selected(Open &&open) {
#ifdef __linux__
    return without_nodes(nodes_to_refuse(), open, log_refuse_error);
#else
    return open();
#endif
  }
}  // namespace platf::gpu_selection
