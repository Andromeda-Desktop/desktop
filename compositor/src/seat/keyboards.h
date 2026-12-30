#pragma once

#include "seat/keyboard_layout.h"
#include "seat/surface_layouts.h"
#include "util/listener.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct wlr_input_device;
struct wlr_keyboard;
struct wlr_surface;
struct xkb_keymap;

namespace andromeda {

  class Keyboard;
  class KeyboardLeds;
  class MainLoopWorker;
  class SystemKeymapQuery;
  enum class KeyboardGrab : uint8_t;
  struct PolicyContext;

  struct KeyboardLayoutState {
    std::vector<std::string> names;
    uint32_t currentIndex = 0;
    xkb_keymap* keymap = nullptr; // the keyboard's own; not referenced
  };

  // The keyboards of the seat, and what they share: the layout, the lock lights and the held modifiers.
  class Keyboards {
  public:
    explicit Keyboards(const PolicyContext& context);
    ~Keyboards();
    Keyboards(const Keyboards&) = delete;
    Keyboards& operator=(const Keyboards&) = delete;

    [[nodiscard]] const std::vector<std::unique_ptr<Keyboard>>& all() const { return m_keyboards; }
    void add(wlr_input_device* device);
    // Destroys `keyboard`.
    void remove(Keyboard* keyboard);
    // Destroys every keyboard; the list stays readable, and empty.
    void clear();

    // The lock lights follow the keyboards between these two calls.
    void startLeds();
    void stopLeds();
    void refreshLeds();
    [[nodiscard]] bool syncingLocks() const;

    // Combined state across independent keyboard devices. Media and brightness keys commonly come from a device
    // separate from held modifiers. An input method's mirrored keyboard is not independent and is excluded.
    [[nodiscard]] uint32_t modifiers(bool includeCaptured = false) const;
    // Whether a bind took the press of this key, so no client saw it.
    [[nodiscard]] bool keyConsumed(wlr_keyboard* keyboard, uint32_t keycode) const;
    // Drop every keyboard's consumed-press bookkeeping, for transitions that eat the matching releases.
    void forgetConsumedKeycodes();
    void rememberInputSource(Keyboard& keyboard);
    // The keyboard whose state a key the compositor makes up is sent with. Null without a keyboard.
    [[nodiscard]] Keyboard* synthetic() const;
    // The physical keyboard whose layout the others follow. Null without one.
    [[nodiscard]] Keyboard* layoutSource() const { return m_layoutSource; }

    // The layouts of the canonical physical keyboard, and the one in effect.
    // Nullopt when no configured physical keyboard exists.
    [[nodiscard]] std::optional<KeyboardLayoutState> layoutState() const;
    // Lock the next group on one physical keyboard, then synchronize matching named layouts across the others.
    bool cycleLayout();
    // Switch to a named layout through a compatible physical keyboard; false when none has it.
    bool setLayout(std::string_view layout);
    // `origin` changed groups through real input. It becomes the canonical source for IPC state and synchronization.
    void layoutChanged(Keyboard* origin);
    // Leaves a layout that types no Latin letters, such as Nepali, for one that does while the session is locked: a
    // password typed in the wrong script fails with no hint why. The layout can still be changed on the lock screen.
    void usePasswordLayout();
    void restoreLayoutAfterLock();

    // The keymap compiled from `names`, shared by every keyboard that resolves to the same names: each keyboard device
    // otherwise compiles and keeps its own copy. Returns a new reference the caller unrefs, or null on failure.
    xkb_keymap* compileKeymap(const XkbNames& names);
    // systemd-localed's keymap, for keyboards whose config sets no XKB names. Empty when unused or unavailable.
    [[nodiscard]] const XkbNames& systemKeymap() const { return m_systemKeymap; }
    // Re-read the system keymap on a worker when the config uses it; reloads the keymaps when it changed.
    void refreshSystemKeymap();
    // Its worker belongs to the display's event loop.
    void stopSystemKeymap();
    // Every keyboard compiles its keymap again and takes its settings.
    void reloadKeymaps();

    // The one way keyboard focus reaches a surface. Toplevels, layer-shell surfaces and the lock screen all route
    // through here so that input.keyboard.track_layout sees every focus change.
    void enter(wlr_surface* surface, KeyboardGrab grab);
    void clearFocus();
    // The surface that asked for the keyboard under the login picture and gets it afterwards. Null without one.
    [[nodiscard]] wlr_surface* waitingFocus() const { return m_waiting.surface; }
    // False when no surface waits.
    bool enterWaiting();

  private:
    struct WaitingFocus {
      wlr_surface* surface = nullptr;
      KeyboardGrab grab{};
      Listener unmap;
      Listener destroy;
    };

    void setWaiting(wlr_surface* surface, KeyboardGrab grab);
    void dropWaiting();
    void syncLayout(Keyboard* source);
    void configure(Keyboard& keyboard);
    bool adoptSystemKeymap(XkbNames names);

    const PolicyContext& m_context;
    SurfaceLayoutMemory m_surfaceLayouts;
    // The layout the lock left for one that types Latin letters; unlocking goes back to it. Empty when it stayed.
    std::string m_layoutBeforeLock;
    Keyboard* m_layoutSource = nullptr;
    Keyboard* m_inputSource = nullptr;
    XkbNames m_systemKeymap;
    // Last keymap compileKeymap built and the names it came from.
    XkbNames m_compiledKeymapNames;
    xkb_keymap* m_compiledKeymap = nullptr;
    // localed D-Bus reads; created at the first input config reload.
    std::unique_ptr<MainLoopWorker> m_keymapWorker;
    std::unique_ptr<SystemKeymapQuery> m_keymapQuery;
    std::unique_ptr<KeyboardLeds> m_leds;
    std::vector<std::unique_ptr<Keyboard>> m_keyboards;
    WaitingFocus m_waiting;
  };

} // namespace andromeda
