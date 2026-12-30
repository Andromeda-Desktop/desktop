#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>

struct wlr_keyboard_key_event;

namespace andromeda {

  class Keyboard;
  struct KeyContext;

  // Mirrors wlr_keyboard_key_event so a stage reads the same fields as the raw event. `state` is a
  // wl_keyboard_key_state value.
  struct KeyEvent {
    uint32_t time_msec = 0;
    uint32_t keycode = 0;
    uint32_t state = 0;
    Keyboard* keyboard = nullptr;
    wlr_keyboard_key_event* device = nullptr; // null for a synthetic key
    KeyContext* context = nullptr;            // null for a synthetic key; filled by Activity
  };

  enum class KeyResult {
    Pass,    // the next stage sees the event
    Consume, // no later stage sees the event
    Replace, // the stage rewrote the event in place; the next stage sees the new one
  };

  // Stage order is the enum order. A slot with no stage passes.
  enum class KeyStage : size_t {
    BeforeDesktop,       // a press while the login screen's last picture covers the desktop, and its release
    AccessibilityFilter, // slow, sticky and bounce keys; what it lets through comes back on its own keyboard
    LargeText,           // observes only
    HeldShortcut,        // observes only: a release ends a held global shortcut, whoever takes the key after it
    CapturedVirtual,     // an input capture keeps virtual keyboards out
    Activity,            // observes only: the user is there; reads the key's symbols for the stages after it
    Confirmation,        // a warning on screen keeps virtual keyboards out
    InputCapture,        // the captured keys, but for the ways out of it
    LockPending,         // a press between the lock request and the lock
    ScreenReader,        // the reader's own commands
    EditShortcuts,       // Mac-style Super edit chords
    Bindings,            // compositor bindings, warnings, pickers and the overview
    SnippetMatcher,      // observes only; empty until M6
    InputMethodGrab,
    FocusedClient,
    Count,
  };

  class KeyPipeline {
  public:
    using Stage = std::function<KeyResult(KeyEvent&)>;

    void set(KeyStage slot, Stage stage) { m_stages[static_cast<size_t>(slot)] = std::move(stage); }

    // Runs every stage in order. Returns Consume when a stage consumed the event, else Pass.
    KeyResult run(KeyEvent& event) const { return runFrom(static_cast<KeyStage>(0), event); }

    // Entry point for synthetic keys (dsk_shell_v1 insert_text/key): no binding fires on them; they start at the
    // input-method grab.
    KeyResult runAfterBindings(KeyEvent& event) const { return runFrom(KeyStage::InputMethodGrab, event); }

  private:
    KeyResult runFrom(KeyStage first, KeyEvent& event) const;

    std::array<Stage, static_cast<size_t>(KeyStage::Count)> m_stages;
  };

} // namespace andromeda
