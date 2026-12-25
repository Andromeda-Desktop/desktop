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

// Waits until every write queued so far has landed, whatever its path; false on timeout.
inline bool waitWritesLanded(std::chrono::milliseconds timeout = std::chrono::seconds(10)) {
  const auto landed = std::make_shared<std::promise<void>>();
  auto done = landed->get_future();
  andromeda::runFileOpAsync([landed] {
    landed->set_value();
    return true;
  });
  return done.wait_for(timeout) == std::future_status::ready;
}

// Removes `dir` once the background file writer has written everything queued so far: a file it adds meanwhile makes
// remove_all throw.
inline void removeTree(const std::filesystem::path& dir) {
  if (!waitWritesLanded()) {
    throw std::runtime_error("the file writer is still busy");
  }
  std::filesystem::remove_all(dir);
}
