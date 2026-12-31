#include "bar/bar_settings.h"

#include "bar/island_lanes.h"
#include "config/output_selector.h"
#include "config/widget_config.h"
#include "core/log.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>
#include <variant>

namespace {
  constexpr Logger kLog("config");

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

const std::vector<BarConfig>& bars(const Config& config) { return config.features.get<BarSettings>().bars; }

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

BarConfig barForOutput(const BarConfig& base, const WaylandOutput& output, float uiScale) {
  BarConfig resolved = base;

  // The first match wins.
  const auto ovr = std::ranges::find_if(base.monitorOverrides, [&output](const BarMonitorOverride& candidate) {
    return outputMatchesSelector(candidate.match, output);
  });
  if (ovr != base.monitorOverrides.end()) {
    kLog.debug("monitor override \"{}\" matched output {} ({})", ovr->match, output.connectorName, output.description);
    resolved = resolveBarMonitorOverride(base, *ovr);
    resolved.monitorOverrides = base.monitorOverrides;
  }

  island_lanes::resolve(resolved);
  // ui_scale grows the bar: its thickness and its content scale.
  const float scale = std::max(0.1F, uiScale);
  resolved.thickness = static_cast<std::int32_t>(std::lround(static_cast<float>(resolved.thickness) * scale));
  resolved.scale *= scale;
  return resolved;
}

WidgetBarCapsuleSpec resolveWidgetBarCapsuleSpec(const BarConfig& bar, const WidgetConfig* widget) {
  WidgetBarCapsuleSpec spec{};
  const bool widgetHasCapsuleKey = widget != nullptr && widget->hasSetting("capsule");
  const bool widgetHasFillKey = widget != nullptr && widget->hasSetting("capsule_fill");

  spec.enabled = widgetHasCapsuleKey ? widget->getBool("capsule", false) : false;

  if (bar.widgetCapsuleRadius.has_value()) {
    spec.radius = std::clamp(static_cast<float>(*bar.widgetCapsuleRadius), 0.0F, 80.0F);
  }
  if (widget != nullptr && andromeda::config::widgetTypeReadsCapsuleRadius(widget->type)) {
    const auto radius = widget->settings.find("capsule_radius");
    if (radius != widget->settings.end()
        && (std::holds_alternative<double>(radius->second) || std::holds_alternative<std::int64_t>(radius->second))) {
      spec.radius = std::clamp(
          static_cast<float>(widget->getDouble("capsule_radius", static_cast<double>(spec.radius.value_or(0.0F)))),
          0.0F, 80.0F
      );
    }
  }

  // A button whose own cell is as tall as the bar's cells is the whole cell.
  const float barCell = std::round(static_cast<float>(bar.thickness) * bar.capsuleThickness);
  if (widget != nullptr && widget->getDouble("cell_size", 0.0) >= static_cast<double>(barCell)) {
    spec.padding = 0.0F;
  }

  if (!spec.enabled) {
    return spec;
  }

  const ColorSpec defaultFill = colorSpecFromRole(ColorRole::Fill2);
  spec.fill = widgetHasFillKey ? widget->getColorSpec("capsule_fill", defaultFill, "widget.capsule_fill") : defaultFill;
  return spec;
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
