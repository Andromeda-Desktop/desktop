#pragma once

#include "config/keybind_parse.h"
#include "input/key_pipeline.h"
#include "input/text_typing.h"

#include <string>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <wayland-server-core.h>
#include <xkbcommon/xkbcommon.h>

struct wlr_input_device;
struct wlr_input_method_keyboard_grab_v2;
struct wlr_keyboard;
struct wlr_keyboard_modifiers;

namespace andromeda {

  class Server;

  class Keyboard {
  public:
    Keyboard(Server& server, wlr_input_device* device);
    ~Keyboard();

    Keyboard(const Keyboard&) = delete;
    Keyboard& operator=(const Keyboard&) = delete;

    [[nodiscard]] wlr_keyboard* wlr() const { return m_keyboard; }
    // Virtual keyboards own their keymap and groups; compositor configuration
    // and layout synchronization must not replace or rotate them.
    [[nodiscard]] bool virtualDevice() const { return m_virtual; }
    void applyConfig();
    // Lock the next XKB group, wrapping at the end. False when this physical
    // keyboard has fewer than two layouts.
    bool cycleLayout();
    // Adopt the source keyboard's effective layout when this keymap contains
    // the same named layout, without selecting this keyboard on the seat.
    void syncLayoutFrom(const Keyboard& source);
    // Select a named layout on this physical keyboard without making it the
    // seat's active input device. False when the keymap lacks that layout.
    bool setLayoutByName(std::string_view name);
    // Keycodes whose press a compositor bind consumed, so neither half of the
    // event reaches clients. A focus enter must exclude them: the client never
    // saw the press and will never see the release.
    [[nodiscard]] const std::unordered_set<uint32_t>& consumedKeycodes() const { return m_consumedKeycodes; }
    // Forget consumed keys whose release will never arrive, for example after a
    // VT switch. Otherwise the stale entry swallows a later, unrelated release.
    // The releases land elsewhere (another VT, an inactive session): forget the pressed keys and end each held action.
    void forgetConsumedKeycodes();
    // A key the accessibility filter took: this device's own press reaches no client, so a focus enter excludes it.
    void withholdKey(uint32_t keycode, bool pressed);
    // The accessibility keyboard types the keys of `source`, so it takes that keymap, layout and repeat.
    void adoptKeymap(const Keyboard& source);
    void prepareInputCapture(bool ending);
    // Runs a key through the pipeline after the bindings stage, as dsk_shell_v1 key needs. The key is the one in the
    // current layout whose lowest level yields `keysym`; a key above the base level carries its level's modifiers.
    // Returns its evdev keycode, or nullopt when the keymap has no such key or an input-capture session owns the
    // keyboard.
    std::optional<uint32_t> injectKeysym(xkb_keysym_t keysym, uint32_t state);
    // Same pipeline entry for a known evdev keycode. A modifier key also updates the seat modifier state.
    void injectKeycode(uint32_t keycode, uint32_t state);
    // Types finished text into the focused window as key presses, as dsk_shell_v1 insert_text needs without a text
    // input. Held and locked modifiers do not reach it. Returns how many characters it could not type.
    size_t typeText(std::string_view text);

  private:
    // False when it typed nothing.
    bool typeRun(const TypedRun& run);
    void sendSeatModifiers(wlr_keyboard_modifiers modifiers);
    [[nodiscard]] bool inputCaptureOwnsKeyboard() const;
    static void onModifiers(wl_listener* listener, void* data);
    static void onKey(wl_listener* listener, void* data);
    static void onDestroy(wl_listener* listener, void* data);

    void handleModifiers();
    void handleKey(void* data);
    // Pipeline stages 3, 4, 6 and 7; stages 1, 2 and 5 are empty slots.
    KeyResult editShortcutStage(KeyEvent& event);
    KeyResult bindingsStage(KeyEvent& event);
    KeyResult inputMethodStage(KeyEvent& event);
    KeyResult focusedClientStage(KeyEvent& event);
    void handleDestroy();
    void setLayout(xkb_layout_index_t group);
    // Report a real effective-group transition. Initial setup, config reloads,
    // and compositor-driven synchronization update the tracked index directly.
    void notifyLayoutIfChanged();
    // The input-method grab for this keyboard, or null when none applies. Always null while locked, so an IME cannot
    // keylog the lock screen.
    [[nodiscard]] wlr_input_method_keyboard_grab_v2* activeInputMethodGrab() const;
    void armRepeat(const Keybind& bind, uint32_t keycode);
    void cancelRepeat();
    static int onRepeatTimer(void* data);

    // Per-event state shared by handleKey and the bindings stage; valid only during a pipeline run.
    struct KeyContext {
      const xkb_keysym_t* syms;
      int nsyms;
      uint32_t rawSym;
      bool modifierOnly;
      uint32_t modifiers;
    };
    const KeyContext* m_context = nullptr;
    std::optional<Keybind> m_modifierTap;
    KeyPipeline m_pipeline;

    Server* m_server = nullptr;
    wlr_keyboard* m_keyboard = nullptr;
    bool m_virtual = false;
    std::string m_deviceName;
    bool m_syncingLayout = false;
    xkb_layout_index_t m_lastNotifiedLayout = XKB_LAYOUT_INVALID;

    wl_listener m_modifiers{};
    wl_listener m_key{};
    wl_listener m_destroy{};

    // A held repeat bind runs again every interval until its key is released; set only while the timer exists.
    struct KeyRepeat {
      Keybind bind;
      uint32_t keycode = 0;
      int intervalMs = 0;
    };
    std::optional<KeyRepeat> m_repeat;
    wl_event_source* m_repeatTimer = nullptr; // made in the constructor, removed in the destructor; null: no repeat
    // Keycodes whose press a keybind consumed, so the release is withheld from the focused client too.
    std::unordered_set<uint32_t> m_consumedKeycodes;
    // Keycodes whose press reached the focused client, so an input method that takes the keyboard before the release
    // does not get it instead.
    std::unordered_set<uint32_t> m_clientKeycodes;
    // Release actions of binds whose key is still down, by keycode.
    std::unordered_map<uint32_t, Keybind> m_releaseBinds;
    void runReleaseBind(uint32_t keycode);
    void endReleaseBinds();
  };

} // namespace andromeda
