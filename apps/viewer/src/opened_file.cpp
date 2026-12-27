#include "opened_file.h"

#include <fcntl.h>
#include <format>
#include <sys/stat.h>
#include <unistd.h>

namespace viewer {

  std::unique_ptr<OpenedFile> OpenedFile::open(const std::filesystem::path& path) {
    // Not held up by a pipe that has the name.
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    struct stat st{};
    if (fd >= 0 && (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))) {
      close(fd);
      return nullptr;
    }
    return fd < 0 ? nullptr : std::unique_ptr<OpenedFile>(new OpenedFile(fd));
  }

  OpenedFile::OpenedFile(int fd) : m_fd(fd), m_version(FileId::read(path())) {}

  std::string OpenedFile::path() const { return std::format("/proc/{}/fd/{}", getpid(), m_fd.get()); }

  bool OpenedFile::same() const { return m_version.has_value() && FileId::read(path()) == m_version; }

} // namespace viewer
