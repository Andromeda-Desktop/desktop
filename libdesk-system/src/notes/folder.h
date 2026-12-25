#pragma once

#include "notes/store.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Access to the folders below the Notes folder, shared by the store and the index. Each is opened one component at a
// time without following symlinks, and every file in it is reached through that descriptor.
namespace desk::notes {

  // A larger file is read up to here; it is far past kMaxEditableBytes, so it is never rewritten.
  inline constexpr std::size_t kMaxReadBytes = std::size_t{16} * 1024 * 1024;

  class Fd {
  public:
    Fd() = default;
    explicit Fd(int fd) : m_fd(fd) {}
    Fd(Fd&& other) noexcept : m_fd(std::exchange(other.m_fd, -1)) {}
    Fd& operator=(Fd&& other) noexcept {
      std::swap(m_fd, other.m_fd);
      return *this;
    }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    ~Fd();

    [[nodiscard]] int get() const { return m_fd; }
    [[nodiscard]] explicit operator bool() const { return m_fd >= 0; }

  private:
    int m_fd = -1;
  };

  // What tells one version of a file from another without reading it.
  struct FileStamp {
    std::int64_t modified = 0; // nanoseconds since the epoch
    std::int64_t changed = 0;
    std::uint64_t size = 0;
    std::uint64_t inode = 0;
    std::uint64_t device = 0;
    // The device number can change across mounts, so it tells no version from another.
    bool operator==(const FileStamp& other) const {
      return modified == other.modified && changed == other.changed && size == other.size && inode == other.inode;
    }
  };

  struct FileData {
    std::string text;
    FileStamp stamp;
    unsigned mode = 0;
  };

  struct FolderEntry {
    std::string name;
    bool folder = false; // else a regular file; anything else is not listed
  };

  class Folder {
  public:
    // `relative` is empty for the Notes folder itself.
    [[nodiscard]] static std::expected<Folder, Failure>
    open(const std::filesystem::path& root, const std::filesystem::path& relative, bool create);

    [[nodiscard]] int fd() const { return m_fd.get(); }
    [[nodiscard]] const std::filesystem::path& relative() const { return m_relative; }
    // A path that reaches `name` through this folder's descriptor, for the calls that take paths.
    [[nodiscard]] std::filesystem::path pathOf(std::string_view name) const;

    [[nodiscard]] std::expected<FileData, Failure> read(const std::string& name) const;
    [[nodiscard]] std::expected<FileStamp, Failure> stamp(const std::string& name) const;
    [[nodiscard]] std::vector<FolderEntry> entries() const;
    void sync() const;

  private:
    Folder(Fd fd, std::filesystem::path relative) : m_fd(std::move(fd)), m_relative(std::move(relative)) {}

    Fd m_fd;
    std::filesystem::path m_relative;
  };

  // The lock file of one folder, held while it lives.
  [[nodiscard]] std::expected<Fd, Failure> lockFolder(const Folder& folder);

  // The folders that can hold notes: the Notes folder, its notebooks, `.deleted` and what is in it.
  [[nodiscard]] std::vector<std::filesystem::path> noteFolders(const std::filesystem::path& root);

  // A visible `.md` file name.
  [[nodiscard]] bool isNoteName(std::string_view name);

  // The errno of a filesystem that lacks a rename flag.
  [[nodiscard]] bool withoutFlag(int error);

  // Renames without replacing: 0, or the errno.
  [[nodiscard]] int renameNew(const Folder& from, const std::string& name, const Folder& to, const std::string& target);

} // namespace desk::notes
