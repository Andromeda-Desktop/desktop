#pragma once

#include <cstdint>
#include <functional>
#include <string_view>

struct wl_event_loop;
struct wl_event_source;

namespace andromeda {

  // `andromeda --greeter`: the login screen session (docs/architecture-v2.md, greeter mode). The compositor runs one
  // client, the greeter, and exits when it does.
  [[nodiscard]] bool greeterMode();
  void setGreeterMode(bool enabled);

  // The greeter process. Its exit calls `onExit` from the event loop, with whether it ended well: it says so through a
  // pipe, because the SIGCHLD reaper may collect the status first.
  class GreeterChild {
  public:
    GreeterChild(wl_event_loop* loop, const char* command, std::function<void(bool endedWell)> onExit);
    ~GreeterChild();

    GreeterChild(const GreeterChild&) = delete;
    GreeterChild& operator=(const GreeterChild&) = delete;

    [[nodiscard]] bool running() const { return m_source != nullptr; }

  private:
    static int handleExit(int fd, uint32_t mask, void* data);

    int m_completionFd = -1;
    wl_event_source* m_source = nullptr;
    std::function<void(bool endedWell)> m_onExit;
  };

} // namespace andromeda
