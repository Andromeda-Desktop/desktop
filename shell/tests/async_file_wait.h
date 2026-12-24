#pragma once

#include "protocols/async_file_writer.h"

#include <chrono>
#include <filesystem>
#include <future>
#include <memory>
#include <stdexcept>
#include <thread>

// Waits until no write to `path` is queued or running on the background file writer; false on timeout.
inline bool waitFileWritten(const std::filesystem::path& path, std::chrono::milliseconds timeout = std::chrono::seconds(5)) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (andromeda::pendingFileText(path)) {
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return true;
}

// Removes `dir` once the background file writer has written everything queued so far: a file it adds meanwhile makes
// remove_all throw.
inline void removeTree(const std::filesystem::path& dir) {
  const auto written = std::make_shared<std::promise<void>>();
  andromeda::runFileOpAsync([written] {
    written->set_value();
    return true;
  });
  if (written->get_future().wait_for(std::chrono::seconds(10)) != std::future_status::ready) {
    throw std::runtime_error("the file writer is still busy");
  }
  std::filesystem::remove_all(dir);
}
