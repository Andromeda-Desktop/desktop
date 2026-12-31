#pragma once

// Keybind vocabulary and the pure text-to-struct parsers over it. Split out of
// config.h so the parsing can be exercised without loading a config file.

#include "layout/layout.h"
#include "settings/effects.h"
#include "settings/snap.h"
#include "settings/window_position.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace andromeda {

  inline constexpr size_t kMaxWorkspaces = 64;

  enum class ModifierKey {
    Super,
    Alt,
    Control,
    Shift,
  };

  enum class WheelDirection {
    None,
    Up,
    Down,
    Left,
    Right,
  };

  enum class KeybindAction {
    None,
    Spawn,
    WindowClose,
    WindowCloseOrPowerOverlay,
    WindowKill,
    WindowMinimize,
    WindowRestoreMinimized,
    WorkspaceToggleShowDesktop,
    SessionQuit,
    WindowFocusLeft,
    WindowFocusRight,
    WindowFocusOrOutputLeft,
    WindowFocusOrOutputRight,
    WindowFocusUp,
    WindowFocusDown,
    WindowFocusOrWorkspaceUp,
    WindowFocusOrWorkspaceDown,
    WindowFocusSwitchFloating,
    WindowFocusOrOutputUp,
    WindowFocusOrOutputDown,
    ColumnMoveLeft,
    ColumnMoveRight,
    ColumnMoveToWorkspace,
    ColumnMoveToWorkspaceNext,
    ColumnMoveToWorkspacePrevious,
    WindowMoveOrOutputLeft,
    WindowMoveOrOutputRight,
    WindowMoveUp,
    WindowMoveDown,
    WindowMoveLeft,
    WindowMoveRight,
    WindowMoveOrWorkspaceUp,
    WindowMoveOrWorkspaceDown,
    WindowMoveOrOutputUp,
    WindowMoveOrOutputDown,
    WindowConsumeLeft,
    WindowConsumeOrExpelLeft,
    WindowConsumeRight,
    WindowConsumeOrExpelRight,
    WindowConsumeFromLeft,
    WindowConsumeFromRight,
    WindowCyclePrimaryExtent,
    WindowCyclePrimaryExtentBack,
    WindowSetPrimaryExtent,
    ToggleMaximize,
    ToggleMaximizeToEdges,
    ToggleFullscreen,
    ToggleFloating,
    TogglePinned,
    WindowFocusNext,
    WorkspaceSwitch,
    WindowMoveToWorkspace,
    WindowMoveToWorkspaceSilent,
    WindowMoveToWorkspaceSilentNext,
    WindowMoveToWorkspaceSilentPrevious,
    WindowMoveToWorkspaceNext,
    WindowMoveToWorkspacePrevious,
    ConfigReload,
    CursorHide,
    CursorShow,
    ScreenCastClear,
    ScreenCastSetOutput,
    ScreenCastSetWindow,
    ScreenCastFollowWindow,
    ScreenCastFollowOutput,
    ScreenCastFollowStop,
    KeyboardLayoutNext,
    KeyboardLayoutNextOrLauncher,
    KeyboardLayoutSet,
    ShortcutsInhibitToggle,
    LayoutScrollDrag,
    LayoutScrollLeft,
    LayoutScrollRight,
    LayoutScrollUp,
    LayoutScrollDown,
    OverviewToggle,
    OverviewOpen,
    OverviewClose,
    FpsOverlayToggle,
    WindowMoveToScratchpad,
    ScratchpadToggle,
    WindowRestoreFromScratchpad,
    WindowToggleScratchpad,
    ScratchpadFocusNext,
    Submap,
    WindowFocusId,
    WindowFocusWarpId,
    WorkspaceNext,
    WorkspacePrevious,
    OutputFocusLeft,
    OutputFocusRight,
    OutputFocusUp,
    OutputFocusDown,
    OutputFocusNext,
    OutputFocusPrevious,
    WindowMoveToOutputLeft,
    WindowMoveToOutputRight,
    WindowMoveToOutputUp,
    WindowMoveToOutputDown,
    WindowMoveToOutputNext,
    WindowMoveToOutputPrevious,
    ColumnMoveToOutputLeft,
    ColumnMoveToOutputRight,
    ColumnMoveToOutputUp,
    ColumnMoveToOutputDown,
    WorkspaceMoveToOutputLeft,
    WorkspaceMoveToOutputRight,
    WorkspaceMoveToOutputUp,
    WorkspaceMoveToOutputDown,
    WorkspaceSwapActiveOutputLeft,
    WorkspaceSwapActiveOutputRight,
    WorkspaceSwapActiveOutputUp,
    WorkspaceSwapActiveOutputDown,
    WorkspaceSwapActiveOutputNext,
    WorkspaceSwapActiveOutputPrevious,
    WindowModifyPrimaryExtent,
    WindowCenter,
    WindowMoveTo,
    WindowMoveBy,
    WorkspaceSetLayout,
    DpmsOff,
    DpmsOn,
    OutputDisable,
    OutputEnable,
    OutputToggle,
    WorkspaceMoveDown,
    WorkspaceMoveUp,
    ColumnCenter,
    ColumnFocusFirst,
    ColumnFocusLast,
    ColumnMoveToFirst,
    ColumnMoveToLast,
    WindowFocusPrevious,
    WindowSwapNext,
    WindowSwapPrevious,
    WindowSwapLeft,
    WindowSwapRight,
    WindowSwapUp,
    WindowSwapDown,
    LayoutMasterCountIncrease,
    LayoutMasterCountDecrease,
    WindowSetSecondaryExtent,
    WindowModifySecondaryExtent,
    WindowModifyWidthLeft,
    WindowModifyWidthRight,
    WindowModifyHeightUp,
    WindowModifyHeightDown,
    WindowCycleSecondaryExtent,
    WindowCycleSecondaryExtentBack,
    WindowFocusLast,
    WorkspaceFocusLast,
    EffectWindowSet,
    EffectWindowCycle,
    EffectWindowToggle,
    EffectWindowReset,
    EffectBorderSet,
    EffectBorderCycle,
    EffectBorderToggle,
    EffectBorderReset,
    EffectScreenSet,
    EffectScreenCycle,
    EffectScreenToggle,
    EffectScreenReset,
    EffectCursorSet,
    EffectCursorCycle,
    EffectCursorToggle,
    EffectCursorReset,
    ColumnToggleTabbed,
    ColumnSetDisplay,
    ColumnFocusTabNext,
    ColumnFocusTabPrevious,
    ColumnFocusTab,
    ColumnMoveTabNext,
    ColumnMoveTabPrevious,
    ColumnToggleTabBar,
    ColumnShowTabBar,
    ColumnHideTabBar,
    ScratchpadWindowShowNext,
    ScratchpadWindowShowPrevious,
    LayoutToggleSplit,
    OutputSdrWhite,
    WindowSnap,
    WindowUnsnap,
    WindowSnapLayouts,
    WindowFrameLimit,
    WindowSetAside,
    Shell,
    ZoomIn,
    ZoomOut,
    ZoomReset,
    ZoomToggle,
    ScreenReaderToggle,
    FocusOrSpawn,
    RotationLockToggle,
    AgentStop,
    Count,
  };

  // Action payloads. Exactly one is valid for a given action, so they live in a variant.
  struct SpawnArg {
    std::string command;
    bool operator==(const SpawnArg&) const = default;
  };
  struct SubmapArg {
    std::string name;
    bool operator==(const SubmapArg&) const = default;
  };

  [[nodiscard]] inline bool validSubmapName(std::string_view name) {
    return !name.empty() && name != "disable" && !name.contains(']');
  }

  struct FractionArg {
    double fraction = 0.0;
    bool operator==(const FractionArg&) const = default;
  };
  struct WorkspaceIndex {
    size_t value = 0;
    bool operator==(const WorkspaceIndex&) const = default;
  };
  struct WorkspaceName {
    std::string value;
    bool operator==(const WorkspaceName&) const = default;
  };
  using WorkspaceReference = std::variant<WorkspaceIndex, WorkspaceName>;
  struct WorkspaceArg {
    WorkspaceReference reference;
    std::string output; // empty = positions use the cursor-preferred output, names resolve globally
    std::string window; // the window to move (window-move-to-workspace); empty = the focused window
    bool operator==(const WorkspaceArg&) const = default;
  };
  struct OutputArg {
    std::string output; // empty = the focused output
    bool operator==(const OutputArg&) const = default;
  };
  struct KeyboardLayoutArg {
    std::string name; // as XKB names it ("English (US)")
    bool operator==(const KeyboardLayoutArg&) const = default;
  };
  struct ScratchpadArg {
    std::string name; // empty = the implicit default scratchpad
    bool operator==(const ScratchpadArg&) const = default;
  };
  struct WindowIdArg {
    std::string id; // empty = the focused window
    bool operator==(const WindowIdArg&) const = default;
  };
  struct LayoutModeArg {
    std::optional<LayoutMode> mode; // nullopt toggles through toggleSequence
    std::vector<LayoutMode>
        toggleSequence; // distinct modes in toggle order; empty = scrolling, dwindle, master, floating
    bool operator==(const LayoutModeArg&) const = default;
  };
  struct SnapRegionArg {
    SnapSpot region = SnapRegion::Left;
    bool operator==(const SnapRegionArg&) const = default;
  };
  struct ColumnDisplayArg {
    ColumnDisplay display = ColumnDisplay::Normal;
    bool operator==(const ColumnDisplayArg&) const = default;
  };
  struct TabIndexArg {
    int index = 1; // counted from 1, or from the end when negative
    bool operator==(const TabIndexArg&) const = default;
  };
  struct QuitArg {
    bool skipConfirmation = false;
    bool operator==(const QuitArg&) const = default;
  };
  struct SdrWhiteArg {
    // SDR reference white in cd/m², in the same range the config's `sdr_white` accepts.
    double nits = 0.0;
    std::string output; // empty = the preferred output
    bool operator==(const SdrWhiteArg&) const = default;
  };

  struct EffectWindowArg {
    std::string name; // empty = cycle the underlying pool
    std::string id;   // empty = the focused owner
    bool operator==(const EffectWindowArg&) const = default;
  };
  struct EffectScreenArg {
    std::string name;   // empty = cycle the underlying pool
    std::string output; // empty = the preferred output
    bool operator==(const EffectScreenArg&) const = default;
  };
  struct EffectCursorArg {
    std::string name; // empty = cycle the underlying pool
    bool operator==(const EffectCursorArg&) const = default;
  };
  struct WindowMoveToArg {
    std::string id; // empty = the focused window
    WindowPosition position;
    bool operator==(const WindowMoveToArg&) const = default;
  };
  struct WindowMoveByArg {
    std::string id; // empty = the focused window
    int deltaX = 0;
    int deltaY = 0;
    bool operator==(const WindowMoveByArg&) const = default;
  };

  struct FrameLimitArg {
    std::optional<double> framesPerSecond; // 0: none; nullopt: what the window rules say
    std::string id;                        // empty = the focused window
    bool operator==(const FrameLimitArg&) const = default;
  };

  struct WindowAsideArg {
    // On the window's output, in logical pixels; a width of 0: back over the whole output.
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    std::string id; // empty = the focused window
    bool operator==(const WindowAsideArg&) const = default;
  };

  using KeybindPayload = std::variant<
      std::monostate, SpawnArg, SubmapArg, FractionArg, WorkspaceArg, OutputArg, KeyboardLayoutArg, ScratchpadArg,
      WindowIdArg, LayoutModeArg, ColumnDisplayArg, TabIndexArg, QuitArg, EffectWindowArg, EffectScreenArg,
      EffectCursorArg, SdrWhiteArg, WindowMoveToArg, WindowMoveByArg, SnapRegionArg, FrameLimitArg,
      WindowAsideArg>;

  struct Keybind {
    // What triggers the bind.
    std::string submap;
    uint32_t modifiers = 0;
    bool useMod = false;
    bool modifierOnly = false;
    uint32_t keysym = 0;
    WheelDirection wheel = WheelDirection::None;
    uint32_t mouseButton = 0; // evdev BTN_* code, 0 = not a mouse bind
    bool repeat = true;
    bool allowWhenLocked = false;
    bool allowWhenInhibited = false;
    int cooldownMs = 0;

    // What it does.
    KeybindAction action = KeybindAction::None;
    KeybindPayload payload;
    // Optional layer transition after the primary action is dispatched.
    std::optional<SubmapArg> submapAfter;
    // Action text (as parseAction reads it) run when the key or button whose press fired this bind comes up; empty =
    // none. A bind with only a release action has action None and consumes its press.
    std::string releaseAction;

    bool operator==(const Keybind&) const = default;
  };

  // The keybinds of the running config. Call it at use: a reload replaces the object.
  [[nodiscard]] const std::vector<Keybind>& keybindSettings();

  // Null unless the bind carries that payload alternative.
  template <typename Arg> [[nodiscard]] const Arg* payloadIf(const Keybind& bind) {
    return std::get_if<Arg>(&bind.payload);
  }

  // "reset" pops the current submap instead of pushing a new one. Recognised in
  // both the action and matcher so a default-context bind can be an emergency exit.
  [[nodiscard]] inline bool isSubmapReset(const SubmapArg& arg) { return arg.name == "reset"; }

  [[nodiscard]] inline bool isSubmapResetBind(const Keybind& bind) {
    const auto* arg = payloadIf<SubmapArg>(bind);
    return bind.action == KeybindAction::Submap && arg != nullptr && isSubmapReset(*arg);
  }

  enum class ActionArgKind : uint8_t {
    None,
    Command,
    Fraction,
    Workspace,
    WindowWorkspace,
    Output,
    OptionalOutput,
    KeyboardLayout,
    OptionalScratchpad,
    WindowId,
    OptionalWindowId,
    FractionDelta,
    LayoutMode,
    SnapRegion,
    ColumnDisplay,
    TabIndex,
    SkipConfirmation,
    WindowEffectSet,
    WindowEffectCycle,
    ScreenEffectSet,
    ScreenEffectCycle,
    CursorEffectSet,
    CursorEffectCycle,
    SdrWhite,
    WindowMoveTo,
    WindowMoveBy,
    FrameLimit,
    WindowAside,
  };

  struct ActionSpec {
    std::string_view name;  // e.g. "spawn", "workspace-switch", "window-close"
    std::string_view param; // "" for simple, "<cmd>" / "<workspace>[/<output>]" for parameterized
    // One line, no trailing period. `andromeda msg --help` and docs/user/actions.md render it verbatim, and a unit test
    // fails when the doc table and this table disagree.
    std::string_view summary;
    KeybindAction action;
    ActionArgKind argKind = ActionArgKind::None;
  };

  // Evdev BTN_* code for a canonical mouse button name such as "MouseBack", or 0 when the name is not one. Matching is
  // case-insensitive.
  [[nodiscard]] uint32_t mouseButtonFromName(std::string_view name);

  // Canonical name for an evdev BTN_* code, or nullptr for a button Andromeda does not name.
  [[nodiscard]] const char* mouseButtonName(uint32_t button);

  // The BTN_* code binds store for a pressed button. Mice report their thumb buttons as either BTN_SIDE/BTN_EXTRA or
  // BTN_BACK/BTN_FORWARD; both pairs map to BTN_SIDE/BTN_EXTRA.
  [[nodiscard]] uint32_t canonicalMouseButton(uint32_t button);

  // Parse a chord such as "Mod+Shift+h", "Ctrl+Alt+Delete", "Mod+WheelUp", "Mod+MouseBack", or "submap[resize],Escape".
  // Only the trigger fields are written; the action is set separately by parseAction. Returns false and leaves `output`
  // default-constructed on any malformed input.
  bool parseChord(std::string_view chord, Keybind& output);

  // The action text that unbinds a chord: [keybinds] "Mod+q" = "none" drops the built-in or an included bind.
  inline constexpr std::string_view kUnboundAction = "none";

  // Whether the session runs inside another one, as the environment at the first call says: the compositor sets these
  // variables itself once its socket is up.
  [[nodiscard]] bool nestedSession();

  // The WLR_MODIFIER_* bit `Mod` stands for with `general.mod_key` set to `configured`.
  [[nodiscard]] uint32_t modMask(std::optional<ModifierKey> configured);

  // True when two binds fire on the same trigger in the same submap, with `mod` the bit `Mod` stands for.
  [[nodiscard]] bool sameChord(const Keybind& left, const Keybind& right, uint32_t mod);

  // sameChord that keeps `Mod+x` and `Super+x` apart.
  [[nodiscard]] bool sameSpelling(const Keybind& left, const Keybind& right);

  // The chord and action as parseChord and parseAction accept them, so a bind written back reads the same. Empty when
  // the bind has no textual form (a keysym without a name, an action outside the spec table).
  [[nodiscard]] std::string formatChord(const Keybind& bind);
  [[nodiscard]] std::string formatAction(const Keybind& bind);

  // `chord` as formatChord spells it. A text that is no chord or has no such form stays as it is.
  [[nodiscard]] std::string canonicalChord(std::string_view chord);

  // Parse an action such as "window-close", "spawn:foot", "window-set-primary-extent:0.5", or
  // "workspace-switch:2/DP-1", writing the action and its payload into `output` without touching the trigger fields.
  // Numeric workspace selectors are positions; surround a name with double quotes when the name itself contains only
  // digits.
  bool parseAction(std::string_view value, Keybind& output);

  // Named action roots only; suppression and current-pool cycle have no named reference.
  struct EffectActionReference {
    std::string_view name;
    EffectKind kind;
    bool poolRequired;
  };
  [[nodiscard]] std::optional<EffectActionReference> effectActionReference(const Keybind& bind);

  std::span<const ActionSpec> actionSpecs();

  // The binds used when no config file supplies any.
  std::vector<Keybind> defaultKeybinds();

} // namespace andromeda
