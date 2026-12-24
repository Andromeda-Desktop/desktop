#include "notes/attach.h"

#include "notes/folder.h"
#include "protocols/posix_publish_sync.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <format>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace desk::notes {

  namespace {

    constexpr std::string_view kPartPrefix = ".part-";
    constexpr std::size_t kChunk = std::size_t{256} * 1024;
    // A longer "extension" is part of the name.
    constexpr std::size_t kMaxExtension = 32;
    constexpr int kMaxSameName = 10000;

    // The bytes read at `offset`, fewer only at the end of the file.
    std::optional<std::size_t> readAt(int fd, std::vector<char>& buffer, std::size_t offset) {
      std::size_t done = 0;
      while (done < buffer.size()) {
        const ssize_t count = ::pread(fd, buffer.data() + done, buffer.size() - done, static_cast<off_t>(offset + done));
        if (count == 0) {
          break;
        }
        if (count < 0 && errno != EINTR) {
          return std::nullopt;
        }
        done += count > 0 ? static_cast<std::size_t>(count) : 0;
      }
      return done;
    }

    bool writeAll(int fd, const char* data, std::size_t size) {
      for (std::size_t done = 0; done < size;) {
        const ssize_t count = ::write(fd, data + done, size - done);
        if (count < 0 && errno != EINTR) {
          return false;
        }
        done += count > 0 ? static_cast<std::size_t>(count) : 0;
      }
      return true;
    }

    // Everything of `from`, or `bytes` when there is no file.
    bool fill(int to, const Fd& from, const std::string& bytes) {
      if (!from) {
        return writeAll(to, bytes.data(), bytes.size());
      }
      std::vector<char> buffer(kChunk);
      for (std::size_t offset = 0;;) {
        const auto count = readAt(from.get(), buffer, offset);
        if (!count || !writeAll(to, buffer.data(), *count)) {
          return false;
        }
        if (*count < buffer.size()) {
          return true;
        }
        offset += *count;
      }
    }

    bool sameBytes(int one, int other) {
      std::vector<char> first(kChunk);
      std::vector<char> second(kChunk);
      for (std::size_t offset = 0;; offset += first.size()) {
        const auto a = readAt(one, first, offset);
        const auto b = readAt(other, second, offset);
        if (!a || !b || *a != *b || !std::equal(first.begin(), first.begin() + static_cast<std::ptrdiff_t>(*a), second.begin())) {
          return false;
        }
        if (*a < first.size()) {
          return true;
        }
      }
    }

    // `source` as a path below `root` when the file it names is inside.
    std::optional<std::filesystem::path> inside(const std::filesystem::path& root, const std::filesystem::path& source) {
      std::error_code error;
      const auto folder = std::filesystem::canonical(root, error);
      if (error) {
        return std::nullopt;
      }
      const auto file = std::filesystem::canonical(source, error);
      if (error) {
        return std::nullopt;
      }
      const auto relative = file.lexically_relative(folder);
      if (relative.empty() || relative == "." || *relative.begin() == "..") {
        return std::nullopt;
      }
      return relative;
    }

    // The stem and extension a copy of `file` gets.
    std::pair<std::string, std::string> copyName(const Attachment& file) {
      const std::filesystem::path path = file.source.empty() ? std::filesystem::path(file.name) : file.source;
      std::string stem = path.filename().stem().string();
      std::string extension = path.filename().extension().string();
      const auto control = [](unsigned char c) { return c < 0x20 || c == 0x7f; };
      if (extension.size() > kMaxExtension || std::ranges::any_of(extension, control)) {
        stem += extension;
        extension.clear();
      }
      return {safeFileName(stem), std::move(extension)};
    }

    // Puts the synced part under `stem.ext`, else `stem 2.ext` and so on; an equal file of one of those names serves.
    std::expected<std::string, Failure> publish(
        const Folder& folder, const std::string& part, int written, const std::string& stem, const std::string& extension
    ) {
      for (int number = 1; number <= kMaxSameName;) {
        const std::string name = number == 1 ? stem + extension : std::format("{} {}{}", stem, number, extension);
        const Fd taken{::openat(folder.fd(), name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC)};
        if (!taken && errno == ENOENT) {
          const int error = renameNew(folder, part, folder, name);
          if (error == 0) {
            folder.sync();
            return name;
          }
          if (error != EEXIST) {
            return std::unexpected(Failure::Io);
          }
          continue;
        }
        struct stat info {};
        if (taken && ::fstat(taken.get(), &info) == 0 && S_ISREG(info.st_mode) && sameBytes(written, taken.get())) {
          (void)::unlinkat(folder.fd(), part.c_str(), 0);
          return name;
        }
        ++number;
      }
      return std::unexpected(Failure::Io);
    }

  } // namespace

  std::filesystem::path longestPath(const Attachment& file) {
    const auto [stem, extension] = copyName(file);
    return std::filesystem::path(kFilesFolder) / std::format("{} {}{}", stem, kMaxSameName, extension);
  }

  std::expected<std::filesystem::path, Failure> attach(const std::filesystem::path& root, const Attachment& file) {
    Fd source;
    if (!file.source.empty()) {
      // Non-blocking, so a FIFO does not hang the worker.
      source = Fd{::open(file.source.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC)};
      if (!source) {
        return std::unexpected(errno == ENOENT ? Failure::Missing : Failure::Io);
      }
      struct stat info {};
      if (::fstat(source.get(), &info) != 0 || !S_ISREG(info.st_mode)) {
        return std::unexpected(Failure::Refused);
      }
      if (auto kept = inside(root, file.source)) {
        return std::move(*kept);
      }
    }

    const auto [stem, extension] = copyName(file);
    const auto folder = Folder::open(root, std::filesystem::path(kFilesFolder), true);
    if (!folder) {
      return std::unexpected(folder.error());
    }
    const auto lock = lockFolder(*folder);
    if (!lock) {
      return std::unexpected(lock.error());
    }
    // Under the lock no copy is at work: every part is what a crash left.
    for (const FolderEntry& entry : folder->entries()) {
      if (!entry.folder && entry.name.starts_with(kPartPrefix)) {
        (void)::unlinkat(folder->fd(), entry.name.c_str(), 0);
      }
    }

    const std::string part = std::string(kPartPrefix) + StringUtils::generateUuid();
    const Fd written{::openat(folder->fd(), part.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0666)};
    if (!written) {
      return std::unexpected(Failure::Io);
    }
    std::expected<std::string, Failure> name = std::unexpected(Failure::Io);
    if (fill(written.get(), source, file.bytes)
        && andromeda::syncPublicationFd(written.get(), root / kFilesFolder / (stem + extension))) {
      name = publish(*folder, part, written.get(), stem, extension);
    }
    if (!name) {
      (void)::unlinkat(folder->fd(), part.c_str(), 0);
      return std::unexpected(name.error());
    }
    return std::filesystem::path(kFilesFolder) / *name;
  }

} // namespace desk::notes
