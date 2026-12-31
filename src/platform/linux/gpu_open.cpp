/**
 * @file src/platform/linux/gpu_open.cpp
 * @brief Definitions for opening GPU libraries on the selected GPU.
 *
 * Apart from the header because the PyroWave library is built without the
 * dependencies of the configuration and the log.
 */
#include "gpu_open.h"

#ifdef __linux__
  #include "src/config.h"
  #include "src/logging.h"

  #include <cstdarg>
  #include <dlfcn.h>
  #include <mutex>

/**
 * @brief Stands in for the C library's ioctl(), for the libraries the host loads too.
 *
 * Only NVIDIA's list of GPUs is changed, and only in open_selected(); see card_list.
 */
extern "C" __attribute__((visibility("default"))) int ioctl(int fd, unsigned long request, ...) noexcept {
  va_list arguments;
  va_start(arguments, request);
  void *argument = va_arg(arguments, void *);
  va_end(arguments);
  const int result = static_cast<int>(syscall(SYS_ioctl, fd, request, argument));
  if (result >= 0) {
    platf::gpu_selection::card_list::shorten(request, argument);
  }
  return result;
}

namespace platf::gpu_selection {
  std::vector<std::filesystem::path> nodes_to_refuse() {
    return unselected_nvidia_nodes(resolve(config::video.adapter_name), nvidia_gpus());
  }

  void log_refuse_error(int error) {
    BOOST_LOG(warning) << "Can't keep the other NVIDIA GPUs closed: " << std::strerror(error);
  }

  void prepare_cuda() {
    static std::once_flag once;
    std::call_once(once, [] {
      if (nodes_to_refuse().empty()) {
        return;
      }
      open_selected([] {
        if (void *library = dlopen("libcuda.so.1", RTLD_NOW | RTLD_LOCAL)) {
          if (auto *init = reinterpret_cast<int (*)(unsigned int)>(dlsym(library, "cuInit"))) {
            init(0);
          }
        }
        return 0;
      });
    });
  }
}  // namespace platf::gpu_selection
#endif
