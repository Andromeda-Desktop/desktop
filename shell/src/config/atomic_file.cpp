#include "config/atomic_file.h"

#include "protocols/async_file_writer.h"

#include <array>
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#include <utility>

namespace {
  void closeFd(int& fd) {
    if (fd >= 0) {
      ::close(fd);
      fd = -1;
    }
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
  const bool written = andromeda::writeFileReplacing(
      path, content, {.synced = true, .mayReplace = [this, &disk, content](const std::filesystem::path& target) {
        disk = compareFile(target, held(), content);
        return disk == Disk::Expected;
      }}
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
