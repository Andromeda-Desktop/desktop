#pragma once

#include "helper_client.h"
#include "tab_set.h"

#include <filesystem>
#include <memory>
#include <optional>
#include <string>

namespace viewer {

  // A document as it was opened. Held open, it stays the same file when another takes its name.
  class OpenedFile {
  public:
    // Null when it cannot be read, or is no file.
    static std::unique_ptr<OpenedFile> open(const std::filesystem::path& path);
    [[nodiscard]] int fd() const { return m_fd.get(); }
    // What another process of ours opens it by.
    [[nodiscard]] std::string path() const;
    // Nobody wrote into it since.
    [[nodiscard]] bool same() const;
    // As it was when it was opened.
    [[nodiscard]] const std::optional<FileId>& version() const { return m_version; }

  private:
    explicit OpenedFile(int fd);
    preview::SharedFd m_fd;
    std::optional<FileId> m_version;
  };

} // namespace viewer
