#pragma once

#include "core/loop_bus.h"
#include "input/screen_reader_rules.h"

#include <cstdint>
#include <memory>
#include <string>
#include <sys/types.h>

struct sd_bus;
struct sd_bus_error;
struct sd_bus_message;
struct wl_event_source;
struct wlr_keyboard_key_event;

namespace andromeda {

  class Keyboard;
  struct PolicyContext;

  // input.accessibility.screen_reader: runs Orca and offers it the keyboard as org.freedesktop.a11y.KeyboardMonitor
  // (docs/accessibility.md §1). The bus name, the process and the timers exist only while the reader is on, and only
  // the process started here may call.
  class ScreenReader {
  public:
    explicit ScreenReader(const PolicyContext& context);
    ~ScreenReader();
    ScreenReader(const ScreenReader&) = delete;
    ScreenReader& operator=(const ScreenReader&) = delete;

    void setEnabled(bool enabled);
    // True: the reader took the key. `modifiers` are those in effect before it; `reserved` keys are never taken.
    [[nodiscard]] bool
    key(Keyboard& keyboard, wlr_keyboard_key_event& event, uint32_t modifiers, bool reserved);
    void forget(const Keyboard& keyboard);
    // Why the reader turned itself off; empty otherwise.
    [[nodiscard]] const std::string& notice() const { return m_notice; }
    // The running reader's process; -1 while there is none.
    [[nodiscard]] pid_t pid() const { return m_pid; }

  private:
    static int onCall(sd_bus_message* message, void* data, sd_bus_error* error);
    static int onName(sd_bus_message* reply, void* data, sd_bus_error* error);
    static int onNameOwnerChanged(sd_bus_message* signal, void* data, sd_bus_error* error);
    static int onExit(int fd, uint32_t mask, void* data);
    static int onRepeat(void* data);

    void apply(ReaderEvent event);
    void ownName();
    void publish();
    void releaseName();
    void start();
    void stop();
    void endProcess();
    void dropClient();
    void giveUp(ReaderEvent cause);
    void answer(sd_bus_message* message);
    void emit(Keyboard& keyboard, uint32_t code, uint32_t modifiers, bool released);
    void stopRepeat();

    const PolicyContext& m_context;
    ReaderLife m_life;
    ReaderGrabs m_grabs;
    std::unique_ptr<bus::Client> m_bus;
    std::string m_client; // the reader's unique bus name, once its process id was checked
    std::string m_notice;
    pid_t m_pid = -1;
    int m_pidfd = -1;
    wl_event_source* m_exitSource = nullptr;
    wl_event_source* m_repeatTimer = nullptr;
    Keyboard* m_repeatKeyboard = nullptr;
    uint32_t m_repeatCode = 0;
  };

} // namespace andromeda
