#pragma once

#include "input/modifier_tap.h"
#include "input/shortcuts_inhibit.h"
#include "protocols/action_trail.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include <wayland-server-core.h>

struct wlr_keyboard_shortcuts_inhibit_manager_v1;
struct wlr_keyboard_shortcuts_inhibitor_v1;
struct wlr_surface;

namespace andromeda {

  enum class KeybindAction;
  enum class WheelDirection;
  class Keyboard;
  struct Keybind;
  struct PolicyContext;

  // Input: the user's own key, wheel, tap or hot corner ran the action. Program: IPC or the compositor itself.
  // SeatPress is the initial key press on a hardware keyboard, not repeats, gestures or virtual devices.
  enum class KeybindSource : uint8_t { Input, Program, SeatPress };

  // Which configured bind a key, wheel turn, button or lone modifier runs, and running it. It holds what that depends
  // on over time: the submaps, the cooldowns, the pressed modifier, and who turned the shortcuts off.
  class Keybinds {
  public:
    // `nested`: another compositor runs around this one and keeps Super, so Alt is the default mod key.
    Keybinds(const PolicyContext& context, bool nested);
    ~Keybinds();
    Keybinds(const Keybinds&) = delete;
    Keybinds& operator=(const Keybinds&) = delete;

    // Runs a parsed action. Shared by the keybind path and the IPC `msg` command.
    bool executeKeybindAction(
        const Keybind& bind, KeybindSource source, std::string* error = nullptr, bool* cooldownBlocked = nullptr
    );
    // The source of the action running now; Program outside executeKeybindAction.
    [[nodiscard]] KeybindSource keybindSource() const { return m_keybindSource; }

    std::optional<Keybind>
    handleKeybind(uint32_t keysym, uint32_t rawKeysym, uint32_t modifiers, const Keyboard& keyboard);
    // The bind this press would fire, without running it. Null when nothing
    // matches (locked sessions match nothing, matching handleKeybind).
    [[nodiscard]] const Keybind* matchKeybind(uint32_t keysym, uint32_t rawKeysym, uint32_t modifiers) const;
    bool handleWheelBind(WheelDirection direction, uint32_t modifiers);
    // Null when no bind matched or its action declined. A throttled bind still
    // returns its chord so the caller can consume the press.
    std::optional<Keybind> handleMouseBind(uint32_t button, uint32_t modifiers, bool* actionExecuted = nullptr);
    // The virtual terminal this key asks for; 0 for any other key.
    [[nodiscard]] static unsigned vtSwitchTarget(uint32_t keysym, uint32_t modifiers);
    bool handleVtSwitch(uint32_t keysym, uint32_t modifiers);

    // The modifier-only bind that a lone tap of this key would run now.
    [[nodiscard]] const Keybind* modifierTapBind(std::span<const uint32_t> keysyms, uint32_t modifiers) const;
    void armModifierTap(const void* source, uint32_t keycode, std::span<const uint32_t> keysyms, uint32_t modifiers);
    [[nodiscard]] std::optional<Keybind> releaseModifierTap(const void* source, uint32_t keycode);
    void cancelModifierTap() { m_modifierTap.cancel(); }

    // The release action of a press bind, ready to run when its key or button comes up.
    [[nodiscard]] std::optional<Keybind> releasePhase(const Keybind& press) const;
    void runReleasePhase(const Keybind& release);
    // Whether `action` confirms the visible confirmation dialog.
    [[nodiscard]] bool confirmsVisibleDialog(KeybindAction action) const;

    [[nodiscard]] uint32_t modKey() const;
    [[nodiscard]] std::string_view modKeyName() const;

    [[nodiscard]] const std::string& activeSubmap() const;
    // Distinct from activeSubmap(): the stack can hold an entry whose name is
    // empty, and the submap-reset action keys off depth, not the name.
    [[nodiscard]] bool inSubmap() const { return !m_activeSubmaps.empty(); }
    void pushSubmap(const std::string& name);
    void popSubmap();

    // Follows the clients that ask to get every key themselves, from now until detachInhibitManager.
    void attachInhibitManager(wlr_keyboard_shortcuts_inhibit_manager_v1* manager);
    void detachInhibitManager();
    [[nodiscard]] bool keyboardShortcutsInhibited() const;
    bool toggleKeyboardShortcutsInhibit();
    // Reconcile existing client inhibitors after a window's rule or the user's override changes.
    void refreshKeyboardShortcutsInhibitors();
    void clearManualShortcutsInhibit() { m_manualShortcutsInhibit.clear(); }

    // The configured binds were replaced.
    void configChanged() { m_bindCooldowns.clear(); }

  private:
    struct BindCooldown {
      std::string submap;
      uint32_t modifiers = 0;
      bool useMod = false;
      bool modifierOnly = false;
      uint32_t keysym = 0;
      WheelDirection wheel{};
      uint32_t mouseButton = 0;
      std::chrono::steady_clock::time_point lastTriggered;
    };
    struct ShortcutsInhibitorWatch {
      Keybinds* owner = nullptr;
      wlr_keyboard_shortcuts_inhibitor_v1* inhibitor = nullptr;
      // Preserve the user's manual deactivation while a rule temporarily prevents client inhibition.
      bool requestedActive = true;
      wl_listener destroy{};
    };

    static void onNewShortcutsInhibitor(wl_listener* listener, void* data);
    static void onShortcutsInhibitorDestroy(wl_listener* listener, void* data);

    bool cooldownAllows(const Keybind& bind);
    // Re-evaluates alone rules on every workspace whose arrange is still pending.
    void refreshPendingAloneRules();
    [[nodiscard]] bool clientShortcutsInhibitAllowed(wlr_surface* surface) const;

    const PolicyContext& m_context;
    bool m_nested = false;
    std::vector<BindCooldown> m_bindCooldowns;
    trail::Repeats m_actionRepeats;
    std::vector<std::string> m_activeSubmaps;
    ModifierTapState m_modifierTap;
    KeybindSource m_keybindSource = KeybindSource::Program;
    wl_listener m_newShortcutsInhibitor{};
    std::vector<std::unique_ptr<ShortcutsInhibitorWatch>> m_shortcutsInhibitors;
    ManualShortcutsInhibit m_manualShortcutsInhibit;
  };

} // namespace andromeda
