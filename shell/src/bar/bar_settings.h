#pragma once

#include "bar/bar_widget_config.h"
#include "config/color_spec.h"
#include "config/config_types.h"
#include "config/enum_option.h"
#include "config/override_value.h"
#include "config/widget_setting_value.h"
#include "tokens/island.h"
#include "ui/style.h"
#include "util/chrome_hiding.h"

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

struct WaylandOutput;

// Direction hidden accordion members unfold relative to the always-visible first member, along the
// bar lane's main axis.
enum class BarAccordionDirection : std::uint8_t { End = 0, Start = 1 };

constexpr EnumOption<BarAccordionDirection> kBarAccordionDirections[] = {
    {BarAccordionDirection::End, "end", "settings.options.accordion-direction.end"},
    {BarAccordionDirection::Start, "start", "settings.options.accordion-direction.start"},
};

// A capsule group: an ordered set of member widgets sharing one capsule + style. `id` is opaque and
// auto-generated. A group appears in a bar lane as a single token (see makeCapsuleGroupToken); its
// members live inside the group, not loose in the lane.
struct BarCapsuleGroupStyle {
  std::string id;
  std::vector<std::string> members; // ordered member widget references
  bool enabled = true;
  ColorSpec fill = colorSpecFromRole(ColorRole::Fill2);
  // True when `border` is explicitly present (empty value = no outline); mirrors bar/widget border semantics.
  bool borderSpecified = false;
  std::optional<ColorSpec> border;
  // Outline thickness in logical pixels before content-scale; only drawn when `border` is set.
  float borderWidth = Style::borderWidth;
  std::optional<ColorSpec> foreground;
  float padding = Tokens::componentIslandInsetSymbol;
  std::optional<float> radius;
  float opacity = 1.0F;
  // Collapse the group to its first member; hovering the capsule reveals the rest inline.
  bool accordion = false;
  BarAccordionDirection accordionDirection = BarAccordionDirection::End;
  // Hover time in milliseconds before unfolding starts; unset/0 reacts at once.
  std::optional<std::int32_t> accordionDelayMs;
  // Hovering any member lights the whole capsule (Windows 11 quick-settings group), not only that member.
  bool hoverAsOne = false;
  // Gap between members inside the capsule, in logical pixels; unset inherits the bar's widget_spacing.
  std::optional<std::int32_t> widgetSpacing;

  bool operator==(const BarCapsuleGroupStyle&) const = default;
};

[[nodiscard]] OverrideRows overrideRows(const std::vector<BarCapsuleGroupStyle>& groups);

// A lane entry referencing a capsule group is the literal "group:" prefix + the group id. The colon
// cannot appear in a widget instance id, so group tokens never collide with widget references.
inline constexpr std::string_view kCapsuleGroupTokenPrefix = "group:";
[[nodiscard]] bool isCapsuleGroupToken(std::string_view laneEntry);
[[nodiscard]] std::string capsuleGroupTokenId(std::string_view laneEntry);
[[nodiscard]] std::string makeCapsuleGroupToken(std::string_view groupId);

struct BarMonitorOverride {
  std::string match;
  std::optional<std::string> position;
  std::optional<bool> enabled;
  std::optional<shell::ChromeHiding> hide;
  std::optional<std::int32_t> thickness;
  std::optional<bool> compositorBlur;
  std::optional<float> borderWidth;
  std::optional<std::int32_t> radiusTopLeft;
  std::optional<std::int32_t> radiusTopRight;
  std::optional<std::int32_t> radiusBottomLeft;
  std::optional<std::int32_t> radiusBottomRight;
  std::optional<std::int32_t> marginEnds;         // inset from each end of the bar along its main axis
  std::optional<std::int32_t> marginEdge;         // distance from the nearest screen edge (floats the bar when > 0)
  std::optional<std::int32_t> padding;            // main-axis padding from bar edges to start/end sections
  std::optional<std::int32_t> widgetSpacing;      // gap between widgets within a section
  std::optional<bool> shadow;                     // use the global shell shadow on this bar
  std::optional<float> capsuleThickness;          // capsule cross-size as a fraction of bar thickness
  std::optional<float> scale;
  std::optional<std::vector<std::string>> startWidgets;
  std::optional<std::vector<std::string>> centerWidgets;
  std::optional<std::vector<std::string>> endWidgets;
  std::optional<std::vector<BarCapsuleGroupStyle>> widgetCapsuleGroups;
  std::optional<double> widgetCapsuleRadius;
  std::optional<bool> showTooltip;

  bool operator==(const BarMonitorOverride&) const = default;
};

struct BarConfig {
  // Gesture -> action bindings applied to every widget on this bar, overriding widget-type
  // defaults and overridden in turn by `[widget.<name>.actions]`. See widget_action.h.
  std::unordered_map<std::string, std::string> actions;
  std::string name = "default";
  std::string position = "top";
  bool enabled = true;
  shell::ChromeHiding hide = shell::ChromeHiding::Never;
  // Not a config key: `bar-layer-set` (IPC) sets top | overlay | auto (Overlay while an attached panel is open).
  std::string layer = "top";
  std::int32_t thickness = static_cast<std::int32_t>(Tokens::componentIslandHeight);
  // A fixed body alpha that ignores Glass Tint (board desktop-layouts.html section 1: the near-opaque Windows
  // taskbar); 0 on a full bar leaves no surface (the macOS menu bar); unset = glass.
  std::optional<float> solidOpacity;
  bool compositorBlur = true;
  bool islands = true; // one floating pill per section instead of one full-length background
  float borderWidth = 0.0F;
  std::int32_t radiusTopLeft = static_cast<std::int32_t>(Tokens::radiusR20);
  std::int32_t radiusTopRight = static_cast<std::int32_t>(Tokens::radiusR20);
  std::int32_t radiusBottomLeft = static_cast<std::int32_t>(Tokens::radiusR20);
  std::int32_t radiusBottomRight = static_cast<std::int32_t>(Tokens::radiusR20);
  std::int32_t marginEnds = 100;       // inset from each end of the bar along its main axis
  std::int32_t marginEdge = 8;         // distance from the nearest screen edge (floats the bar when > 0)
  std::int32_t padding = 14;           // main-axis padding from bar edges to start/end sections
  std::int32_t paddingEnd = -1;        // padding at the trailing end; -1 uses `padding`
  std::int32_t widgetSpacing = 6;      // gap between widgets within a section
  bool shadow = true;                  // use the global shell shadow
  float capsuleThickness = 0.76F; // capsule cross-size as a fraction of bar thickness
  float scale = 1.0F;             // content scale multiplier for glyphs and text
  // The design reference's islands (docs/design-system.md "Bar islands"); the center is the live activity's place.
  std::vector<std::string> startWidgets = {"active_window", "workspaces"};
  std::vector<std::string> centerWidgets = {};
  std::vector<std::string> endWidgets = {"network", "volume", "battery", "clock"};
  std::vector<BarCapsuleGroupStyle> widgetCapsuleGroups;
  // Capsule corner radius in logical pixels before content-scale; unset means automatic pill radius.
  std::optional<double> widgetCapsuleRadius;
  // Default for the per-widget `show_tooltip`; widgets on this bar show hover tooltips unless overridden.
  bool showTooltip = true;
  std::vector<BarMonitorOverride> monitorOverrides;

  bool operator==(const BarConfig&) const = default;
};

// The value of [bar]: the bars `order` names in that order, then the rest.
struct BarSettings {
  std::vector<BarConfig> bars;
};

// The bars of `config`, at least one after a load. The reference ends at the next reload or write.
[[nodiscard]] const std::vector<BarConfig>& bars(const Config& config);

// `base` with what `ovr` sets laid over it, and no monitor overrides of its own.
[[nodiscard]] BarConfig resolveBarMonitorOverride(const BarConfig& base, const BarMonitorOverride& ovr);
// The bar as `output` draws it. uiScale (accessibility.ui_scale) grows the resolved bar thickness and content scale.
[[nodiscard]] BarConfig barForOutput(const BarConfig& base, const WaylandOutput& output, float uiScale);

// Optional rounded “capsule” behind a bar widget (see `[widget.*] capsule_*` in CONFIG.md).
// Corner shape and edge softness are fixed in the shell code; padding, radius, and border width are configurable.
struct WidgetBarCapsuleSpec {
  bool enabled = false;
  ColorSpec fill = colorSpecFromRole(ColorRole::Fill2);
  // Opaque group ID (auto-generated). Adjacent widgets in the same section with the same non-empty ID share one
  // shell and inherit the group's `BarCapsuleGroupStyle`.
  std::string group;
  // Set only when `capsule_border` is present and non-empty in config; otherwise no outline.
  std::optional<ColorSpec> border;
  // Outline thickness in logical pixels before content-scale (see `capsule_border_width` / bar default).
  float borderWidth = Style::borderWidth;
  // Icon + primary label color when the capsule is visible; unset = widget defaults.
  std::optional<ColorSpec> foreground;
  // Inner padding in logical pixels before content-scale (see `capsule_padding` / bar default).
  float padding = Tokens::componentIslandInsetSymbol;
  // Corner radius in logical pixels before content-scale; unset means automatic pill radius.
  std::optional<float> radius;
  // Capsule background opacity multiplier (0.0–1.0).
  float opacity = 1.0F;
  bool hoverHighlight = true;
  bool hoverAsOne = false;
  // Accordion mode (capsule groups only): collapse to the first member; hover expands.
  bool accordion = false;
  BarAccordionDirection accordionDirection = BarAccordionDirection::End;
  // Accordion hover time in milliseconds before unfolding starts; unset/0 reacts at once.
  std::optional<float> accordionDelayMs;
  // Gap between group members; unset inherits the bar's widget_spacing. Meaningless for single widgets.
  std::optional<float> widgetSpacing;

  bool operator==(const WidgetBarCapsuleSpec&) const = default;
};

struct CommonWidgetOptions {
  bool enabled = true;
  bool interactive = true;
  float contentScale = 1.0F;
  bool showTooltip = true;
  std::optional<ColorSpec> color;
  WidgetBarCapsuleSpec capsule;
  bool enableScroll = true;
};

// Merges `[bar.*]` capsule defaults with `[widget.*]` overrides (see CONFIG.md). Size/style fields such as
// `radius` are populated even when `enabled` is false so widgets can reuse capsule styling internally.
[[nodiscard]] WidgetBarCapsuleSpec resolveWidgetBarCapsuleSpec(const BarConfig& bar, const WidgetConfig* widget);
[[nodiscard]] CommonWidgetOptions resolveCommonWidgetOptions(
    const BarConfig& bar, const WidgetConfig* widget, std::string_view widgetType, float barScale
);

// Returns the group for `id` on this bar, or nullptr if `id` is empty or unregistered.
[[nodiscard]] const BarCapsuleGroupStyle* findBarCapsuleGroupStyle(const BarConfig& bar, const std::string& id);

// Builds the capsule spec a group's member widgets render with (style taken from the group).
[[nodiscard]] WidgetBarCapsuleSpec capsuleSpecFromGroup(const BarConfig& bar, const BarCapsuleGroupStyle& group);

// Group ids the scope's lanes reference. A monitor override with no capsule_group of its own reads
// the bar's array, so its lanes belong to the bar scope's reference set.
[[nodiscard]] std::set<std::string> capsuleGroupRefsForBarScope(const BarConfig& bar);
[[nodiscard]] std::set<std::string>
capsuleGroupRefsForMonitorScope(const BarConfig& bar, const BarMonitorOverride& monitorOverride);

// Rebuilds an overriding capsule_group array against the config-file array, in file order: an
// overridden group keeps its edited style, a file group the lanes reference again comes back, and a
// GUI-created group survives only while a lane still references it (nothing can reach it otherwise).
[[nodiscard]] std::vector<BarCapsuleGroupStyle> reconcileCapsuleGroups(
    const std::vector<BarCapsuleGroupStyle>& current, const std::vector<BarCapsuleGroupStyle>& base,
    const std::set<std::string>& referenced
);
