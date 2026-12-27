#pragma once

#include "bar/bar_settings.h"
#include "config/config_types.h"
#include "dock/dock_settings.h"
#include "idle/idle_settings.h"
#include "notification/notification_settings.h"
#include "session/session_settings.h"
#include "ui/controls/button.h"
#include "ui/controls/color_swatch_preview.h"
#include "ui/palette.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <numeric>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

class SettingsControl;
class SpeechModels;
class SystemBus;
template <typename Client> class ModelList;
namespace picture_text {
  class Client;
}

namespace settings {

  enum class SettingsSection : std::uint8_t {
    Appearance,
    WindowStyle,
    Wallpaper,
    TextScale,
    Motion,
    Bar,
    Dock,
    Panels,
    Launcher,
    ControlCenter,
    Notifications,
    Desktop,
    Layout,
    Overview,
    Windows,
    Displays,
    Input,
    Devices,
    Shortcuts,
    Services,
    DateTime,
    Language,
    DefaultApps,
    Power,
    Security,
    Location,
    Calendar,
    Screenshot,
    TextInPictures,
    System,
    Shell,
    Setup,
    Hooks,
    Plugins,
    Accessibility,
    KeyboardHelp,
    HoverClick,
    Zoom,
    ReadAloud,
    LiveCaptions,
    VoiceTyping,
  };

  enum class SettingsCategory : std::uint8_t {
    // Everyday pages: top-level sidebar rows, never grouped.
    Pinned,
    Appearance,
    Desktop,
    Windows,
    Devices,
    Shortcuts,
    System,
    Advanced,
  };

  struct SettingsSectionDescriptor {
    SettingsSection section;
    SettingsCategory category;
    std::string_view id;
    std::string_view glyph;
    bool sidebar = true;
    // Show in the sidebar even with no registry entries (fully custom-content section).
    bool alwaysShow = false;
  };

  struct ToggleSetting {
    bool checked = false;
    bool enabled = true; // false renders the toggle in a disabled/non-interactive state
    // A toggle that writes a string key: `onValue` when on, `offValue` when off, to `valuePath`.
    std::vector<std::string> valuePath;
    std::string onValue;
    std::string offValue;
    std::string id; // stable key of a row without a config path
    // A row without a config path that commits itself (a system service); it calls `done` once the change landed.
    std::function<void(bool on, std::function<void()> done)> onChange;
    // A toggle that is stored as something other than its path: the writes a flip commits.
    std::function<std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>(bool on)> groupedCommit = {};
  };

  struct SelectOption {
    std::string value;
    std::string label;
    std::string description;
    ColorSwatchPreview preview = {};
    std::string tooltip;
  };

  // A bindable IPC command for the gesture action picker. `argsSpec` is the registry's argument
  // spec ("<id> [context]"), used for the argument field's placeholder and to decide whether the
  // row needs one at all. It is deliberately not part of the option label.
  struct GestureActionOption {
    SelectOption option;
    std::string argsSpec;
  };

  enum class SelectValueType : std::uint8_t {
    String,
    Integer,
    Boolean,
  };

  struct SelectSetting {
    std::vector<SelectOption> options;
    std::string selectedValue;
    bool clearOnEmpty = false;
    bool allowEmptySelection = false; // empty selectedValue shows a cleared select (no matching option)
    bool segmented = false;           // render as Segmented pill group instead of dropdown Select
    bool tiles = false;               // render as a row of preview tiles (mode, edge)
    SelectValueType valueType = SelectValueType::String; // storage type for option values
    float preferredWidth = 0.0F;                         // 0 = default settings dropdown width
    std::function<std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>(
        std::string_view selectedValue, const std::vector<std::string>& primaryPath
    )>
        groupedCommit;
    // Paths a grouped commit also takes back to their defaults (tile pickers only).
    std::function<std::vector<std::vector<std::string>>(std::string_view selectedValue)> groupedClears;
    // The user's values a grouped commit keeps across it (tile pickers only).
    std::function<std::vector<OverrideStash>(std::string_view selectedValue)> groupedStash;
  };

  struct SearchPickerSetting {
    std::vector<SelectOption> options;
    std::string selectedValue;
    std::string placeholder;
    std::string emptyText;
    float preferredHeight = 240.0F;
    // When set, replaces the default commit for the setting path.
    std::function<void(const std::string&)> onSelect;
  };

  // The unit of a factor, such as the magnifier's level: "2×", also in a translation.
  inline constexpr std::string_view kTimesSuffix = "×";

  struct SliderSetting {
    SliderSetting() = default;
    template <
        typename Value, typename MinValue, typename MaxValue, typename Step,
        typename = std::enable_if_t<
            std::is_arithmetic_v<Value>
            && std::is_arithmetic_v<MinValue>
            && std::is_arithmetic_v<MaxValue>
            && std::is_arithmetic_v<Step>>>
    SliderSetting(Value valueIn, MinValue minValueIn, MaxValue maxValueIn, Step stepIn, bool integerValueIn)
        : value(static_cast<double>(valueIn)), minValue(static_cast<double>(minValueIn)),
          maxValue(static_cast<double>(maxValueIn)), step(static_cast<double>(stepIn)), integerValue(integerValueIn) {}

    // Trailing invert control for signed radius-style sliders: the slider shows the
    // magnitude (0..max) and an inline toggle carries the sign (negative = concave).
    // Reserve renders an equal-width empty slot so sibling sliders stay column-aligned.
    enum class InvertSlot : std::uint8_t { None, Reserve, Toggle };

    double value = 0.0;
    double minValue = 0.0;
    double maxValue = 1.0;
    double step = 0.01;
    // Above 1: steps of equal ratio in place of `step` (Slider::setStepRatio).
    double stepRatio = 0.0;
    bool integerValue = false;
    InvertSlot invertSlot = InvertSlot::None;
    bool invertEnabled = true; // only meaningful when invertSlot == Toggle
    std::string valueSuffix;
    bool showValue = true; // false leaves the value text beside the track out
    // Optional: when set, called with the user's just-committed value and returns extra overrides
    // to commit atomically alongside it. Use for cross-field constraints (e.g. linked sliders).
    std::function<std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>(double committedValue)>
        linkedCommit;
  };

  enum class TextSettingBrowseMode : std::uint8_t {
    None = 0,
    SelectFolder,
    OpenFile,
  };

  struct TextSetting {
    std::string value;
    std::string placeholder;
    float width = 0.0F; // 0 = use default
    TextSettingBrowseMode browseMode = TextSettingBrowseMode::None;
    /// When browseMode == OpenFile, optional filter (e.g. `{".wav", ".ogg"}`); empty allows any file.
    std::vector<std::string> browseFileExtensions;
    /// When the current value is empty, open the file picker here if the path exists.
    std::string browseFallbackDirectory;
    /// Stored when the user clears the field; empty stores "".
    std::string emptyValue;
  };

  struct OptionalStepperSetting {
    std::optional<int> value;
    int minValue = 0;
    int maxValue = 100;
    int step = 1;
    int fallbackValue = 0;
    std::string unsetLabel;
    std::string customLabel;
  };

  /// Integer stepper (always has a value; no unset/custom segmented UI).
  struct StepperSetting {
    int value = 0;
    int minValue = 0;
    int maxValue = 100;
    int step = 1;
    /// Appended to the value display (e.g. `"s"` → `5s`). Empty = plain number.
    std::string valueSuffix;
  };

  struct ListSetting {
    std::vector<std::string> items;
    // When non-empty, the add UI presents a Select limited to these options (minus already-added values)
    // instead of a free-form text input, and row labels resolve to the option's friendly label.
    // Useful when the catalog of valid values is known.
    std::vector<SelectOption> suggestedOptions;
  };

  struct StringMapSetting {
    std::unordered_map<std::string, std::string> entries;
    std::vector<std::string> suggestedKeys;
    std::string keyPlaceholder;
    std::string valuePlaceholder;
  };

  struct SessionPanelActionsSetting {
    std::vector<SessionAction> items;
  };

  struct NotificationFiltersSetting {
    std::vector<NotificationFilter> items;
  };

  struct MultiSelectSetting {
    std::vector<SelectOption> options;
    std::vector<std::string> selectedValues;
    bool requireAtLeastOne = false; // disable removing the last selected entry
    bool persistUnselected = false; // persist the unchecked complement (denylist) instead of the selection
  };

  struct ButtonSetting {
    std::string label;
    std::function<void()> action;
    std::string glyph;
    ButtonVariant variant = ButtonVariant::Default;
    std::string value = {}; // stands before the button; with no label the row shows only this
  };

  // The keys of a shortcut; a click opens the page that changes them.
  struct KeysSetting {
    std::string shown; // "Super+Shift+C", empty without one
    std::function<void()> open;
  };

  struct ColorSpecPickerSetting {
    std::vector<ColorRole> roles;
    std::string selectedValue;
    bool allowNone = false;
    bool allowCustomColor = true;
    std::string noneLabel;
  };

  // One bindable gesture. `configured` is the stored binding, empty when it inherits; `defaultAction`
  // is what runs when it does, shown in the picker so "unset" never reads as "does nothing".
  struct GestureActionSetting {
    std::string gestureKey;
    std::string configured;
    std::string defaultAction;
  };

  // A row that shows what another page holds and opens it.
  struct PageLinkSetting {
    std::string id; // stable key of the row
    std::string value;
    std::function<void()> open;
  };

  // A menu that stands before a row's switch, such as the delay of Slow Keys.
  struct AsideSetting {
    std::vector<std::string> path;
    SelectSetting select;
  };

  using SettingControl = std::variant<
      ToggleSetting, SelectSetting, SliderSetting, TextSetting, OptionalStepperSetting, StepperSetting, ListSetting,
      StringMapSetting, SessionPanelActionsSetting, NotificationFiltersSetting, MultiSelectSetting,
      ButtonSetting, ColorSpecPickerSetting, SearchPickerSetting, GestureActionSetting, PageLinkSetting, KeysSetting>;

  // Visibility predicate, evaluated against the same Config the registry was built from
  // (the registry rebuilds on every config change). Capture snapshot values or read the
  // passed Config; never capture references.
  using SettingVisibility = std::function<bool(const Config&)>;

  struct SettingEntry {
    SettingsSection section = SettingsSection::Appearance;
    std::string group;
    std::string title;
    std::string subtitle;
    std::vector<std::string> path;
    // Paths the control writes next to `path`: the row counts as changed when any of them is, and undo resets them all.
    std::vector<std::vector<std::string>> linkedPaths = {};
    // Undo writes these in place of clearing: for a row that shows one part of a stored value.
    std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> resetWrites = {};
    SettingControl control;
    std::optional<AsideSetting> aside = {}; // its path is one of linkedPaths
    // The caption is the row's message (a storage or credential error) and shows whatever the row table says.
    bool captionAlways = false;
    std::string searchText;
    SettingVisibility visibleWhen; // empty = always visible
    bool fromSchema = false;       // built from a config schema RowSpec, not written by hand
    std::string detail = {};       // the sub-page the row stands on, as openDetail takes it; empty = the page itself
  };

  // Runtime conditions that gate optional sections (e.g. compositor-specific features).
  struct RegistryEnvironment {
    // The compositor's own settings, once its settings manager has sent them; null leaves their pages out.
    const SettingsControl* compositorSettings = nullptr;
    bool layoutBarStashed = false;              // desktop_layout::Snapshot::rowStashed
    bool layoutGlassStashed = false;            // desktop_layout::Snapshot::glassStashed
    bool andromedaCompositor = false;           // the session runs on the andromeda compositor
    bool andromedaOverviewCloseOnLaunchSupported = false;
    bool screencopySupported = false;           // lockscreen blurred desktop + screenshot features
    bool backgroundEffectBlurSupported = false; // hide compositor blur toggles without ext-background-effect-v1
    bool ddcutilAvailable = false;              // disable ddcutil toggle when ddcutil is not on PATH
    bool systemdUserManaged = false;            // disable systemd app launching when the shell is not a user unit
    bool gammaControlAvailable = false;         // hide night-light entries when gamma control is unavailable
    bool faceAvailable = false;                 // a face unlock camera (gazed) is present
    bool fingerprintAvailable = false;          // an fprintd reader is present
    bool lightSensorAvailable = false;          // System1 Sensors.HasLight
    bool presenceSensorAvailable = false;       // System1 Sensors.HasPresence
    // Mono Audio is WirePlumber's own setting: empty while it is not there, no row without a way to set it.
    std::optional<bool> monoAudio;
    std::function<void(bool on)> setMonoAudio;
    // Voices and languages of the speech features; null without them, which leaves their rows out.
    SpeechModels* speech = nullptr;
    // Scripts of the picture text reader; null leaves the Text in Pictures page out.
    ModelList<picture_text::Client>* pictureText = nullptr;
    std::vector<std::string> powerProfiles;    // power-profiles-daemon profiles; empty without the daemon
    std::string schedExtScheduler; // the running sched_ext scheduler; app priority (CPU weights) has no effect under it
    std::optional<std::size_t> backgroundActivityCount; // flagged background services at the last check; none = not checked
    std::function<void()> openActivity;
    std::function<void(std::string)> openDetail; // opens a hand-built detail page ("kind:title") on the current page
    // Opens the page with this id and highlights the row with this settingEntryKey, if any.
    std::function<void(std::string page, std::string highlight)> openPage;
    bool greeterSyncAvailable = false;          // hide greeter appearance sync when greeter is not installed
    std::vector<SelectOption> availableOutputs; // monitor selectors available on this machine
    bool batteryAvailable = false;
    bool systemBatteryAvailable = false;
    std::vector<SelectOption> batteryDeviceOptions;
    std::unordered_map<std::string, int> batteryWarningThresholds;
    std::vector<SelectOption> fontFamilies;
    std::string shellAvatarPath;
    std::vector<std::string> keyboardLayoutNames;
    // The idle rules as they read without the Settings changes; none while Settings changed none.
    std::optional<std::vector<IdleBehavior>> idleBaseline;
    std::string wallpaperAccent;// "#rrggbb" picked from the wallpaper; empty before the pick
    std::string themeAccent;     // "#rrggbb" of the desktop theme in the shown scheme; empty when unknown
    std::string customAccent;    // "#rrggbb" of theme-overrides.toml in the shown scheme; empty when unset
    SystemBus* systemBus = nullptr;
  };

  [[nodiscard]] const BarConfig* findBar(const Config& cfg, std::string_view name);
  [[nodiscard]] const BarMonitorOverride* findMonitorOverride(const BarConfig& bar, std::string_view match);
  [[nodiscard]] const DockMonitorOverride*
  findDockMonitorOverride(const DockSettings& dock, std::string_view tableName);
  [[nodiscard]] std::vector<std::string> barNames(const Config& cfg);
  [[nodiscard]] std::vector<SettingEntry> buildSettingsRegistry(
      const Config& cfg, const BarConfig* selectedBar, const BarMonitorOverride* selectedMonitorOverride = nullptr,
      const RegistryEnvironment& env = {}
  );
  [[nodiscard]] std::string normalizedSettingQuery(std::string_view query);
  [[nodiscard]] bool matchesNormalizedSettingQuery(const SettingEntry& entry, std::string_view normalizedQuery);
  [[nodiscard]] bool matchesSettingQuery(const SettingEntry& entry, std::string_view query);
  [[nodiscard]] bool isBarMonitorOverrideSettingPath(const std::vector<std::string>& path);
  [[nodiscard]] bool isDockMonitorOverrideSettingPath(const std::vector<std::string>& path);
  [[nodiscard]] bool settingEntryMatchesBarNavigation(
      const SettingEntry& entry, std::string_view selectedBarName, std::string_view selectedMonitorOverride
  );
  [[nodiscard]] bool
  settingEntryMatchesDockNavigation(const SettingEntry& entry, std::string_view selectedMonitorOverride);
  [[nodiscard]] std::string barSettingContentSectionKey(const SettingEntry& entry);
  [[nodiscard]] std::span<const SettingsSectionDescriptor> settingsSectionDescriptors();
  [[nodiscard]] std::string_view settingsSectionId(SettingsSection section);
  [[nodiscard]] std::string settingsSectionLabelKey(SettingsSection section);
  [[nodiscard]] std::string_view sectionGlyph(SettingsSection section);
  [[nodiscard]] std::optional<SettingsSection> settingsSectionFromId(std::string_view id);
  // Entries for compositor settings carry {"andromeda", <config key parts>...}; they commit through the compositor's
  // settings manager instead of overrides.toml. Returns the dotted compositor key, or nothing for a shell path.
  [[nodiscard]] std::optional<std::string> compositorSettingKey(const std::vector<std::string>& path);
  // The entry path of a dotted compositor key: {"andromeda", <key parts>...}.
  [[nodiscard]] std::vector<std::string> compositorSettingPath(std::string_view key);
  // A shell override value as the compositor settings manager takes it.
  [[nodiscard]] std::string compositorSettingText(const ConfigOverrideValue& value);
  // Maps ids of merged sections (templates, osd, andromeda) to the page that now holds them.
  [[nodiscard]] std::string canonicalSettingsSectionId(std::string_view id);
  [[nodiscard]] SettingsCategory settingsSectionCategory(SettingsSection section);
  [[nodiscard]] std::string_view settingsCategoryId(SettingsCategory category);
  [[nodiscard]] std::string_view settingsCategoryGlyph(SettingsCategory category);

  // Returns a permutation of [0, count) that coalesces items sharing a group key so a group renders
  // exactly once, regardless of the order items were declared in. The first-appearance order of group
  // keys and the original order of items within a group are preserved. `keyFn(i)` yields item i's key.
  //
  // Both settings render passes emit a group header whenever an item's group differs from the previous
  // item's, so a stranded same-group item would otherwise produce a duplicate header. Route iteration
  // through this permutation to make group placement independent of declaration order.
  template <typename KeyFn>
  [[nodiscard]] std::vector<std::size_t> coalesceByGroupKey(std::size_t count, KeyFn&& keyFn) {
    std::unordered_map<std::string, std::size_t> rankByKey;
    std::vector<std::size_t> rankOf(count);
    std::size_t nextRank = 0;
    for (std::size_t i = 0; i < count; ++i) {
      auto [it, inserted] = rankByKey.try_emplace(keyFn(i), nextRank);
      if (inserted) {
        ++nextRank;
      }
      rankOf[i] = it->second;
    }
    std::vector<std::size_t> order(count);
    std::ranges::iota(order, std::size_t{0});
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return rankOf[a] < rankOf[b]; });
    return order;
  }

} // namespace settings
