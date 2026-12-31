/**
 * @file src/platform/linux/encoder_probe_process.h
 * @brief Test encoders in a process that exits.
 *
 * CUDA and NVIDIA's EGL driver keep a GPU open until the process ends. An idle
 * host that must leave the GPU to others therefore tests its encoders in a
 * second instance of itself, which reports the result and exits.
 */
#pragma once

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <functional>
#include <optional>
#include <poll.h>
#include <spawn.h>
#include <string>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

extern char **environ;

namespace platf::encoder_probe_process {
  constexpr int result_fd = 3;
  constexpr const char *variable = "METEOR_ENCODER_PROBE";

  /// Whether this process is the second instance.
  inline bool is_child() {
    const char *value = std::getenv(variable);
    return value && std::string {value} == "1";
  }

  /// Report the result and exit, without the teardown of a host that never started.
  [[noreturn]] inline void report(const std::string &result) {
    for (std::size_t sent = 0; sent < result.size();) {
      const auto written = write(result_fd, result.data() + sent, result.size() - sent);
      if (written < 0 && errno != EINTR) {
        _exit(1);
      }
      sent += written > 0 ? written : 0;
    }
    _exit(0);
  }

  /**
   * @brief Start `executable` with `arguments` and wait for its result.
   * @param cancelled Asked every 100 ms whether to give up.
   * @return What it wrote to result_fd, or nothing unless it exited normally.
   */
  inline std::optional<std::string> run(
    const char *executable,
    char *const *arguments,
    std::chrono::milliseconds timeout,
    const std::function<bool()> &cancelled
  ) {
    int result[2];
    if (pipe2(result, O_CLOEXEC)) {
      return std::nullopt;
    }
    std::vector<char *> environment;
    for (char **entry = environ; entry && *entry; ++entry) {
      environment.push_back(*entry);
    }
    std::string mark = std::string {variable} + "=1";
    environment.push_back(mark.data());
    environment.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    if (result[1] == result_fd) {
      // dup2() onto itself would leave it closed on exec.
      fcntl(result[1], F_SETFD, 0);
    } else {
      posix_spawn_file_actions_adddup2(&actions, result[1], result_fd);
    }
    posix_spawn_file_actions_addclosefrom_np(&actions, result_fd + 1);
    pid_t child = -1;
    const int error = posix_spawn(&child, executable, &actions, nullptr, arguments, environment.data());
    posix_spawn_file_actions_destroy(&actions);
    close(result[1]);
    if (error) {
      close(result[0]);
      errno = error;
      return std::nullopt;
    }

    std::string output;
    bool complete = false;
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!complete && std::chrono::steady_clock::now() < deadline && !cancelled()) {
      pollfd ready {result[0], POLLIN, 0};
      if (poll(&ready, 1, 100) <= 0) {
        continue;
      }
      char buffer[4096];
      const auto count = read(result[0], buffer, sizeof(buffer));
      if (count > 0) {
        output.append(buffer, count);
      } else if (count == 0) {
        complete = true;
      } else if (errno != EINTR) {
        break;
      }
    }
    close(result[0]);
    if (!complete) {
      kill(child, SIGKILL);
    }
    int status = 0;
    while (waitpid(child, &status, 0) < 0) {
      if (errno != EINTR) {
        return std::nullopt;
      }
    }
    if (!complete || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
      return std::nullopt;
    }
    return output;
  }
}  // namespace platf::encoder_probe_process
