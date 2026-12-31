#include "core/relay_env.h"

#include "protocols/xdg_dirs.h"

#include <array>
#include <cstddef>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace andromeda {

  relay_proxy::Environment relayProxyEnvironment() {
    const std::string runtime = xdg::runtimeDir();
    if (runtime.empty()) {
      return {};
    }
    const int fd = open((runtime + "/andromeda-proxy/address").c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
      return {};
    }
    std::array<char, 64> content{};
    struct stat info{};
    ssize_t size = 0;
    if (fstat(fd, &info) == 0 && S_ISREG(info.st_mode) && info.st_uid == getuid()) {
      size = read(fd, content.data(), content.size());
    }
    close(fd);
    return relay_proxy::environment(
        relay_proxy::fileAddress({content.data(), size > 0 ? static_cast<std::size_t>(size) : 0})
    );
  }

} // namespace andromeda
