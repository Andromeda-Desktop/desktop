#include "core/sys/sys.h"
#include "tests/test_main.h"

#include <array>
#include <cassert>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace {
  using Ready = sys::ServiceReadyResult;

  void expectOneNotification(const std::string& path) {
    assert(::setenv("NOTIFY_SOCKET", path.c_str(), 1) == 0);
    sys::takeServiceNotifySocket();
    assert(::getenv("NOTIFY_SOCKET") == nullptr);
    // A failed first-frame send must not consume the path before the fallback can send.
    assert(sys::notifyServiceReady() == Ready::Failed);

    const int receiver = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    assert(receiver >= 0);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    assert(path.size() < sizeof(address.sun_path));
    std::memcpy(address.sun_path, path.data(), path.size());
    const bool abstract = path.front() == '@';
    if (abstract) address.sun_path[0] = '\0';
    const auto length = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + path.size() + !abstract);
    assert(::bind(receiver, reinterpret_cast<const sockaddr*>(&address), length) == 0);

    assert(sys::notifyServiceReady() == Ready::Sent);
    assert(sys::notifyServiceReady() == Ready::NotPending);
    std::array<char, 32> payload{};
    const auto size = ::recv(receiver, payload.data(), payload.size(), MSG_DONTWAIT);
    assert(size == 7 && std::string_view(payload.data(), static_cast<std::size_t>(size)) == "READY=1");
    assert(::recv(receiver, payload.data(), payload.size(), MSG_DONTWAIT) < 0 && errno == EAGAIN);
    // The socket outlives READY=1: the shell reports later that it runs well.
    assert(sys::notifyServiceStable() == Ready::Sent);
    const auto stable = ::recv(receiver, payload.data(), payload.size(), MSG_DONTWAIT);
    assert(stable > 0 && std::string_view(payload.data(), static_cast<std::size_t>(stable)) == "RESTART_RESET=1");
    ::close(receiver);
    if (!abstract) assert(::unlink(path.c_str()) == 0);
  }
} // namespace

TEST_MAIN(service_readiness) {
  assert(sys::notifyServiceReady() == Ready::NotPending);
  assert(sys::notifyServiceStable() == Ready::NotPending);
  char tmp[] = "/tmp/andromeda-ready.XXXXXX";
  const char* directory = ::mkdtemp(tmp);
  assert(directory != nullptr);
  expectOneNotification(std::string(directory) + "/notify");
  expectOneNotification("@andromeda-ready-test-" + std::to_string(::getpid()));
  assert(::rmdir(directory) == 0);

  assert(::setenv("NOTIFY_SOCKET", "relative-path", 1) == 0);
  sys::takeServiceNotifySocket();
  assert(sys::notifyServiceReady() == Ready::Failed && errno == EINVAL);
  assert(sys::notifyServiceReady() == Ready::Failed && errno == EINVAL);
  return 0;
}
