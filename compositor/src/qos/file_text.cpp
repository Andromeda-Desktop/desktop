#include "qos/file_text.h"

#include <cerrno>

#include <fcntl.h>
#include <unistd.h>

namespace andromeda::qos {

  std::string readFile(const std::string& path) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
      return {};
    }
    std::string text;
    char buffer[4096];
    for (;;) {
      const ssize_t count = ::read(fd, buffer, sizeof(buffer));
      if (count > 0) {
        text.append(buffer, static_cast<std::size_t>(count));
      } else if (count == 0) {
        break;
      } else if (errno != EINTR) {
        text.clear();
        break;
      }
    }
    ::close(fd);
    return text;
  }

} // namespace andromeda::qos
