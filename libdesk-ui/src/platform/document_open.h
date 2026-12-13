#pragma once

#include "protocols/uri.h"

#include <functional>
#include <string>
#include <utility>
#include <vector>

class DocumentOpen {
public:
  void setHandler(std::function<void(std::vector<std::string>)> handler) { m_handler = std::move(handler); }

  // Accept a host selection as a single ordered launch, never a partial playlist.
  [[nodiscard]] bool submit(std::vector<std::string> paths) const {
    if (!m_handler || paths.empty()) {
      return false;
    }
    for (auto& path : paths) {
      if (!path.starts_with('/') || path.find('\0') != std::string::npos) {
        return false;
      }
      path = uri::fileUri(path);
    }
    m_handler(std::move(paths));
    return true;
  }

private:
  std::function<void(std::vector<std::string>)> m_handler;
};
