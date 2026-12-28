#include "bar/bar_settings_schema.h"

#include "config/chrome_hiding_option.h"
#include "config/schema/engine.h"

#include <stdexcept>
#include <utility>

using namespace andromeda::config::schema;

namespace {
  // Clamp ranges shared by the concrete BarConfig fields and the parallel
  // optional BarMonitorOverride fields, declared once so the two schemas can't
  // drift apart.
  constexpr Range<std::int64_t> kBarThicknessRange{10, 300};
  constexpr Range<std::int64_t> kBarRadiusRange{0, 500};
  constexpr Range<float> kBarCapsuleThicknessRange{0.1F, 1.0F};
  constexpr Range<float> kBarOpacityRange{0.0F, 1.0F};
  constexpr Range<float> kBarBorderWidthRange{0.0F, 20.0F};
  constexpr Range<float> kBarScaleRange{0.5F, 4.0F};
  constexpr Range<float> kBarCapsulePaddingRange{0.0F, 48.0F};
  constexpr Range<float> kBarCapsuleRadiusRangeF{0.0F, 80.0F};
  constexpr Range<double> kBarCapsuleRadiusRangeD{0.0, 80.0};

  // Concrete ColorSpec stored as a config string; always emitted. A present
  // non-string value is a hard error (mirrors colorStringValue).
  template <typename Struct>
  Field<Struct> colorField(ColorSpec Struct::* member, std::string_view key, std::optional<RowSpec> row = std::nullopt) {
    return custom<Struct>(
        key,
        [member, key](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics&) {
          if (!tbl.contains(key)) {
            return;
          }
          auto v = tbl[key].value<std::string>();
          if (!v) {
            throw std::runtime_error(joinPath(parentPath, key) + ": expected string ColorSpec");
          }
          out.*member = colorSpecFromConfigString(*v, joinPath(parentPath, key));
        },
        [member, key](toml::table& tbl, const Struct& in) {
          tbl.insert_or_assign(key, colorSpecToConfigString(in.*member));
        },
        std::move(row)
    );
  }

  // optional<ColorSpec>, emitted only when set, read when present. Unlike
  // colorSpecField it does NOT treat an empty string as nullopt; it matches the
  // legacy bar/capsule_group reads (which parse whatever string is present).
  template <typename Struct>
  Field<Struct> optionalColorField(
      std::optional<ColorSpec> Struct::* member, std::string_view key, std::optional<RowSpec> row = std::nullopt
  ) {
    return custom<Struct>(
        key,
        [member, key](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics&) {
          if (!tbl.contains(key)) {
            return;
          }
          auto v = tbl[key].value<std::string>();
          if (!v) {
            throw std::runtime_error(joinPath(parentPath, key) + ": expected string ColorSpec");
          }
          out.*member = colorSpecFromConfigString(*v, joinPath(parentPath, key));
        },
        [member, key](toml::table& tbl, const Struct& in) {
          if ((in.*member).has_value()) {
            tbl.insert_or_assign(key, colorSpecToConfigString(*(in.*member)));
          }
        },
        std::move(row)
    );
  }

  // The capsule_border pair: a bool "specified" flag plus an optional<ColorSpec>.
  // A present key (even empty) sets specified=true; an empty value means "no
  // outline" (nullopt). Emitted only when specified, as the color or empty string.
  template <typename Struct>
  Field<Struct> capsuleBorderField(
      std::optional<ColorSpec> Struct::* colorMember, bool Struct::* specifiedMember, std::string_view key,
      std::optional<RowSpec> row = std::nullopt
  ) {
    return custom<Struct>(
        key,
        [colorMember, specifiedMember,
         key](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics&) {
          if (!tbl.contains(key)) {
            return;
          }
          auto v = tbl[key].value<std::string>();
          if (!v) {
            throw std::runtime_error(joinPath(parentPath, key) + ": expected string ColorSpec");
          }
          out.*specifiedMember = true;
          if (StringUtils::trim(*v).empty()) {
            out.*colorMember = std::nullopt;
          } else {
            out.*colorMember = colorSpecFromConfigString(*v, joinPath(parentPath, key));
          }
        },
        [colorMember, specifiedMember, key](toml::table& tbl, const Struct& in) {
          if (in.*specifiedMember) {
            tbl.insert_or_assign(
                key, (in.*colorMember).has_value() ? colorSpecToConfigString(*(in.*colorMember)) : std::string{}
            );
          }
        },
        std::move(row)
    );
  }

  template <typename Struct>
  Field<Struct> optionalDoubleField(
      std::optional<double> Struct::* member, std::string_view key, std::optional<Range<double>> range = std::nullopt,
      std::optional<RowSpec> row = std::nullopt
  ) {
    if (row && range && !row->range.min) {
      row->range = *range;
    }
    return custom<Struct>(
        key,
        [member, key, range](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
          if (auto v = finiteDouble(tbl[key])) {
            out.*member = range ? applyRange(*v, *range) : *v;
          } else {
            warnUnusableNumber(tbl, key, parentPath, diag);
          }
        },
        [member, key](toml::table& tbl, const Struct& in) {
          if ((in.*member).has_value()) {
            tbl.insert_or_assign(key, *(in.*member));
          }
        },
        std::move(row)
    );
  }

  const Schema<BarCapsuleGroupStyle>& barCapsuleGroupSchema() {
    static const Schema<BarCapsuleGroupStyle> s = {
        // id is trimmed; empty-id rows are dropped by the consuming keep predicate.
        custom<BarCapsuleGroupStyle>(
            "id",
            [](const toml::table& tbl, BarCapsuleGroupStyle& out, std::string_view parentPath, Diagnostics& diag) {
              if (auto v = tbl["id"].value<std::string>()) {
                out.id = StringUtils::trim(*v);
              } else {
                warnWrongType(tbl, "id", parentPath, diag, "a string");
              }
            },
            [](toml::table& tbl, const BarCapsuleGroupStyle& in) { tbl.insert_or_assign("id", in.id); }
        ),
        field(&BarCapsuleGroupStyle::enabled, "enabled"),
        field(&BarCapsuleGroupStyle::members, "members"),
        colorField(&BarCapsuleGroupStyle::fill, "fill"),
        capsuleBorderField(&BarCapsuleGroupStyle::border, &BarCapsuleGroupStyle::borderSpecified, "border"),
        field(&BarCapsuleGroupStyle::borderWidth, "border_width", kBarCapsuleBorderWidthRange),
        optionalColorField(&BarCapsuleGroupStyle::foreground, "foreground"),
        field(&BarCapsuleGroupStyle::padding, "padding", kBarCapsulePaddingRange),
        optionalFloatField(&BarCapsuleGroupStyle::radius, "radius", kBarCapsuleRadiusRangeF),
        field(&BarCapsuleGroupStyle::opacity, "opacity", kBarOpacityRange),
        field(&BarCapsuleGroupStyle::accordion, "accordion"),
        field(&BarCapsuleGroupStyle::hoverAsOne, "hover_as_one"),
        enumField(&BarCapsuleGroupStyle::accordionDirection, "accordion_direction", kBarAccordionDirections),
        retiredField<BarCapsuleGroupStyle>("accordion_duration"),
        optionalIntField(&BarCapsuleGroupStyle::accordionDelayMs, "accordion_delay_ms", kBarCapsuleAccordionMsRange),
        optionalIntField(&BarCapsuleGroupStyle::widgetSpacing, "widget_spacing"),
    };
    return s;
  }
} // namespace

const andromeda::config::schema::Schema<BarConfig>& barFieldsSchema() {
  static const Schema<BarConfig> s = {
      field(
          &BarConfig::enabled, "enabled",
          RowSpec{.section = "bar", .group = "general", .tags = "visible"}
      ),
      enumField(
          &BarConfig::hide, "hide", kChromeHidings,
          RowSpec{
              .kind = RowSpec::Kind::Select,
              .section = "bar",
              .group = "general",
              .title = "shared.hide",
              .tags = "autohide auto hide covered overlap window",
              .segmented = true,
          }
      ),
      field(
          &BarConfig::thickness, "thickness", kBarThicknessRange,
          RowSpec{
              .kind = RowSpec::Kind::Slider,
              .section = "bar",
              .group = "layout",
              .tags = "height width",
              .range = {10.0F, 120.0F, 1.0F},
          }
      ),
      optionalFloatField(&BarConfig::solidOpacity, "solid_opacity", kUnitRange),
      field(
          &BarConfig::compositorBlur, "compositor_blur",
          RowSpec{.section = "bar", .group = "effects", .tags = "blur frosted background effect wayland"}
      ),
      field(
          &BarConfig::islands, "islands",
          RowSpec{.section = "bar", .group = "effects", .tags = "islands floating pills sections"}
      ),
      field(&BarConfig::borderWidth, "border_width", kBarBorderWidthRange),
      field(&BarConfig::radiusTopLeft, "radius_top_left", kBarRadiusRange),
      field(&BarConfig::radiusTopRight, "radius_top_right", kBarRadiusRange),
      field(&BarConfig::radiusBottomLeft, "radius_bottom_left", kBarRadiusRange),
      field(&BarConfig::radiusBottomRight, "radius_bottom_right", kBarRadiusRange),
      field(&BarConfig::marginEnds, "margin_ends"),
      field(&BarConfig::marginEdge, "margin_edge"),
      field(&BarConfig::paddingEnd, "padding_end"),
      field(&BarConfig::padding, "padding"),
      field(&BarConfig::widgetSpacing, "widget_spacing"),
      field(&BarConfig::shadow, "shadow"),
      field(&BarConfig::capsuleThickness, "capsule_thickness", kBarCapsuleThicknessRange),
      field(
          &BarConfig::scale, "scale", kBarScaleRange,
          RowSpec{
              .kind = RowSpec::Kind::Slider,
              .section = "bar",
              .group = "layout",
              .label = "bar.content-scale",
              .tags = "zoom size",
              .range = {0.5F, 4.0F, 0.05F},
          }
      ),
      field(
          &BarConfig::startWidgets, "start",
          RowSpec{.kind = RowSpec::Kind::List, .section = "bar", .group = "widget-list", .label = "bar.start-widgets", .tags = "left"}
      ),
      field(
          &BarConfig::centerWidgets, "center",
          RowSpec{.kind = RowSpec::Kind::List, .section = "bar", .group = "widget-list", .label = "bar.center-widgets", .tags = "middle"}
      ),
      field(
          &BarConfig::endWidgets, "end",
          RowSpec{.kind = RowSpec::Kind::List, .section = "bar", .group = "widget-list", .label = "bar.end-widgets", .tags = "right"}
      ),
      arrayOf<BarConfig, BarCapsuleGroupStyle>(
          &BarConfig::widgetCapsuleGroups, "capsule_group", barCapsuleGroupSchema(),
          [](const BarCapsuleGroupStyle& g) { return !g.id.empty(); }
      ),
      optionalDoubleField(&BarConfig::widgetCapsuleRadius, "capsule_radius", kBarCapsuleRadiusRangeD),
      field(
          &BarConfig::showTooltip, "show_tooltip",
          RowSpec{.section = "bar", .group = "widgets", .tags = "tooltip hover"}
      ),
      field(&BarConfig::actions, "actions"),
  };
  return s;
}

const andromeda::config::schema::Schema<BarMonitorOverride>& barMonitorOverrideSchema() {
  static const Schema<BarMonitorOverride> s = {
      field(&BarMonitorOverride::match, "match"),
      field(&BarMonitorOverride::position, "position"),
      optionalBoolField(&BarMonitorOverride::enabled, "enabled"),
      optionalEnumField(&BarMonitorOverride::hide, "hide", kChromeHidings),
      optionalIntField(&BarMonitorOverride::thickness, "thickness", kBarThicknessRange),
      optionalBoolField(&BarMonitorOverride::compositorBlur, "compositor_blur"),
      optionalFloatField(&BarMonitorOverride::borderWidth, "border_width", kBarBorderWidthRange),
      optionalIntField(&BarMonitorOverride::radiusTopLeft, "radius_top_left", kBarRadiusRange),
      optionalIntField(&BarMonitorOverride::radiusTopRight, "radius_top_right", kBarRadiusRange),
      optionalIntField(&BarMonitorOverride::radiusBottomLeft, "radius_bottom_left", kBarRadiusRange),
      optionalIntField(&BarMonitorOverride::radiusBottomRight, "radius_bottom_right", kBarRadiusRange),
      optionalIntField(&BarMonitorOverride::marginEnds, "margin_ends"),
      optionalIntField(&BarMonitorOverride::marginEdge, "margin_edge"),
      optionalIntField(&BarMonitorOverride::padding, "padding"),
      optionalIntField(&BarMonitorOverride::widgetSpacing, "widget_spacing"),
      optionalFloatField(&BarMonitorOverride::scale, "scale", kBarScaleRange),
      optionalBoolField(&BarMonitorOverride::shadow, "shadow"),
      optionalFloatField(&BarMonitorOverride::capsuleThickness, "capsule_thickness", kBarCapsuleThicknessRange),
      optionalStringVectorField(&BarMonitorOverride::startWidgets, "start"),
      optionalStringVectorField(&BarMonitorOverride::centerWidgets, "center"),
      optionalStringVectorField(&BarMonitorOverride::endWidgets, "end"),
      optionalDoubleField(&BarMonitorOverride::widgetCapsuleRadius, "capsule_radius", kBarCapsuleRadiusRangeD),
      optionalBoolField(&BarMonitorOverride::showTooltip, "show_tooltip"),
      // capsule_group: read-only here (overrides serialize via the resolved bar).
      custom<BarMonitorOverride>(
          "capsule_group",
          [](const toml::table& tbl, BarMonitorOverride& out, std::string_view parentPath, Diagnostics& diag) {
            const auto* arr = tbl["capsule_group"].as_array();
            if (arr == nullptr) {
              warnWrongType(tbl, "capsule_group", parentPath, diag, "an array of tables");
              return;
            }
            std::vector<BarCapsuleGroupStyle> groups;
            for (std::size_t index = 0; index < arr->size(); ++index) {
              const auto& node = (*arr)[index];
              const auto* sub = node.as_table();
              if (sub == nullptr) {
                warnWrongType(
                    diag, joinPath(parentPath, "capsule_group") + '[' + std::to_string(index) + ']', node, "a table"
                );
                continue;
              }
              BarCapsuleGroupStyle g{};
              readInto(*sub, g, barCapsuleGroupSchema(), joinPath(parentPath, "capsule_group"), diag);
              if (!g.id.empty()) {
                groups.push_back(std::move(g));
              }
            }
            out.widgetCapsuleGroups = std::move(groups);
          },
          [](toml::table&, const BarMonitorOverride&) {}
      ),
  };
  return s;
}
