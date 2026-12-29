#pragma once

#include "settings/keybind_parse.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <wayland-server-core.h>
#include <xkbcommon/xkbcommon.h>

struct wlr_input_device;
struct wlr_keyboard;

namespace andromeda {

  struct PolicyContext;

  // One keyboard of the seat, physical or virtual: its keymap and layout, and what became of its held keys. Its events
  // go to KeyEntry.
  class Keyboard {
  public:
    // Hears nothing before start(). A `virtualDevice` owns its keymap and groups; compositor configuration
    // and layout synchronization must not replace or rotate them.
    Keyboard(const PolicyContext& context, wlr_input_device* device, bool virtualDevice);
    ~Keyboard();

    Keyboard(const Keyboard&) = delete;
    Keyboard& operator=(const Keyboard&) = delete;

    void start();

    [[nodiscard]] wlr_keyboard* wlr() const { return m_keyboard; }
    [[nodiscard]] bool virtualDevice() const { return m_virtual; }
    [[nodiscard]] const std::string& deviceName() const { return m_deviceName; }

    // Takes the settings, and `keymap` when it is a physical keyboard; null: none compiled.
    void applyConfig(xkb_keymap* keymap);
    // Lock the next XKB group, wrapping at the end. False when this physical
    // keyboard has fewer than two layouts.
    bool cycleLayout();
    // Adopt the source keyboard's effective layout when this keymap contains
    // the same named layout, without selecting this keyboard on the seat.
    void syncLayoutFrom(const Keyboard& source);
    // Select a named layout on this physical keyboard without making it the
    // seat's active input device. False when the keymap lacks that layout.
    bool setLayoutByName(std::string_view name);
    // The accessibility keyboard types the keys of `source`, so it takes that keymap, layout and repeat.
    void adoptKeymap(const Keyboard& source);
    // The compositor is changing the layout itself: the modifiers event is no input.
    [[nodiscard]] bool syncingLayout() const { return m_syncingLayout; }
    // True once per real effective-group transition. Initial setup, config reloads,
    // and compositor-driven synchronization update the tracked index directly.
    [[nodiscard]] bool takeLayoutChange();

    // Keycodes whose press the compositor took, so neither half of the
    // event reaches clients. A focus enter must exclude them: the client never
    // saw the press and will never see the release.
    [[nodiscard]] const std::unordered_set<uint32_t>& consumed() const { return m_consumedKeycodes; }
    [[nodiscard]] std::unordered_set<uint32_t>& consumed() { return m_consumedKeycodes; }
    // Keycodes whose press reached the focused client, so an input method that takes the keyboard before the release
    // does not get it instead.
    [[nodiscard]] std::unordered_set<uint32_t>& clientKeys() { return m_clientKeycodes; }
    // A key taken before the bindings: a press joins the consumed keys, its release leaves them.
    void withholdKey(uint32_t keycode, bool pressed);
    // The releases land elsewhere (another VT, an inactive session): forget the pressed keys and end each held action.
    // Otherwise the stale entry swallows a later, unrelated release.
    void forgetConsumedKeycodes();

    // `bind` runs again and again while `keycode` is down, when it may repeat.
    void armRepeat(const Keybind& bind, uint32_t keycode);
    void cancelRepeat();
    // `keycode` came up: ends the repeat it holds.
    void endRepeat(uint32_t keycode);
    // `bind` runs when `keycode` comes up.
    void holdRelease(uint32_t keycode, Keybind bind);
    void runReleaseBind(uint32_t keycode);
    void endReleaseBinds();

  private:
    static void onModifiers(wl_listener* listener, void* data);
    static void onKey(wl_listener* listener, void* data);
    static void onDestroy(wl_listener* listener, void* data);
    static int onRepeatTimer(void* data);

    void handleDestroy();
    void setLayout(xkb_layout_index_t group);

    const PolicyContext& m_context;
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
    std::unordered_set<uint32_t> m_consumedKeycodes;
    std::unordered_set<uint32_t> m_clientKeycodes;
    // Release actions of binds whose key is still down, by keycode.
    std::unordered_map<uint32_t, Keybind> m_releaseBinds;
  };

} // namespace andromeda
