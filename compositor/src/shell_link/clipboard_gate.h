#pragma once

#include "shell_link/clipboard_ask.h"
#include "util/listener.h"

#include <cstdint>
#include <string>
#include <string_view>

struct wl_event_loop;
struct wl_event_source;
struct wl_resource;

namespace andromeda {

  // Keeps a refused copy (ClipboardAsk) alive while the shell asks about it: it follows the client's objects and ends
  // the question after a while. No timer runs while nothing is held.
  class ClipboardGate {
  public:
    // wlr_data_control_device_v1_end_held() of the source's protocol: sets the selection to it, else cancels it.
    using End = void (*)(wl_resource* device, wl_resource* source, bool set);

    ClipboardGate(wl_event_loop* loop, ClipboardAsk::Shell shell);
    ~ClipboardGate();
    ClipboardGate(const ClipboardGate&) = delete;
    ClipboardGate& operator=(const ClipboardGate&) = delete;

    // True when the copy is held; else the caller cancels it.
    [[nodiscard]] bool refused(const std::string& app, End end, wl_resource* device, wl_resource* source);
    void answer(uint32_t serial, bool allow);
    void drop();
    void focused(std::string_view app) { m_ask.focused(app); }

  private:
    static int onTimeout(void* data);
    void follow(Listener& listener, wl_resource* resource, void (ClipboardAsk::*then)());
    // After every event that can end the held copy.
    void settle();

    ClipboardAsk m_ask;
    wl_event_source* m_timer = nullptr;
    wl_resource* m_source = nullptr;
    Listener m_sourceDestroy;
    Listener m_deviceDestroy;
  };

} // namespace andromeda
