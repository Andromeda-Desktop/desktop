#include "config/atomic_file.h"

#include "core/log.h"
#include "protocols/async_file_writer.h"

#include <array>
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace {
  constexpr Logger kLog("atomic-file");

  [[nodiscard]] mode_t toMode(std::filesystem::perms mode) {
    return static_cast<mode_t>(static_cast<unsigned>(mode & std::filesystem::perms::all));
  }

  void closeFd(int& fd) {
    if (fd >= 0) {
      ::close(fd);
      fd = -1;
    }
  }

  [[nodiscard]] bool writeAll(int fd, std::string_view content) {
    const char* data = content.data();
    std::size_t remaining = content.size();
    while (remaining > 0) {
      const ssize_t written = ::write(fd, data, remaining);
      if (written > 0) {
        data += static_cast<std::size_t>(written);
        remaining -= static_cast<std::size_t>(written);
        continue;
      }
      if (written == 0 || errno != EINTR) {
        return false;
      }
    }
    return true;
  }

  [[nodiscard]] std::filesystem::path
  resolveRelativeSymlinkTarget(const std::filesystem::path& linkPath, std::filesystem::path target) {
    if (target.is_relative()) {
      target = linkPath.parent_path() / target;
    }
    return target.lexically_normal();
  }

  enum class Disk : std::uint8_t { Expected, Changed, Unreadable };

  [[nodiscard]] Disk
  compareFile(const std::filesystem::path& path, const std::optional<std::string>& seen, std::string_view next) {
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
      if (errno != ENOENT) {
        return Disk::Unreadable;
      }
      return seen.has_value() ? Disk::Changed : Disk::Expected;
    }
    std::string text;
    std::array<char, 4096> buffer{};
    while (true) {
      const ssize_t n = ::read(fd, buffer.data(), buffer.size());
      if (n > 0) {
        text.append(buffer.data(), static_cast<std::size_t>(n));
      } else if (n == 0) {
        break;
      } else if (errno != EINTR) {
        closeFd(fd);
        return Disk::Unreadable;
      }
    }
    closeFd(fd);
    return (seen.has_value() && text == *seen) || text == next ? Disk::Expected : Disk::Changed;
  }
} // namespace

std::optional<AtomicWriteTarget> resolveAtomicWriteTarget(const std::filesystem::path& path) {
  if (path.empty()) {
    return std::nullopt;
  }

  std::error_code ec;
  const auto status = std::filesystem::symlink_status(path, ec);
  if (ec) {
    if (ec == std::errc::no_such_file_or_directory) {
      return AtomicWriteTarget{.path = path, .throughSymlink = false};
    }
    return std::nullopt;
  }

  if (status.type() != std::filesystem::file_type::symlink) {
    return AtomicWriteTarget{.path = path, .throughSymlink = false};
  }

  const auto canonicalTarget = std::filesystem::canonical(path, ec);
  if (!ec) {
    return AtomicWriteTarget{.path = canonicalTarget, .throughSymlink = true};
  }

  ec.clear();
  auto linkTarget = std::filesystem::read_symlink(path, ec);
  if (ec) {
    return std::nullopt;
  }

  return AtomicWriteTarget{.path = resolveRelativeSymlinkTarget(path, std::move(linkTarget)), .throughSymlink = true};
}

namespace {
  // `mayReplace`, when set, is asked about the resolved target right before the rename.
  [[nodiscard]] bool replaceTextFile(
      const std::filesystem::path& path, std::string_view content, std::optional<std::filesystem::perms> mode,
      AtomicWrite durability, const std::function<bool(const std::filesystem::path& target)>& mayReplace
  ) {
    const auto target = resolveAtomicWriteTarget(path);
    if (!target.has_value() || target->path.empty()) {
      return false;
    }
    andromeda::noteBlockingWrite(target->path);

    std::error_code ec;
    const auto parent = target->path.parent_path();
    if (!parent.empty()) {
      std::filesystem::create_directories(parent, ec);
      if (ec) {
        return false;
      }
    }

    const std::filesystem::path tmpPath = target->path.string() + ".tmp";
    int fd = ::open(tmpPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode.has_value() ? toMode(*mode) : 0666);
    if (fd < 0) {
      return false;
    }

    if (mode.has_value() && ::fchmod(fd, toMode(*mode)) != 0) {
      closeFd(fd);
      std::filesystem::remove(tmpPath, ec);
      return false;
    }

    // Durable: the data reaches disk before the rename, so a crash never leaves an empty file.
    if (!writeAll(fd, content) || (durability == AtomicWrite::Durable && ::fsync(fd) != 0)) {
      closeFd(fd);
      std::filesystem::remove(tmpPath, ec);
      return false;
    }

    if (::close(fd) != 0) {
      fd = -1;
      std::filesystem::remove(tmpPath, ec);
      return false;
    }
    fd = -1;

    if (mayReplace && !mayReplace(target->path)) {
      std::filesystem::remove(tmpPath, ec);
      return false;
    }

    std::filesystem::rename(tmpPath, target->path, ec);
    if (ec) {
      std::filesystem::remove(tmpPath, ec);
      return false;
    }
    if (durability == AtomicWrite::Durable) {
      // The rename already replaced the file: a failed directory sync only weakens crash safety.
      const int dirFd = ::open(parent.empty() ? "." : parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
      if (dirFd < 0 || ::fsync(dirFd) != 0) {
        kLog.warn("cannot sync directory of {}", target->path.string());
      }
      if (dirFd >= 0) {
        ::close(dirFd);
      }
    }
    return true;
  }
} // namespace

bool writeTextFileAtomic(
    const std::filesystem::path& path, std::string_view content, std::optional<std::filesystem::perms> mode,
    AtomicWrite durability
) {
  return replaceTextFile(path, content, mode, durability, {});
}

void writeTextFileAtomicAsync(
    std::filesystem::path path, std::string content, std::optional<std::filesystem::perms> mode,
    andromeda::WriteDone done
) {
  andromeda::writeFileAsync(
      std::move(path), std::move(content),
      [mode](const std::filesystem::path& target, const std::string& text) { return writeTextFileAtomic(target, text, mode); },
      std::move(done)
  );
}

GuardedFile::State GuardedFile::seen(std::optional<std::string> text) {
  const std::scoped_lock lock(m_mutex);
  return std::exchange(m_state, State{.text = std::move(text)});
}

std::optional<std::string> GuardedFile::held() const {
  const std::scoped_lock lock(m_mutex);
  return m_state.text;
}

bool GuardedFile::refused() const {
  const std::scoped_lock lock(m_mutex);
  return m_state.refused.has_value();
}

GuardedFile::Write GuardedFile::replace(const std::filesystem::path& path, std::string_view content) {
  Disk disk = Disk::Expected;
  const bool written = replaceTextFile(
      path, content, std::nullopt, AtomicWrite::Fast, [this, &disk, content](const std::filesystem::path& target) {
        disk = compareFile(target, held(), content);
        return disk == Disk::Expected;
      }
  );
  const std::scoped_lock lock(m_mutex);
  if (written) {
    m_state = State{.text = std::string(content)};
    return Write::Written;
  }
  // A write that fails behind a refused one holds newer unsaved text.
  if (disk == Disk::Changed || m_state.refused.has_value()) {
    m_state.refused = std::string(content);
  }
  return disk == Disk::Changed ? Write::Refused : Write::Failed;
}

void writeTextFileUnlessChangedAsync(
    std::shared_ptr<GuardedFile> file, std::filesystem::path path, std::string content,
    std::function<void(GuardedFile::Write)> done
) {
  // Stays empty when a newer write took this one's place in the queue.
  const auto result = std::make_shared<std::optional<GuardedFile::Write>>();
  andromeda::writeFileAsync(
      std::move(path), std::move(content),
      [file = std::move(file), result](const std::filesystem::path& target, const std::string& text) {
        *result = file->replace(target, text);
        return *result == GuardedFile::Write::Written;
      },
      [result, done = std::move(done)](bool) {
        if (result->has_value()) {
          done(**result);
        }
      }
  );
}
