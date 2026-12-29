#pragma once

#include "settings/key_assist.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

struct wl_event_source;
struct wlr_keyboard;
struct wlr_keyboard_key_event;

namespace andromeda {

  class Keyboard;
  struct PolicyContext;

  // Joins KeyAssist to the compositor, which treats its keyboard as hardware; mouse keys use the AssistPointer.
  class AssistKeyboard {
  public:
    explicit AssistKeyboard(const PolicyContext& context);
    ~AssistKeyboard();

    AssistKeyboard(const AssistKeyboard&) = delete;
    AssistKeyboard& operator=(const AssistKeyboard&) = delete;

    // True for the compositor keyboard of this class, which is never filtered again.
    [[nodiscard]] static bool owns(const wlr_keyboard* keyboard);

    void configure(const KeyAssistSettings& settings);
    // A physical keyboard's key. True when the filter takes it: wlroots then leaves that keyboard's xkb state alone.
    [[nodiscard]] bool filter(Keyboard& source, wlr_keyboard_key_event& event);
    // A button of any pointer. Call it after the button was delivered, so a client sees a latched modifier with it.
    void pointerButton(uint32_t button, bool pressed);
    void interrupt();
    void sourceRemoved(uintptr_t source);
    // The releases land elsewhere (another VT): let go of everything.
    void reset();

  private:
    struct KeyboardDeleter {
      void operator()(wlr_keyboard* keyboard) const;
    };

    static int onTimer(void* data);

    [[nodiscard]] AssistKey keyFor(const Keyboard& source, uint32_t code) const;
    [[nodiscard]] Keyboard* keyboardFor(const wlr_keyboard* keyboard) const;
    [[nodiscard]] bool hasPhysicalKeyboard() const;
    [[nodiscard]] bool shortcutsBlocked() const;
    // Of a key held down on the compositor keyboard.
    [[nodiscard]] std::span<const uint32_t> keysyms(uint32_t code) const;
    [[nodiscard]] bool tapRuns(uint32_t code) const;
    // Performs the actions in order, also those an action of this run brings about.
    void run(KeyAssistResult result);
    void perform(const KeyAssistAction& action);
    void sendKey(uint32_t code, bool pressed);
    void createKeyboard();
    void sendButton(uint32_t button, bool pressed);
    void toggle(const KeyAssistAction& action);
    void publish();
    void arm();
    void retire();

    const PolicyContext& m_context;
    KeyAssist m_assist;
    std::unique_ptr<wlr_keyboard, KeyboardDeleter> m_keyboard;
    wl_event_source* m_timer = nullptr; // made when a time is first waited for
    std::optional<uint64_t> m_wake;
    std::vector<KeyAssistAction> m_queue;
    bool m_running = false;
    bool m_clicking = false; // its own button is being sent
    uint32_t m_latched = 0;  // as the shell last heard them
    uint32_t m_locked = 0;
  };

} // namespace andromeda
