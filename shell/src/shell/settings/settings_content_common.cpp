#include "shell/settings/settings_content_common.h"

#include "shell/settings/settings_page_rows.h"

#include "config/config_service.h"
#include "config/config_types.h"
#include "config/dock_panel.h"
#include "i18n/i18n.h"
#include "shell/settings/settings_content.h"
#include "shell/settings/settings_selection_style.h"
#include "system/desktop_entry.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/glyph.h"
#include "ui/controls/scroll_view.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/string_utils.h"
#include "compositors/settings_control.h"

#include <algorithm>
#include <array>
#include <vector>
#include <cmath>
#include <cstdint>
#include <format>
#include <utility>

namespace settings {

  bool isMonitorOverrideSettingPath(const std::vector<std::string>& path) {
    return path.size() >= 5 && path[0] == "bar" && path[2] == "monitor";
  }

  bool monitorOverrideHasExplicitValue(const Config& cfg, const std::vector<std::string>& path) {
    if (!isMonitorOverrideSettingPath(path)) {
      return false;
    }

    const auto* bar = findBar(cfg, path[1]);
    if (bar == nullptr) {
      return false;
    }

    const auto* override = findMonitorOverride(*bar, path[3]);
    if (override == nullptr) {
      return false;
    }

    const std::string_view key = path.back();
    if (key == "enabled") {
      return override->enabled.has_value();
    }
    if (key == "hide") {
      return override->hide.has_value();
    }
    if (key == "thickness") {
      return override->thickness.has_value();
    }
    if (key == "scale") {
      return override->scale.has_value();
    }
    if (key == "margin_ends") {
      return override->marginEnds.has_value();
    }
    if (key == "margin_edge") {
      return override->marginEdge.has_value();
    }
    if (key == "padding") {
      return override->padding.has_value();
    }
    if (key == "radius_top_left") {
      return override->radiusTopLeft.has_value();
    }
    if (key == "radius_top_right") {
      return override->radiusTopRight.has_value();
    }
    if (key == "radius_bottom_left") {
      return override->radiusBottomLeft.has_value();
    }
    if (key == "radius_bottom_right") {
      return override->radiusBottomRight.has_value();
    }
    if (key == "compositor_blur") {
      return override->compositorBlur.has_value();
    }
    if (key == "border_width") {
      return override->borderWidth.has_value();
    }
    if (key == "shadow") {
      return override->shadow.has_value();
    }
    if (key == "widget_spacing") {
      return override->widgetSpacing.has_value();
    }
    if (key == "capsule_radius") {
      return override->widgetCapsuleRadius.has_value();
    }
    if (key == "start") {
      return override->startWidgets.has_value();
    }
    if (key == "center") {
      return override->centerWidgets.has_value();
    }
    if (key == "end") {
      return override->endWidgets.has_value();
    }
    return false;
  }

  bool settingEntryHasEffectiveOverride(
      const SettingEntry& entry, const ConfigService& configService, const SettingsControl* compositor
  ) {
    const auto overridden = [&](const std::vector<std::string>& path) {
      if (const auto key = compositorSettingKey(path)) {
        return compositor != nullptr && compositor->customized(*key);
      }
      return configService.hasEffectiveOverride(path);
    };
    return overridden(entry.path) || std::ranges::any_of(entry.linkedPaths, overridden);
  }

  std::unique_ptr<Label>
  makeLabel(std::string_view text, float fontSize, const ColorSpec& color, FontWeight fontWeight) {
    return ui::label({
        .text = std::string(text),
        .fontSize = fontSize,
        .fontWeight = fontWeight,
        .color = color,
    });
  }

  std::unique_ptr<Button> makeChordButton(
      std::string_view shown, bool recording, ColorRole keyRole, float scale, std::function<void()> onClick
  ) {
    const ColorSpec none = clearColorSpec();
    const Button::ButtonStateColors state{
        .bg = none, .border = recording ? colorSpecFromRole(ColorRole::Accent) : none,
        .label = colorSpecFromRole(ColorRole::Label2)
    };
    auto button = ui::button({
        .variant = ButtonVariant::Ghost,
        .customPalette = Button::ButtonPalette{
            .borderWidth = Style::focusRingWidth * scale, .normal = state, .hover = state, .pressed = state,
            .disabled = state
        },
        .minHeight = (metrics::kKeycapHeight + 2.0F * Style::spaceSm) * scale,
        .paddingV = Style::spaceXs * scale,
        .paddingH = Style::spaceSm * scale,
        .gap = Style::spaceXs * scale,
        .radius = Style::spaceSm * scale,
        .onClick = std::move(onClick),
        .configure = [](Button& chord) { chord.setTabStop(false); },
    });
    if (shown.empty()) {
      button->addChild(makeLabel(
          i18n::tr(recording ? "settings.shortcuts.press-keys" : "settings.shortcuts.set-keys"),
          Style::fontSizeCaption * scale, colorSpecFromRole(recording ? ColorRole::AccentText : ColorRole::Label2),
          FontWeight::Medium
      ));
      return button;
    }
    for (std::size_t start = 0; start <= shown.size();) {
      const std::size_t plus = shown.find('+', start);
      const std::string_view part = shown.substr(start, plus == std::string_view::npos ? plus : plus - start);
      if (!part.empty()) {
        button->addChild(ui::row(
            {.align = FlexAlign::Center,
             .justify = FlexJustify::Center,
             .paddingH = Style::spaceXs * scale,
             .radius = Style::spaceXs * scale,
             .border = colorSpecFromRole(keyRole == ColorRole::Label2 ? ColorRole::Separator : keyRole),
             .minWidth = metrics::kKeycapHeight * scale,
             .minHeight = metrics::kKeycapHeight * scale},
            makeLabel(std::string(part), Style::fontSizeCaption * scale, colorSpecFromRole(keyRole), FontWeight::Medium)
        ));
      }
      if (plus == std::string_view::npos) {
        break;
      }
      start = plus + 1;
    }
    return button;
  }

  Flex* addSettingsCard(Flex& parent, std::string_view title, float scale) {
    return addSettingsGroupCard(parent, title, scale);
  }

  Flex* addSettingsGroupCard(Flex& parent, std::string_view caption, float scale) {
    Flex* bodyRaw = nullptr;
    auto group = ui::column({.align = FlexAlign::Stretch, .gap = Style::spaceSm * scale});
    if (!caption.empty()) {
      auto captionRow = ui::column({.align = FlexAlign::Stretch});
      captionRow->setPadding(0.0F, Style::spaceLg * scale);
      captionRow->addChild(
          makeLabel(caption, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::Label2), FontWeight::Bold)
      );
      group->addChild(std::move(captionRow));
    }
    group->addChild(
        ui::column({
            .out = &bodyRaw,
            .align = FlexAlign::Stretch,
            .gap = 0.0F,
            .configure = [scale](Flex& container) {
              container.setFill(frameColors().cardFill);
              container.setBorder(frameColors().cardBorder, metrics::kCardBorderWidth * scale);
              container.setRadius(Style::scaledRadiusLg(scale));
              container.setPadding(Style::spaceXs * scale, Style::spaceLg * scale);
            },
        })
    );
    parent.addChild(std::move(group));
    return bodyRaw;
  }

  std::array<Color, 3> wallpaperIllustrationColors(bool light) {
    return {rgbHex(light ? 0xF6C9A8 : 0x24161C), rgbHex(light ? 0x9FB6FF : 0x121A33),
            rgbHex(light ? 0x8FE6D2 : 0x0C2A28)};
  }

  void applyWallpaperIllustration(Flex& flex) {
    const auto [a, b, c] = wallpaperIllustrationColors(isResolvedLightTheme());
    flex.setFillGradient(
        GradientDirection::Horizontal, {GradientStop{0.0F, a}, GradientStop{0.6F, b}, GradientStop{0.6F, b}, GradientStop{1.0F, c}}
    );
  }

  namespace {
    constexpr float kPreviewHeight = 120.0F;
    constexpr float kPreviewInset = 12.0F;
    struct App {
      std::uint32_t color;
      std::size_t windows;
    };
    constexpr std::array<App, 4> kApps{{{0x3D6CF0, 2}, {0xF0603D, 1}, {0x5147E5, 0}, {0xE8A23C, 1}}};

    // The dock as a pill of the panel: launcher, apps, clock and symbols on one line.
    std::unique_ptr<Flex> makeDockInPanelPreview(const DockConfig& dock, bool atTop, float scale) {
      constexpr float kPill = 24.0F;
      constexpr float kPillIcon = 16.0F;
      constexpr float kPillSymbol = 12.0F;
      const auto pill = [&](float gap) {
        return ui::row({
            .align = FlexAlign::Center,
            .justify = FlexJustify::Center,
            .gap = gap * scale,
            .paddingH = Style::spaceSm * scale,
            .fill = colorSpecFromRole(ColorRole::SolidThin),
            .radius = kPill * 0.5F * scale,
            .height = kPill * scale,
        });
      };
      const auto symbol = [&](Flex& into, std::string_view name) {
        into.addChild(ui::glyph({
            .glyph = std::string(name),
            .glyphSize = kPillSymbol * scale,
            .color = colorSpecFromRole(ColorRole::Label1),
        }));
      };
      auto apps = pill(Style::spaceSm);
      for (const App& app : kApps) {
        apps->addChild(ui::box({
            .fill = fixedColorSpec(rgbHex(app.color)),
            .radius = kPillIcon * 0.24F * scale,
            .width = kPillIcon * scale,
            .height = kPillIcon * scale,
        }));
      }
      auto launcher = pill(0.0F);
      symbol(*launcher, "grain");
      auto clock = pill(0.0F);
      clock->addChild(ui::label({
          .text = "09:41",
          .fontSize = Style::fontSizeCaption * scale,
          .fontWeight = FontWeight::SemiBold,
          .color = colorSpecFromRole(ColorRole::Label1),
      }));
      auto tools = pill(Style::spaceSm);
      if (dock.showTrash) {
        symbol(*tools, "trash");
      }
      symbol(*tools, "stack-2");
      symbol(*tools, "volume-high");
      symbol(*tools, "bell");
      auto line = ui::row({.align = FlexAlign::Center, .gap = Style::spaceXs * scale, .fillWidth = true});
      line->addChild(std::move(launcher));
      line->addChild(std::move(apps));
      line->addChild(ui::spacer());
      line->addChild(std::move(clock));
      line->addChild(ui::spacer());
      line->addChild(std::move(tools));
      auto plane = ui::column({
          .align = FlexAlign::Stretch,
          .justify = atTop ? FlexJustify::Start : FlexJustify::End,
          .padding = kPreviewInset * scale,
          .radius = Style::scaledRadiusMd(scale),
          .minHeight = kPreviewHeight * scale,
          .fillWidth = true,
      });
      applyWallpaperIllustration(*plane);
      plane->addChild(std::move(line));
      return plane;
    }
  } // namespace

  std::unique_ptr<Flex> makeDockPreview(const DockConfig& dock, const std::vector<BarConfig>& bars, float scale) {
    if (const BarConfig* bar = dock_panel::barShowing(dock, bars); bar != nullptr) {
      return makeDockInPanelPreview(dock, bar->position == "top", scale);
    }
    constexpr std::size_t kHoveredApp = 1;
    const bool vertical = dock.position == DockEdge::Left || dock.position == DockEdge::Right;
    const bool atEnd = dock.position == DockEdge::Bottom || dock.position == DockEdge::Right;
    // The whole dock drawn smaller; a side dock stands upright in a low plane, so it shrinks more.
    const float shrink = (vertical ? 0.4F : 0.6F) * scale;
    const float icon = static_cast<float>(dock.iconSize) * shrink;
    const float padding = Tokens::componentDockPadding * shrink;
    const float dot = Tokens::componentDockRunningDot * shrink;
    auto capsule = ui::flex(
        vertical ? FlexDirection::Vertical : FlexDirection::Horizontal,
        {
            .align = FlexAlign::Center,
            .gap = Tokens::componentDockGap * shrink * 2.0F,
            .padding = padding,
            .fill = colorSpecFromRole(ColorRole::SolidThin),
            .radius = Style::scaledRadius(static_cast<float>(dock.radius), shrink),
        }
    );
    const auto addGlyph = [&](std::string_view name) {
      capsule->addChild(ui::glyph({
          .glyph = std::string(name),
          .glyphSize = icon * 0.7F,
          .color = colorSpecFromRole(ColorRole::Label1),
          .width = icon,
          .height = icon,
      }));
    };
    const auto place = [&](Node& node, float main, float cross) {
      node.setPosition(vertical ? cross : main, vertical ? main : cross);
    };
    const auto addApp = [&](const App& app, float size) {
      auto cell = ui::row({.width = icon, .height = icon});
      auto tile = ui::box({
          .fill = fixedColorSpec(rgbHex(app.color)),
          .radius = size * 0.24F,
          .width = size,
          .height = size,
          .participatesInLayout = false,
      });
      // A magnified icon grows away from the screen edge.
      place(*tile, (icon - size) * 0.5F, atEnd ? icon - size : 0.0F);
      cell->addChild(std::move(tile));
      const std::size_t dots = dock.showDots ? app.windows : (dock.runningBar && app.windows > 0 ? 1 : 0);
      const float length = static_cast<float>(dots) * dot * 2.0F - dot;
      for (std::size_t i = 0; i < dots; ++i) {
        auto mark = ui::box({
            .fill = colorSpecFromRole(dock.showDots ? ColorRole::Accent : ColorRole::Label2),
            .radius = dot * 0.5F,
            .width = dot,
            .height = dot,
            .participatesInLayout = false,
        });
        const float outside = (padding + dot) * 0.5F;
        place(
            *mark, (icon - length) * 0.5F + static_cast<float>(i) * dot * 2.0F,
            atEnd ? icon + outside - dot : -outside
        );
        cell->addChild(std::move(mark));
      }
      capsule->addChild(std::move(cell));
    };
    const std::string launcherGlyph = dock.launcherIcon.empty() ? "grain" : dock.launcherIcon;
    if (dock.launcherPosition == DockLauncherPosition::Start) {
      addGlyph(launcherGlyph);
    }
    for (std::size_t i = 0; i < kApps.size(); ++i) {
      addApp(kApps[i], dock.magnification && i == kHoveredApp ? icon * dock.magnificationScale : icon);
    }
    if (dock.launcherPosition == DockLauncherPosition::End) {
      addGlyph(launcherGlyph);
    }
    if (dock.showTrash) {
      addGlyph("trash");
    }
    auto plane = ui::column({
        .align = vertical ? (atEnd ? FlexAlign::End : FlexAlign::Start) : FlexAlign::Center,
        .justify = vertical ? FlexJustify::Center : (atEnd ? FlexJustify::End : FlexJustify::Start),
        .padding = kPreviewInset * scale,
        .radius = Style::scaledRadiusMd(scale),
        .minHeight = kPreviewHeight * scale,
        .fillWidth = true,
    });
    applyWallpaperIllustration(*plane);
    plane->addChild(std::move(capsule));
    return plane;
  }

  void addSettingsRowSeparators(Flex& body, float scale) {
    // Only between shown rows. The card's own background rect is a child too; a separator after it draws a line
    // on the card's top edge.
    std::vector<std::size_t> shown;
    for (std::size_t index = 0; index < body.children().size(); ++index) {
      const auto& child = body.children()[index];
      if (child->visible() && child->participatesInLayout()) {
        shown.push_back(index);
      }
    }
    for (std::size_t k = shown.size(); k > 1; --k) {
      auto separator =
          ui::separator({.thickness = metrics::kRowSeparatorThickness * scale, .spacing = 0.0F, .gradientEdges = false});
      separator->setEndOutset(Style::spaceLg * scale);
      body.insertChildAt(shown[k - 1], std::move(separator));
    }
  }

  std::unique_ptr<Flex>
  makeSettingsLinkRow(std::string_view label, std::string_view trailing, float scale, std::function<void()> onClick,
                      std::string_view glyph) {
    auto row = page_rows::labelRow({}, std::string(label), scale);
    if (!trailing.empty()) {
      row->addChild(page_rows::valueText(std::string(trailing), scale));
    }
    row->addChild(page_rows::chevronButton(std::string(label), scale, std::move(onClick), glyph));
    return row;
  }

  void updateSettingsStatusBanner(Flex& banner, Label& message, std::string_view text, bool error) {
    message.setText(text);
    message.setColor(colorSpecFromRole(error ? ColorRole::DangerText : ColorRole::AccentText));
    banner.setFill(colorSpecFromRole(error ? ColorRole::Danger : ColorRole::Accent, 0.14F));
    banner.setBorder(colorSpecFromRole(error ? ColorRole::Danger : ColorRole::Accent, 0.45F), Style::borderWidth);
    banner.setVisible(!text.empty());
  }

  std::unique_ptr<Flex> makeSettingsStatusBanner(SettingsStatusBannerProps props) {
    const float scale = props.scale;
    const bool error = props.error;
    auto banner = ui::row({
        .out = props.out,
        .align = FlexAlign::Center,
        .gap = Style::spaceSm * scale,
        .visible = !props.message.empty(),
        .configure = [scale, error](Flex& row) {
          row.setPadding(Style::spaceXs * scale, Style::spaceSm * scale);
          row.setRadius(Style::scaledRadiusMd(scale));
          row.setFill(colorSpecFromRole(error ? ColorRole::Danger : ColorRole::Accent, 0.14F));
          row.setBorder(colorSpecFromRole(error ? ColorRole::Danger : ColorRole::Accent, 0.45F), Style::borderWidth);
        },
    });
    auto message = ui::label({
        .out = props.messageOut,
        .text = std::move(props.message),
        .fontSize = Style::fontSizeCaption * scale,
        .fontWeight = FontWeight::Bold,
        .color = colorSpecFromRole(error ? ColorRole::DangerText : ColorRole::AccentText),
        .maxLines = props.scrollable ? 0 : 3,
        .flexGrow = props.scrollable ? 0.0F : 1.0F,
    });
    if (props.scrollable) {
      auto messageColumn = ui::column({
          .align = FlexAlign::Stretch,
          .maxHeight = 160.0F * scale,
          .flexGrow = 1.0F,
      });
      auto messageScroll = ui::scrollView({
          .contentScale = scale,
          .scrollbarVisible = true,
          .viewportPaddingH = 0.0F,
          .viewportPaddingV = 0.0F,
          .flexGrow = 1.0F,
          .configure = [](ScrollView& scroll) {
            scroll.clearFill();
            scroll.clearBorder();
            scroll.content()->setAlign(FlexAlign::Stretch);
          },
      });
      messageScroll->content()->addChild(std::move(message));
      messageColumn->addChild(std::move(messageScroll));
      banner->addChild(std::move(messageColumn));
    } else {
      banner->addChild(std::move(message));
    }
    if (props.onDismiss) {
      banner->addChild(
          ui::button({
              .glyph = "close",
              .glyphSize = Style::fontSizeCaption * scale,
              .variant = ButtonVariant::Ghost,
              .minWidth = Style::controlHeight * scale,
              .minHeight = Style::controlHeight * scale,
              .padding = Style::spaceXs * scale,
              .radius = Style::scaledRadiusSm(scale),
              .onClick = std::move(props.onDismiss),
          })
      );
    }
    return banner;
  }

  bool settingsSectionNeedsOfflineModeNotice(SettingsSection section) {
    switch (section) {
    case SettingsSection::Launcher:
    case SettingsSection::Location:
    case SettingsSection::Calendar:
      return true;
    case SettingsSection::Appearance:
    case SettingsSection::Security:
    case SettingsSection::Services:
    case SettingsSection::Wallpaper:
    case SettingsSection::Desktop:
    case SettingsSection::Dock:
    case SettingsSection::Panels:
    case SettingsSection::ControlCenter:
    case SettingsSection::Notifications:
    case SettingsSection::TextScale:
    case SettingsSection::Motion:
    case SettingsSection::Screenshot:
    case SettingsSection::Shell:
    case SettingsSection::Shortcuts:
    case SettingsSection::System:
    case SettingsSection::Power:
    case SettingsSection::Hooks:
    case SettingsSection::Windows:
    case SettingsSection::WindowStyle:
    case SettingsSection::Layout:
    case SettingsSection::Overview:
    case SettingsSection::Bar:
    case SettingsSection::Plugins:
    case SettingsSection::Displays:
    case SettingsSection::Input:
    case SettingsSection::DateTime:
    case SettingsSection::Language:
    case SettingsSection::DefaultApps:
    case SettingsSection::Devices:
      return false;
    }
    return false;
  }

  std::string offlineModeNoticeMessage(SettingsSection section) {
    switch (section) {
    case SettingsSection::Launcher:
      return i18n::tr("settings.window.offline-mode-notice.launcher");
    case SettingsSection::Calendar:
      return i18n::tr("settings.window.offline-mode-notice.calendar");
    case SettingsSection::Location:
      return i18n::tr("settings.window.offline-mode-notice.location");
    case SettingsSection::Appearance:
    case SettingsSection::Security:
    case SettingsSection::Services:
    case SettingsSection::Wallpaper:
    case SettingsSection::Desktop:
    case SettingsSection::Dock:
    case SettingsSection::Panels:
    case SettingsSection::ControlCenter:
    case SettingsSection::Notifications:
    case SettingsSection::TextScale:
    case SettingsSection::Motion:
    case SettingsSection::Screenshot:
    case SettingsSection::Shell:
    case SettingsSection::Shortcuts:
    case SettingsSection::System:
    case SettingsSection::Power:
    case SettingsSection::Hooks:
    case SettingsSection::Windows:
    case SettingsSection::WindowStyle:
    case SettingsSection::Layout:
    case SettingsSection::Overview:
    case SettingsSection::Bar:
    case SettingsSection::Plugins:
    case SettingsSection::Displays:
    case SettingsSection::Input:
    case SettingsSection::DateTime:
    case SettingsSection::Language:
    case SettingsSection::DefaultApps:
    case SettingsSection::Devices:
      return {};
    }
    return {};
  }

  std::unique_ptr<Flex> makeOfflineModeNotice(float scale, std::string message, bool showDisableHint) {
    if (showDisableHint) {
      message += ' ';
      message += i18n::tr("settings.window.offline-mode-notice.disable-hint");
    }
    auto panel = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceXs * scale,
        .padding = Style::spaceSm * scale,
        .configure = [scale](Flex& column) {
          column.setRadius(Style::scaledRadiusMd(scale));
          column.setFill(colorSpecFromRole(ColorRole::Fill1));
          column.setBorder(colorSpecFromRole(ColorRole::Danger), Style::borderWidth);
        },
    });
    panel->addChild(
        ui::label({
            .text = i18n::tr("settings.window.offline-mode-notice.title"),
            .fontSize = Style::fontSizeBody * scale,
            .fontWeight = FontWeight::Bold,
            .color = colorSpecFromRole(ColorRole::Label1),
        })
    );
    panel->addChild(
        ui::label({
            .text = std::move(message),
            .fontSize = Style::fontSizeCaption * scale,
            .color = colorSpecFromRole(ColorRole::Label1),
            .maxLines = 4,
        })
    );
    return panel;
  }

  std::unique_ptr<Label> makeSettingSubtitleLabel(std::string_view text, float scale) {
    return ui::label({
        .text = std::string(text),
        .fontSize = Style::fontSizeCaption * scale,
        .color = colorSpecFromRole(ColorRole::Label2),
        .maxLines = kSettingDescriptionMaxLines,
    });
  }

  std::optional<std::size_t> optionIndex(const std::vector<SelectOption>& options, std::string_view value) {
    for (std::size_t i = 0; i < options.size(); ++i) {
      if (options[i].value == value) {
        return i;
      }
    }
    return std::nullopt;
  }

  std::string optionLabel(const std::vector<SelectOption>& options, std::string_view value) {
    for (const auto& opt : options) {
      if (opt.value == value) {
        return opt.label;
      }
    }
    return std::string(value);
  }

  std::vector<std::string> optionLabels(const std::vector<SelectOption>& options) {
    std::vector<std::string> labels;
    labels.reserve(options.size());
    for (const auto& opt : options) {
      labels.push_back(opt.label);
    }
    return labels;
  }

  std::vector<ColorSwatchPreview> optionSwatchPreviews(const std::vector<SelectOption>& options) {
    std::vector<ColorSwatchPreview> previews;
    previews.reserve(options.size());
    for (const auto& opt : options) {
      previews.push_back(opt.preview);
    }
    return previews;
  }

  bool isBlankInput(std::string_view text) { return StringUtils::trim(text).empty(); }

  std::string formatSliderValue(double value, bool integerValue) {
    if (integerValue) {
      return std::format("{}", static_cast<int>(std::llround(value)));
    }
    return StringUtils::formatFixedDotDecimal(value, 2);
  }

  std::optional<double> parseDoubleInput(std::string_view text) { return StringUtils::parseDotDecimal<double>(text); }

  std::vector<SelectOption> sessionActionKindOptions() {
    return {
        {"lock", i18n::tr("session.actions.lock"), {}},
        {"lock_down", i18n::tr("session.actions.lock-down"), {}},
        {"logout", i18n::tr("session.actions.logout"), {}},
        {"suspend", i18n::tr("session.actions.suspend"), {}},
        {"lock_and_suspend", i18n::tr("session.actions.lock-and-suspend"), {}},
        {"reboot", i18n::tr("session.actions.reboot"), {}},
        {"reboot_uefi", i18n::tr("session.actions.reboot-uefi"), {}},
        {"shutdown", i18n::tr("session.actions.shutdown"), {}},
        {"hibernate", i18n::tr("session.actions.hibernate"), {}},
        {"suspend_then_hibernate", i18n::tr("session.actions.suspend-then-hibernate"), {}},
        {"command", i18n::tr("session.actions.custom"), {}},
    };
  }

  std::string
  sessionActionRowSummary(const std::vector<SelectOption>& kindOptions, const SessionPanelActionConfig& row) {
    if (row.label.has_value() && !row.label->empty()) {
      return *row.label;
    }
    return optionLabel(kindOptions, row.action);
  }

  std::string sessionActionDisplayTitle(const SessionPanelActionConfig& row) {
    return sessionActionRowSummary(sessionActionKindOptions(), row);
  }

  SearchPickerOpenRequest appPickerRequest(
      std::span<const DesktopEntry> entries, std::span<const std::string> listed,
      std::function<void(const std::string&)> onSelect
  ) {
    SearchPickerOpenRequest request{
        .title = i18n::tr("settings.app-picker.title"),
        .options = {},
        .selectedValue = {},
        .placeholder = i18n::tr("settings.app-picker.placeholder"),
        .emptyText = i18n::tr("settings.app-picker.empty"),
        .settingPath = {},
        .onSelect = std::move(onSelect),
    };
    for (const DesktopEntry& entry : entries) {
      if (entry.hidden || entry.noDisplay || entry.exec.empty() || std::ranges::contains(listed, entry.id)) {
        continue;
      }
      request.options.push_back(SelectOption{.value = entry.id, .label = entry.name});
    }
    std::ranges::sort(request.options, {}, [](const SelectOption& o) { return StringUtils::toLower(o.label); });
    return request;
  }

} // namespace settings
