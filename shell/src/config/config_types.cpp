#include "config/config_types.h"

#include "config/schema/ranges.h"
#include "core/input/key_modifiers.h"
#include "render/core/color.h"
#include "util/string_utils.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <initializer_list>
#include <stdexcept>
#include <utility>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {
  IdleActionRequest commandIdleAction(std::string command) {
    if (command.empty()) {
      return {};
    }
    return IdleActionRequest{.kind = IdleActionKind::Command, .command = std::move(command)};
  }

  IdleActionRequest idleAction(IdleActionKind kind) { return IdleActionRequest{.kind = kind, .command = {}}; }

  std::string colorSpecError(const std::string& raw, std::string_view context) {
    std::string message;
    if (!context.empty()) {
      message += context;
      message += ": ";
    }
    message += "invalid color value \"";
    message += raw;
    message += "\" (expected a color role token or hex color)";
    return message;
  }

  ColorSpec parseColorSpecString(const std::string& raw, std::string_view context) {
    const std::string trimmed = StringUtils::trim(raw);
    Color fixed;
    if (tryParseHexColor(trimmed, fixed)) {
      return fixedColorSpec(fixed);
    }
    if (auto role = colorRoleFromToken(trimmed)) {
      return colorSpecFromRole(*role);
    }
    throw std::runtime_error(colorSpecError(raw, context));
  }

} // namespace

std::vector<PluginSourceConfig> defaultPluginSources() { return {}; }

bool isDefaultPluginSourceName(std::string_view name) {
  const auto sources = defaultPluginSources();
  return std::ranges::contains(sources, name, &PluginSourceConfig::name);
}

bool sourceInAutoUpdateScope(const PluginSourceConfig& source, PluginAutoUpdateMode mode) {
  if (mode == PluginAutoUpdateMode::None || source.kind != PluginSourceKind::Git || !source.enabled) {
    return false;
  }
  if (mode == PluginAutoUpdateMode::All) {
    return true;
  }
  return std::ranges::any_of(defaultPluginSources(), [&source](const PluginSourceConfig& shipped) {
    return shipped.name == "official" && source.name == shipped.name && source.location == shipped.location;
  });
}

bool isValidPluginSourceName(std::string_view name) {
  if (name.empty()) {
    return false;
  }
  const auto first = static_cast<unsigned char>(name.front());
  if (std::isalnum(first) == 0) {
    return false;
  }
  for (const char ch : name) {
    const auto c = static_cast<unsigned char>(ch);
    if (std::isalnum(c) != 0 || ch == '_' || ch == '-' || ch == '.') {
      continue;
    }
    return false;
  }
  return name != "." && name != "..";
}

std::vector<SessionPanelActionConfig> defaultSessionPanelActions() {
  return {
      SessionPanelActionConfig{
          .action = "lock",
          .shortcut = KeyChord{.sym = XKB_KEY_1},
      },
      SessionPanelActionConfig{
          .action = "logout",
          .shortcut = KeyChord{.sym = XKB_KEY_2},
      },
      SessionPanelActionConfig{
          .action = "lock_and_suspend",
          .shortcut = KeyChord{.sym = XKB_KEY_3},
      },
      SessionPanelActionConfig{
          .action = "reboot",
          .shortcut = KeyChord{.sym = XKB_KEY_4},
      },
      SessionPanelActionConfig{
          .action = "shutdown",
          .variant = SessionActionButtonVariant::Destructive,
          .shortcut = KeyChord{.sym = XKB_KEY_5},
      },
  };
}

std::vector<IdleBehaviorConfig> defaultIdleBehaviors() {
  // docs/qos.md §7: on battery the screen dims at 2 min, goes off at 3 min and the machine suspends at 15 min; on AC
  // the screen goes off at 10 min and the machine stays awake. On a locked session nobody reads the screen: it goes off
  // after 30 s on both.
  constexpr double kLockedScreenOffSeconds = 30;
  return {
      IdleBehaviorConfig{
          .name = "lock",
          .enabled = false,
          .timeoutSeconds = 600,
          .action = "lock",
          .command = "",
          .resumeCommand = "",
      },
      IdleBehaviorConfig{
          .name = "dim",
          .enabled = true,
          .timeoutSeconds = 120,
          .action = "dim",
          .command = "",
          .resumeCommand = "",
          .power = "battery",
      },
      IdleBehaviorConfig{
          .name = "screen-off",
          .enabled = true,
          .timeoutSeconds = 180,
          .action = "screen_off",
          .command = "",
          .resumeCommand = "",
          .lockedTimeoutSeconds = kLockedScreenOffSeconds,
          .power = "battery",
      },
      IdleBehaviorConfig{
          .name = "screen-off-ac",
          .enabled = true,
          .timeoutSeconds = 600,
          .action = "screen_off",
          .command = "",
          .resumeCommand = "",
          .lockedTimeoutSeconds = kLockedScreenOffSeconds,
          .power = "ac",
      },
      IdleBehaviorConfig{
          .name = "lock-and-suspend",
          .enabled = true,
          .timeoutSeconds = 900,
          .action = "lock_and_suspend",
          .command = "",
          .resumeCommand = "",
          .power = "battery",
      },
  };
}

OverrideRows overrideRows(const std::vector<SessionPanelActionConfig>& actions) {
  OverrideRows out;
  for (const auto& item : actions) {
    if (item.action.empty()) {
      continue;
    }
    OverrideRow row{.name = {}, .values = {{"action", item.action}, {"enabled", item.enabled}}};
    if (item.command.has_value() && !item.command->empty()) {
      row.values.emplace_back("command", *item.command);
    }
    if (item.label.has_value() && !item.label->empty()) {
      row.values.emplace_back("label", *item.label);
    }
    if (item.glyph.has_value() && !item.glyph->empty()) {
      row.values.emplace_back("glyph", *item.glyph);
    }
    row.values.emplace_back("variant", std::string(enumToKey(kSessionActionButtonVariants, item.variant)));
    if (item.shortcut.has_value()) {
      row.values.emplace_back("shortcut", keyChordToString(*item.shortcut));
    }
    if (item.lockscreenShortcut.has_value()) {
      row.values.emplace_back("lockscreen_shortcut", keyChordToString(*item.lockscreenShortcut));
    }
    out.rows.push_back(std::move(row));
  }
  return out;
}

OverrideRows overrideRows(const std::vector<IdleBehaviorConfig>& behaviors) {
  // The list order is kept beside the tables: their own order does not survive a round trip.
  OverrideRows out{.rows = {}, .orderKey = "behavior_order"};
  for (const auto& item : behaviors) {
    if (item.name.empty()) {
      continue;
    }
    OverrideRow row{.name = item.name, .values = {{"enabled", item.enabled}, {"timeout", item.timeoutSeconds}}};
    if (item.lockedTimeoutSeconds > 0.0) {
      row.values.emplace_back("locked_timeout", item.lockedTimeoutSeconds);
    }
    if (item.power != "any") {
      row.values.emplace_back("power", item.power);
    }
    if (!item.action.empty()) {
      row.values.emplace_back("action", item.action);
    }
    if (!item.command.empty()) {
      row.values.emplace_back("command", item.command);
    }
    if (!item.resumeCommand.empty()) {
      row.values.emplace_back("resume_command", item.resumeCommand);
    }
    if (item.action == "suspend" && !item.lockBeforeSuspend) {
      row.values.emplace_back("lock_before_suspend", false);
    }
    out.rows.push_back(std::move(row));
  }
  return out;
}

OverrideRows overrideRows(const std::vector<NotificationFilterConfig>& filters) {
  OverrideRows out{.rows = {}, .orderKey = "filter_order"};
  for (const auto& item : filters) {
    if (item.name.empty()) {
      continue;
    }
    OverrideRow row{.name = item.name, .values = {{"enabled", item.enabled}}};
    if (!item.match.empty()) {
      row.values.emplace_back("match", item.match);
    }
    if (!item.matchContent.empty()) {
      row.values.emplace_back("match_content", item.matchContent);
    }
    row.values.emplace_back("show_toast", item.showToast);
    row.values.emplace_back("save_history", item.saveHistory);
    row.values.emplace_back("play_sound", item.playSound);
    row.values.emplace_back("bypass_dnd", item.bypassDnd);
    row.values.emplace_back("allow_permanent", item.allowPermanent);
    if (item.overrideDuration.has_value()) {
      row.values.emplace_back("override_duration", static_cast<std::int64_t>(*item.overrideDuration));
    }
    if (!item.allowedUrgencies.empty()) {
      row.values.emplace_back("allowed_urgencies", item.allowedUrgencies);
    }
    out.rows.push_back(std::move(row));
  }
  return out;
}

OverrideRows overrideRows(const std::vector<BarCapsuleGroupStyle>& groups) {
  OverrideRows out;
  for (const auto& item : groups) {
    if (item.id.empty()) {
      continue;
    }
    OverrideRow row{
        .name = {},
        .values = {
            {"id", item.id},
            {"enabled", item.enabled},
            {"members", item.members},
            {"fill", colorSpecToConfigString(item.fill)}
        },
    };
    if (item.borderSpecified) {
      row.values.emplace_back("border", item.border ? colorSpecToConfigString(*item.border) : std::string{});
    }
    row.values.emplace_back("border_width", static_cast<double>(item.borderWidth));
    if (item.foreground.has_value()) {
      row.values.emplace_back("foreground", colorSpecToConfigString(*item.foreground));
    }
    row.values.emplace_back("padding", static_cast<double>(item.padding));
    if (item.radius.has_value()) {
      row.values.emplace_back("radius", static_cast<double>(*item.radius));
    }
    row.values.emplace_back("opacity", static_cast<double>(item.opacity));
    row.values.emplace_back("accordion", item.accordion);
    row.values.emplace_back(
        "accordion_direction", std::string(enumToKey(kBarAccordionDirections, item.accordionDirection))
    );
    if (item.accordionDelayMs.has_value()) {
      row.values.emplace_back("accordion_delay_ms", static_cast<std::int64_t>(*item.accordionDelayMs));
    }
    if (item.widgetSpacing.has_value()) {
      row.values.emplace_back("widget_spacing", static_cast<std::int64_t>(*item.widgetSpacing));
    }
    out.rows.push_back(std::move(row));
  }
  return out;
}

std::vector<KeyChord> defaultKeybindSet(KeybindAction action) {
  switch (action) {
  case KeybindAction::Validate:
    return {
        {.sym = XKB_KEY_Return, .modifiers = 0},
        {.sym = XKB_KEY_KP_Enter, .modifiers = 0},
        {.sym = XKB_KEY_space, .modifiers = 0},
    };
  case KeybindAction::Cancel:
    return {{.sym = XKB_KEY_Escape, .modifiers = 0}};
  case KeybindAction::Left:
    return {{.sym = XKB_KEY_Left, .modifiers = 0}};
  case KeybindAction::Right:
    return {{.sym = XKB_KEY_Right, .modifiers = 0}};
  case KeybindAction::Up:
    return {{.sym = XKB_KEY_Up, .modifiers = 0}};
  case KeybindAction::Down:
    return {{.sym = XKB_KEY_Down, .modifiers = 0}};
  case KeybindAction::TabNext:
    return {{.sym = XKB_KEY_Tab, .modifiers = 0}};
  case KeybindAction::TabPrevious:
    return {{.sym = XKB_KEY_ISO_Left_Tab, .modifiers = KeyMod::Shift}};
  case KeybindAction::Delete:
    return {{.sym = XKB_KEY_Delete, .modifiers = 0}};
  case KeybindAction::Copy:
    return {{.sym = XKB_KEY_c, .modifiers = KeyMod::Ctrl}};
  case KeybindAction::Save:
    return {{.sym = XKB_KEY_s, .modifiers = KeyMod::Ctrl}};
  case KeybindAction::SelectAll:
    return {{.sym = XKB_KEY_a, .modifiers = KeyMod::Ctrl}};
  case KeybindAction::CategoryNext:
    return {{.sym = XKB_KEY_Tab, .modifiers = KeyMod::Ctrl}};
  case KeybindAction::CategoryPrevious:
    return {{.sym = XKB_KEY_ISO_Left_Tab, .modifiers = KeyMod::Ctrl | KeyMod::Shift}};
  }
  return {};
}

void normalizeIdleBehaviorAction(IdleBehaviorConfig& behavior) {
  if (behavior.action == "suspend" && behavior.lockBeforeSuspend) {
    behavior.action = "lock_and_suspend";
  }
}

ResolvedIdleBehavior resolveIdleBehaviorActions(const IdleBehaviorConfig& behavior) {
  IdleBehaviorConfig tmp = behavior;
  normalizeIdleBehaviorAction(tmp);
  const std::string& act = tmp.action;

  if (act == "lock") {
    return {
        .idleAction = idleAction(IdleActionKind::Lock),
        .resumeAction = {},
        .resumeCommand = tmp.resumeCommand,
    };
  }
  if (act == "dim") {
    return {
        .idleAction = idleAction(IdleActionKind::Dim),
        .resumeAction = idleAction(IdleActionKind::Undim),
        .resumeCommand = tmp.resumeCommand,
    };
  }
  if (act == "screen_off") {
    return {
        .idleAction = idleAction(IdleActionKind::ScreenOff),
        .resumeAction = idleAction(IdleActionKind::ScreenOn),
        .resumeCommand = tmp.resumeCommand,
    };
  }
  if (act == "suspend") {
    return {
        .idleAction = idleAction(IdleActionKind::Suspend),
        .resumeAction = {},
        .resumeCommand = tmp.resumeCommand,
    };
  }
  if (act == "hibernate") {
    return {
        .idleAction = idleAction(IdleActionKind::Hibernate),
        .resumeAction = {},
        .resumeCommand = tmp.resumeCommand,
    };
  }
  if (act == "lock_and_suspend") {
    return {
        .idleAction = idleAction(IdleActionKind::LockAndSuspend),
        .resumeAction = {},
        .resumeCommand = tmp.resumeCommand,
    };
  }
  return {
      .idleAction = commandIdleAction(behavior.command),
      .resumeAction = {},
      .resumeCommand = behavior.resumeCommand,
  };
}

const WidgetSettingValue* WidgetConfig::findSetting(const std::string& key) const {
  const auto it = settings.find(key);
  return it != settings.end() ? &it->second : nullptr;
}

std::string WidgetConfig::getString(const std::string& key, const std::string& fallback) const {
  const auto* value = findSetting(key);
  const auto decoded = value != nullptr ? andromeda::config::widgetSettingValueAs<std::string>(*value) : std::nullopt;
  return decoded.value_or(fallback);
}

std::vector<std::string>
WidgetConfig::getStringList(const std::string& key, const std::vector<std::string>& fallback) const {
  const auto* value = findSetting(key);
  const auto decoded =
      value != nullptr ? andromeda::config::widgetSettingValueAs<std::vector<std::string>>(*value) : std::nullopt;
  return decoded.value_or(fallback);
}

std::int64_t WidgetConfig::getInt(const std::string& key, std::int64_t fallback) const {
  const auto* value = findSetting(key);
  const auto decoded = value != nullptr ? andromeda::config::widgetSettingValueAs<std::int64_t>(*value) : std::nullopt;
  return decoded.value_or(fallback);
}

double WidgetConfig::getDouble(const std::string& key, double fallback) const {
  const auto* value = findSetting(key);
  const auto decoded = value != nullptr ? andromeda::config::widgetSettingValueAs<double>(*value) : std::nullopt;
  return decoded.value_or(fallback);
}

bool WidgetConfig::getBool(const std::string& key, bool fallback) const {
  const auto* value = findSetting(key);
  const auto decoded = value != nullptr ? andromeda::config::widgetSettingValueAs<bool>(*value) : std::nullopt;
  return decoded.value_or(fallback);
}

ColorSpec
WidgetConfig::getColorSpec(const std::string& key, const ColorSpec& fallback, std::string_view context) const {
  const auto* value = findSetting(key);
  const auto decoded = value != nullptr
      ? andromeda::config::widgetSettingValueAs<ColorSpec>(*value, context.empty() ? std::string_view(key) : context)
      : std::nullopt;
  return decoded.value_or(fallback);
}

std::optional<ColorSpec> WidgetConfig::getOptionalColorSpec(const std::string& key, std::string_view context) const {
  const auto* value = findSetting(key);
  if (value == nullptr) {
    return std::nullopt;
  }
  if (const auto* v = std::get_if<std::string>(value)) {
    if (StringUtils::trim(*v).empty()) {
      return std::nullopt;
    }
  }
  return andromeda::config::widgetSettingValueAs<ColorSpec>(*value, context.empty() ? std::string_view(key) : context);
}

std::unordered_map<std::string, std::string>
WidgetConfig::getStringMap(const std::string& key, const std::unordered_map<std::string, std::string>& fallback) const {
  const auto it = tables.find(key);
  if (it == tables.end()) {
    return fallback;
  }
  return it->second;
}

bool WidgetConfig::hasSetting(const std::string& key) const { return findSetting(key) != nullptr; }

WidgetBarCapsuleSpec resolveWidgetBarCapsuleSpec(const BarConfig& bar, const WidgetConfig* widget) {
  WidgetBarCapsuleSpec spec{};
  const bool widgetHasCapsuleKey = widget != nullptr && widget->hasSetting("capsule");
  const bool widgetHasFillKey = widget != nullptr && widget->hasSetting("capsule_fill");

  spec.enabled = widgetHasCapsuleKey ? widget->getBool("capsule", false) : false;

  if (bar.widgetCapsuleRadius.has_value()) {
    spec.radius = std::clamp(static_cast<float>(*bar.widgetCapsuleRadius), 0.0F, 80.0F);
  }
  if (widget != nullptr && widgetTypeReadsCapsuleRadius(widget->type)) {
    const auto radius = widget->settings.find("capsule_radius");
    if (radius != widget->settings.end()
        && (std::holds_alternative<double>(radius->second) || std::holds_alternative<std::int64_t>(radius->second))) {
      spec.radius = std::clamp(
          static_cast<float>(widget->getDouble("capsule_radius", static_cast<double>(spec.radius.value_or(0.0F)))),
          0.0F, 80.0F
      );
    }
  }

  // On a full-width bar a button whose own cell is as tall as the bar's cells is the whole cell.
  const float barCell = std::round(static_cast<float>(bar.thickness) * bar.capsuleThickness);
  if (!bar.islands && widget != nullptr && widget->getDouble("cell_size", 0.0) >= static_cast<double>(barCell)) {
    spec.padding = 0.0F;
  }

  if (!spec.enabled) {
    return spec;
  }

  const ColorSpec defaultFill = colorSpecFromRole(ColorRole::Fill2);
  spec.fill = widgetHasFillKey ? widget->getColorSpec("capsule_fill", defaultFill, "widget.capsule_fill") : defaultFill;
  return spec;
}

bool widgetTypeReadsCapsuleRadius(std::string_view type) { return type == "taskbar" || type == "workspaces"; }

const BarCapsuleGroupStyle* findBarCapsuleGroupStyle(const BarConfig& bar, const std::string& id) {
  if (id.empty()) {
    return nullptr;
  }
  for (const auto& group : bar.widgetCapsuleGroups) {
    if (group.id == id) {
      return &group;
    }
  }
  return nullptr;
}

namespace {
  void collectCapsuleGroupRefs(const std::vector<std::string>& lane, std::set<std::string>& out) {
    for (const auto& entry : lane) {
      if (isCapsuleGroupToken(entry)) {
        out.insert(capsuleGroupTokenId(entry));
      }
    }
  }

  const std::vector<std::string>&
  effectiveLane(const std::optional<std::vector<std::string>>& monitorLane, const std::vector<std::string>& barLane) {
    return monitorLane.has_value() ? *monitorLane : barLane;
  }
} // namespace

std::set<std::string> capsuleGroupRefsForBarScope(const BarConfig& bar) {
  std::set<std::string> refs;
  collectCapsuleGroupRefs(bar.startWidgets, refs);
  collectCapsuleGroupRefs(bar.centerWidgets, refs);
  collectCapsuleGroupRefs(bar.endWidgets, refs);
  for (const auto& ovr : bar.monitorOverrides) {
    if (ovr.widgetCapsuleGroups.has_value()) {
      continue;
    }
    collectCapsuleGroupRefs(effectiveLane(ovr.startWidgets, bar.startWidgets), refs);
    collectCapsuleGroupRefs(effectiveLane(ovr.centerWidgets, bar.centerWidgets), refs);
    collectCapsuleGroupRefs(effectiveLane(ovr.endWidgets, bar.endWidgets), refs);
  }
  return refs;
}

std::set<std::string> capsuleGroupRefsForMonitorScope(const BarConfig& bar, const BarMonitorOverride& monitorOverride) {
  std::set<std::string> refs;
  collectCapsuleGroupRefs(effectiveLane(monitorOverride.startWidgets, bar.startWidgets), refs);
  collectCapsuleGroupRefs(effectiveLane(monitorOverride.centerWidgets, bar.centerWidgets), refs);
  collectCapsuleGroupRefs(effectiveLane(monitorOverride.endWidgets, bar.endWidgets), refs);
  return refs;
}

std::vector<BarCapsuleGroupStyle> reconcileCapsuleGroups(
    const std::vector<BarCapsuleGroupStyle>& current, const std::vector<BarCapsuleGroupStyle>& base,
    const std::set<std::string>& referenced
) {
  std::vector<BarCapsuleGroupStyle> out;
  out.reserve(current.size() + base.size());
  std::vector<bool> consumed(current.size(), false);
  for (const auto& baseGroup : base) {
    bool matched = false;
    for (std::size_t i = 0; i < current.size(); ++i) {
      if (!consumed[i] && current[i].id == baseGroup.id) {
        out.push_back(current[i]);
        consumed[i] = true;
        matched = true;
        break;
      }
    }
    if (!matched && referenced.contains(baseGroup.id)) {
      out.push_back(baseGroup);
    }
  }
  for (std::size_t i = 0; i < current.size(); ++i) {
    if (!consumed[i] && referenced.contains(current[i].id)) {
      out.push_back(current[i]);
    }
  }
  return out;
}

WidgetBarCapsuleSpec capsuleSpecFromGroup(const BarConfig& bar, const BarCapsuleGroupStyle& group) {
  WidgetBarCapsuleSpec spec;
  spec.enabled = true;
  spec.group = group.id;
  spec.fill = group.fill;
  spec.border = group.borderSpecified ? group.border : std::nullopt;
  spec.borderWidth = group.borderWidth;
  spec.foreground = group.foreground;
  spec.padding = group.padding;
  // "Auto" radius (no explicit group radius) inherits the bar's capsule radius; unset at both levels = pill.
  if (group.radius.has_value()) {
    spec.radius = group.radius;
  } else if (bar.widgetCapsuleRadius.has_value()) {
    spec.radius = std::clamp(static_cast<float>(*bar.widgetCapsuleRadius), 0.0F, 80.0F);
  } else {
    spec.radius = std::nullopt;
  }
  spec.opacity = group.opacity;
  spec.accordion = group.accordion;
  spec.hoverAsOne = group.hoverAsOne;
  spec.accordionDirection = group.accordionDirection;
  spec.accordionDelayMs = group.accordionDelayMs.has_value()
      ? std::optional<float>{static_cast<float>(*group.accordionDelayMs)}
      : std::nullopt;
  spec.widgetSpacing =
      group.widgetSpacing.has_value() ? std::optional<float>{static_cast<float>(*group.widgetSpacing)} : std::nullopt;
  spec.hoverHighlight = true;
  return spec;
}

bool isCapsuleGroupToken(std::string_view laneEntry) { return laneEntry.starts_with(kCapsuleGroupTokenPrefix); }

std::string capsuleGroupTokenId(std::string_view laneEntry) {
  if (!isCapsuleGroupToken(laneEntry)) {
    return {};
  }
  return std::string(laneEntry.substr(kCapsuleGroupTokenPrefix.size()));
}

std::string makeCapsuleGroupToken(std::string_view groupId) {
  return std::string(kCapsuleGroupTokenPrefix) + std::string(groupId);
}

float resolveWidgetContentScale(float barScale, const WidgetConfig* widget, std::string_view context) {
  if (widget == nullptr) {
    return barScale;
  }

  const auto it = widget->settings.find("scale");
  if (it == widget->settings.end()) {
    return barScale;
  }

  double widgetScale = 1.0;
  if (const auto* rawDouble = std::get_if<double>(&it->second)) {
    if (!std::isfinite(*rawDouble)) {
      throw std::runtime_error(std::string(context) + ": expected finite number");
    }
    widgetScale = *rawDouble;
  } else if (const auto* rawInt = std::get_if<std::int64_t>(&it->second)) {
    widgetScale = static_cast<double>(*rawInt);
  } else {
    throw std::runtime_error(std::string(context) + ": expected finite number");
  }

  return barScale * std::clamp(static_cast<float>(widgetScale), 0.2F, 2.5F);
}

CommonWidgetOptions resolveCommonWidgetOptions(
    const BarConfig& bar, const WidgetConfig* widget, std::string_view widgetType, float barScale
) {
  CommonWidgetOptions options;
  options.interactive = widgetType != "spacer";
  options.showTooltip = bar.showTooltip;
  options.contentScale = resolveWidgetContentScale(barScale, widget);
  options.capsule = resolveWidgetBarCapsuleSpec(bar, widget);
  if (widget == nullptr) {
    return options;
  }

  options.enabled = widget->getBool("enabled", true);
  options.interactive = widget->getBool("interactive", options.interactive);
  options.showTooltip = widget->getBool("show_tooltip", options.showTooltip);
  options.color = widget->getOptionalColorSpec("color", "widget.color");
  options.enableScroll = widget->getBool("enable_scroll", true);
  return options;
}

ColorSpec colorSpecFromConfigString(const std::string& raw, std::string_view context) {
  return parseColorSpecString(raw, context);
}

namespace {
  int colorByteForExport(float value) { return static_cast<int>(std::lround(std::clamp(value, 0.0F, 1.0F) * 255.0F)); }

  std::string colorToConfigString(const Color& color) {
    if (color.a >= 0.999F) {
      return formatRgbHex(color);
    }
    char buffer[16];
    std::snprintf(
        buffer, sizeof(buffer), "#%02X%02X%02X%02X", colorByteForExport(color.r), colorByteForExport(color.g),
        colorByteForExport(color.b), colorByteForExport(color.a)
    );
    return std::string(buffer);
  }
} // namespace

std::string colorSpecToConfigString(const ColorSpec& spec) {
  if (spec.role.has_value()) {
    return std::string(colorRoleToken(*spec.role));
  }
  Color color = spec.fixed;
  color.a *= spec.alpha;
  return colorToConfigString(color);
}

std::optional<HookKind> hookKindFromKey(std::string_view key) { return enumFromKey(kHookKinds, key); }

std::string_view hookKindKey(HookKind kind) {
  const std::string_view key = enumToKey(kHookKinds, kind);
  return key.empty() ? "unknown" : key;
}

bool outputMatchesSelector(const std::string& match, const WaylandOutput& output) {
  // Exact connector name match.
  if (!output.connectorName.empty() && match == output.connectorName) {
    return true;
  }

  // Each identity field is searched independently so selector semantics don't depend on
  // whether the compositor advertised output management, nor on any join order.
  return std::ranges::any_of(
      std::initializer_list{&output.description, &output.make, &output.model, &output.serialNumber},
      [&](const std::string* field) { return StringUtils::containsWholeToken(*field, match); }
  );
}

DockConfig resolveDockMonitorOverride(const DockConfig& base, const DockMonitorOverride& override) {
  DockConfig resolved = base;
  resolved.monitorOverrides.clear();

  if (override.enabled)
    resolved.enabled = *override.enabled;
  if (override.place)
    resolved.place = *override.place;
  if (override.position)
    resolved.position = *override.position;
  if (override.activeMonitorOnly)
    resolved.activeMonitorOnly = *override.activeMonitorOnly;
  if (override.iconSize)
    resolved.iconSize = *override.iconSize;
  if (override.compositorBlur)
    resolved.compositorBlur = *override.compositorBlur;
  if (override.radius)
    resolved.radius = *override.radius;
  if (override.showRunning)
    resolved.showRunning = *override.showRunning;
  if (override.hide)
    resolved.hide = *override.hide;
  if (override.magnification)
    resolved.magnification = *override.magnification;
  if (override.magnificationScale)
    resolved.magnificationScale = *override.magnificationScale;
  if (override.showDots)
    resolved.showDots = *override.showDots;
  if (override.runningBar)
    resolved.runningBar = *override.runningBar;
  if (override.showTrash)
    resolved.showTrash = *override.showTrash;
  if (override.showStacks)
    resolved.showStacks = *override.showStacks;
  if (override.launcherPosition)
    resolved.launcherPosition = *override.launcherPosition;
  if (override.launcherIcon)
    resolved.launcherIcon = *override.launcherIcon;
  if (override.pinned)
    resolved.pinned = *override.pinned;

  return resolved;
}

BarConfig resolveBarMonitorOverride(const BarConfig& base, const BarMonitorOverride& ovr) {
  BarConfig resolved = base;
  resolved.monitorOverrides.clear();
  if (ovr.position) {
    resolved.position = *ovr.position;
  }
  if (ovr.enabled) {
    resolved.enabled = *ovr.enabled;
  }
  if (ovr.hide) {
    resolved.hide = *ovr.hide;
  }
  if (ovr.thickness) {
    resolved.thickness = *ovr.thickness;
  }
  if (ovr.compositorBlur) {
    resolved.compositorBlur = *ovr.compositorBlur;
  }
  if (ovr.borderWidth) {
    resolved.borderWidth = *ovr.borderWidth;
  }
  if (ovr.radiusTopLeft) {
    resolved.radiusTopLeft = *ovr.radiusTopLeft;
  }
  if (ovr.radiusTopRight) {
    resolved.radiusTopRight = *ovr.radiusTopRight;
  }
  if (ovr.radiusBottomLeft) {
    resolved.radiusBottomLeft = *ovr.radiusBottomLeft;
  }
  if (ovr.radiusBottomRight) {
    resolved.radiusBottomRight = *ovr.radiusBottomRight;
  }
  if (ovr.marginEnds) {
    resolved.marginEnds = *ovr.marginEnds;
  }
  if (ovr.marginEdge) {
    resolved.marginEdge = *ovr.marginEdge;
  }
  if (ovr.padding) {
    resolved.padding = *ovr.padding;
  }
  if (ovr.widgetSpacing) {
    resolved.widgetSpacing = *ovr.widgetSpacing;
  }
  if (ovr.shadow) {
    resolved.shadow = *ovr.shadow;
  }
  if (ovr.capsuleThickness) {
    resolved.capsuleThickness = *ovr.capsuleThickness;
  }
  if (ovr.startWidgets) {
    resolved.startWidgets = *ovr.startWidgets;
  }
  if (ovr.centerWidgets) {
    resolved.centerWidgets = *ovr.centerWidgets;
  }
  if (ovr.endWidgets) {
    resolved.endWidgets = *ovr.endWidgets;
  }
  if (ovr.scale) {
    resolved.scale = *ovr.scale;
  }
  if (ovr.widgetCapsuleGroups) {
    resolved.widgetCapsuleGroups = *ovr.widgetCapsuleGroups;
  }
  if (ovr.widgetCapsuleRadius.has_value()) {
    resolved.widgetCapsuleRadius = std::clamp(*ovr.widgetCapsuleRadius, 0.0, 80.0);
  }
  if (ovr.showTooltip) {
    resolved.showTooltip = *ovr.showTooltip;
  }
  return resolved;
}
