#pragma once

#include "input/key_pipeline.h"
#include "policy/key_entry.h"

#include <cstdint>
#include <optional>
#include <set>
#include <string_view>
#include <utility>
#include <xkbcommon/xkbcommon.h>

struct wlr_input_method_keyboard_grab_v2;
struct wlr_keyboard_modifiers;

namespace andromeda {

  struct PolicyContext;
  struct TypedRun;

  // Every key of every keyboard goes through here, one stage after the other. The order is that of KeyStage and is set
  // nowhere else; the constructor says which part stands behind each stage.
  class KeyDispatch final : public KeyEntry {
  public:
    explicit KeyDispatch(const PolicyContext& context);

    KeyDispatch(const KeyDispatch&) = delete;
    KeyDispatch& operator=(const KeyDispatch&) = delete;

    void key(Keyboard& keyboard, wlr_keyboard_key_event& event) override;
    void modifiers(Keyboard& keyboard) override;
    void removed(Keyboard& keyboard) override;
    std::optional<uint32_t> injectKeysym(Keyboard& keyboard, xkb_keysym_t keysym, uint32_t state) override;
    void injectKeycode(Keyboard& keyboard, uint32_t keycode, uint32_t state) override;
    size_t typeText(Keyboard& keyboard, std::string_view text) override;

    // An input capture that takes the keys begins, or is `ending`.
    void prepareInputCapture(Keyboard& keyboard, bool ending);

  private:
    KeyResult beforeDesktopStage(KeyEvent& event);
    KeyResult accessibilityStage(KeyEvent& event);
    KeyResult largeTextStage(KeyEvent& event);
    KeyResult heldShortcutStage(KeyEvent& event);
    KeyResult capturedVirtualStage(KeyEvent& event);
    KeyResult activityStage(KeyEvent& event);
    KeyResult confirmationStage(KeyEvent& event);
    KeyResult inputCaptureStage(KeyEvent& event);
    KeyResult lockPendingStage(KeyEvent& event);
    KeyResult screenReaderStage(KeyEvent& event);
    KeyResult editShortcutStage(KeyEvent& event);
    KeyResult bindingsStage(KeyEvent& event);
    KeyResult inputMethodStage(KeyEvent& event);
    KeyResult focusedClientStage(KeyEvent& event);

    // False when it typed nothing.
    bool typeRun(Keyboard& keyboard, const TypedRun& run);
    void sendSeatModifiers(Keyboard& keyboard, wlr_keyboard_modifiers modifiers);
    [[nodiscard]] bool inputCaptureOwnsKeyboard() const;
    // The input-method grab for this keyboard, or null when none applies. Always null while locked, so an IME cannot
    // keylog the lock screen.
    [[nodiscard]] wlr_input_method_keyboard_grab_v2* activeInputMethodGrab(const Keyboard& keyboard) const;

    const PolicyContext& m_context;
    KeyPipeline m_pipeline;
    // Keys that went down before the desktop showed, or as the stop key past an input capture, by keyboard: their
    // releases belong to nobody either.
    std::set<std::pair<const Keyboard*, uint32_t>> m_keysForNobody;
  };

} // namespace andromeda
