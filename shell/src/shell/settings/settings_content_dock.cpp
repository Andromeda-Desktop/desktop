#include "shell/settings/settings_content_dock.h"

#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_picture.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "system/desktop_entry.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/controls/image.h"
#include "ui/dialogs/glyph_picker_dialog.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>
#include <utility>
#include <variant>

namespace settings {
  namespace {

    using picture::Place;

    constexpr float kStripHeight = 92.0F;
    constexpr std::string_view kSettingsApp = "dev.andromeda.Settings";
    // A dock drawn this much smaller than it is leaves the strip some wallpaper at the usual sizes.
    constexpr float kStripShrink = 5.0F / 6.0F;

    std::string text(std::string_view key) { return i18n::tr("settings.dock-page." + std::string(key)); }

    const SettingEntry* rowOf(const SettingsDockContext& ctx, std::string_view key) {
      const auto it = std::ranges::find_if(ctx.rows, [key](const auto* row) { return settingRowKey(*row) == key; });
      return it != ctx.rows.end() ? *it : nullptr;
    }

    // Fills its parent's room whatever that is; the picture is cut to it.
    class Backdrop final : public PictureBox {
    public:
      void setImage(std::unique_ptr<Image> image) { m_image = static_cast<Image*>(addChild(std::move(image))); }

    protected:
      void doArrange(Renderer& renderer, const LayoutRect& rect) override {
        if (m_image != nullptr) {
          m_image->setSize(rect.width, rect.height);
        }
        PictureBox::doArrange(renderer, rect);
      }

    private:
      Image* m_image = nullptr;
    };

    std::unique_ptr<Node> spareIcon(float size) {
      return ui::box({
          .fill = colorSpecFromRole(ColorRole::Label3),
          .radius = size * 0.24F,
          .width = size,
          .height = size,
      });
    }

    // Some of the desktop, as wide as the page.
    std::unique_ptr<Backdrop> desktopStrip(const SettingsDockContext& ctx, float scale) {
      auto strip = std::make_unique<Backdrop>();
      strip->setDirection(FlexDirection::Horizontal);
      strip->setAlign(FlexAlign::Center);
      strip->setJustify(FlexJustify::Center);
      strip->setFillWidth(true);
      strip->setMinHeight(kStripHeight * scale);
      strip->setRadius(Style::scaledRadius(Tokens::radiusR12, scale));
      strip->setClipChildren(true);
      strip->setFill(colorSpecFromRole(ColorRole::Fill2));
      if (ctx.renderer != nullptr && !ctx.wallpaper.empty()) {
        auto image = ui::image({
            .fit = ImageFit::Cover,
            .radius = Style::scaledRadius(Tokens::radiusR12, scale),
            .participatesInLayout = false,
        });
        image->setHitTestVisible(false);
        if (image->load(*ctx.renderer, ctx.wallpaper, {.targetSize = 1920, .mipmap = true}) != ImageLoad::Failed) {
          strip->setImage(std::move(image));
        }
      }
      return strip;
    }

    // The panel with the dock in it: the apps on one line with the clock and the symbols.
    std::unique_ptr<Flex> panelStrip(const SettingsDockContext& ctx, float scale) {
      const float height = Tokens::sizeControlS * scale;
      const auto pill = [&] {
        return ui::row({
            .align = FlexAlign::Center,
            .gap = Tokens::spaceP8 * scale,
            .paddingH = Tokens::spaceP8 * scale,
            .fill = fixedColorSpec(picture::glassColor()),
            .radius = height * 0.5F,
            .height = height,
        });
      };
      const auto symbol = [&](Flex& into, std::string_view glyph) {
        into.addChild(
            ui::glyph({
                .glyph = std::string(glyph),
                .glyphSize = Tokens::sizeSymbolInline * scale,
                .color = colorSpecFromRole(ColorRole::Label1),
            })
        );
      };
      auto launcher = pill();
      symbol(*launcher, "grain");
      auto apps = pill();
      const auto entries = desktopEntriesSnapshot();
      constexpr std::size_t kMostApps = 8;
      for (std::size_t i = 0; i < std::min(ctx.dock.pinned.size(), kMostApps); ++i) {
        const std::string& id = ctx.dock.pinned[i];
        const auto entry = std::ranges::find_if(*entries, [&id](const DesktopEntry& e) {
          return e.id == id || e.id == id + ".desktop";
        });
        const float icon = Tokens::spaceP20 * scale;
        auto picture = entry != entries->end() && ctx.appIcon ? ctx.appIcon(*entry, icon) : nullptr;
        apps->addChild(picture != nullptr ? std::move(picture) : spareIcon(icon));
      }
      auto tools = pill();
      if (ctx.dock.showTrash) {
        symbol(*tools, "trash");
      }
      symbol(*tools, "volume-high");
      symbol(*tools, "bell");
      auto strip = desktopStrip(ctx, scale);
      strip->setAlign(ctx.panelAtTop ? FlexAlign::Start : FlexAlign::End);
      strip->setPadding(Tokens::spaceP12 * scale);
      strip->setGap(Tokens::spaceP8 * scale);
      strip->addChild(std::move(launcher));
      strip->addChild(std::move(apps));
      strip->addChild(ui::spacer());
      strip->addChild(std::move(tools));
      return strip;
    }

    // The dock itself: the pinned apps, this window as the open one, and what else stands in it.
    std::unique_ptr<Flex> dockStrip(const SettingsDockContext& ctx, float scale) {
      const DockConfig& dock = ctx.dock;
      const float icon = std::min(static_cast<float>(dock.iconSize) * kStripShrink, 60.0F) * scale;
      const float padding = Tokens::spaceP8 * scale;
      const float mark = Tokens::spaceP4 * scale;

      auto strip = desktopStrip(ctx, scale);

      auto pill = ui::row({
          .align = FlexAlign::Center,
          .gap = Tokens::spaceP8 * scale,
          .padding = padding,
          .fill = fixedColorSpec(picture::glassColor()),
          .radius = Style::scaledRadius(static_cast<float>(dock.radius) * kStripShrink, scale),
          .opacity = dock.enabled ? 1.0F : 0.4F,
      });
      const auto cell = [&](std::unique_ptr<Node> content, std::size_t windows) {
        // The mark hangs into the pill's padding, as on the dock.
        auto box = std::make_unique<PictureBox>();
        box->setMinWidth(icon);
        box->setMinHeight(icon);
        box->addChild(std::move(content));
        const std::size_t marks = dock.showDots ? windows : dock.runningBar ? std::min<std::size_t>(windows, 1) : 0;
        const float length = static_cast<float>(marks) * mark * 1.5F - mark * 0.5F;
        for (std::size_t i = 0; i < marks; ++i) {
          auto dot = ui::box({
              .fill = colorSpecFromRole(ColorRole::Label1),
              .radius = mark * 0.5F,
              .width = mark,
              .height = mark,
              .participatesInLayout = false,
          });
          dot->setPosition(
              (icon - length) * 0.5F + static_cast<float>(i) * mark * 1.5F, icon + padding * 0.5F - mark * 0.5F
          );
          box->addChild(std::move(dot));
        }
        pill->addChild(std::move(box));
      };
      const auto symbol = [&](std::string_view glyph) {
        cell(
            ui::glyph({
                .glyph = std::string(glyph),
                .glyphSize = icon * 0.58F,
                .color = colorSpecFromRole(ColorRole::Label1),
                .width = icon,
                .height = icon,
            }),
            0
        );
      };
      const auto divider = [&] {
        pill->addChild(
            ui::box({
                .fill = colorSpecFromRole(ColorRole::Label3),
                .width = scale,
                .height = icon * 0.8F,
            })
        );
      };

      const auto entries = desktopEntriesSnapshot();
      const auto app = [&](std::string_view id, std::size_t windows) {
        const auto entry = std::ranges::find_if(*entries, [id](const DesktopEntry& e) {
          return e.id == id || e.id == std::string(id) + ".desktop";
        });
        auto picture = entry != entries->end() && ctx.appIcon ? ctx.appIcon(*entry, icon) : nullptr;
        cell(picture != nullptr ? std::move(picture) : spareIcon(icon), windows);
      };
      const std::string launcher = dock.launcherIcon.empty() ? "grain" : dock.launcherIcon;
      if (dock.launcherPosition == DockLauncherPosition::Start) {
        symbol(launcher);
      }
      constexpr std::size_t kMostApps = 12;
      bool settingsPinned = false;
      for (std::size_t i = 0; i < std::min(dock.pinned.size(), kMostApps); ++i) {
        const bool self = dock.pinned[i].starts_with(kSettingsApp);
        settingsPinned = settingsPinned || self;
        app(dock.pinned[i], self ? 1 : i == 0 ? 2 : 0);
      }
      if (dock.showRunning && !settingsPinned) {
        divider();
        app(kSettingsApp, 1);
      }
      if (dock.showStacks || dock.showTrash) {
        divider();
      }
      if (dock.showStacks) {
        symbol("folder");
      }
      if (dock.launcherPosition == DockLauncherPosition::End) {
        symbol(launcher);
      }
      if (dock.showTrash) {
        symbol("trash");
      }
      strip->addChild(std::move(pill));
      return strip;
    }

    // White on any wallpaper, a little dimmer in the dark.
    std::string bright(float alpha = 1.0F) {
      return picture::fill(isResolvedLightTheme() ? rgbHex(0xFFFFFF) : rgbHex(0xD5D9EE), alpha);
    }

    std::unique_ptr<Node>
    miniature(const SettingsDockContext& ctx, float width, const std::function<std::string()>& body) {
      Picture picture(width, pieces::kChoiceWidth, pieces::kChoiceHeight, Tokens::radiusR8);
      picture.wallpaper(
          ctx.renderer, ctx.wallpaper, {0.0F, 0.0F, pieces::kChoiceWidth, pieces::kChoiceHeight}, Tokens::radiusR8
      );
      picture.art(body);
      picture.root().setHitTestVisible(false);
      return picture.take();
    }

    constexpr Place kDockBelow{21.0F, 40.0F, 38.0F, 6.0F};

    std::unique_ptr<Node> placePicture(const SettingsDockContext& ctx, const std::string& edge, float width) {
      return miniature(ctx, width, [edge, top = ctx.panelAtTop] {
        if (edge == "panel") {
          const float y = top ? 4.0F : 40.0F;
          return picture::rect({5, y, 7, 6}, 3.0F, bright(0.5F))
              + picture::rect({14, y, 28, 6}, 3.0F, bright())
              + picture::rect({62, y, 13, 6}, 3.0F, bright(0.5F));
        }
        const Place dock = edge == "left" ? Place{4.0F, 12.0F, 6.0F, 26.0F}
            : edge == "right"             ? Place{70.0F, 12.0F, 6.0F, 26.0F}
            : edge == "top"               ? Place{21.0F, 4.0F, 38.0F, 6.0F}
                                          : kDockBelow;
        return picture::rect(dock, 3.0F, bright());
      });
    }

    std::unique_ptr<Node> hidePicture(const SettingsDockContext& ctx, const std::string& when, float width) {
      return miniature(ctx, width, [when] {
        // Lighter than the page in the dark, or the window is lost on a dark wallpaper.
        const std::string paper = picture::fill(
            isResolvedLightTheme() ? picture::paperColor()
                                   : lerpColor(picture::paperColor(), colorForRole(ColorRole::Label1), 0.16F)
        );
        if (when == "never") {
          return picture::rect({16, 7, 48, 29}, 4.0F, paper) + picture::rect(kDockBelow, 3.0F, bright());
        }
        if (when == "covered") {
          return picture::rect({8, 12, 64, 40}, 4.0F, paper)
              + picture::rect(kDockBelow, 3.0F, picture::fill(ColorRole::Fill3));
        }
        // Always away: only a line at the edge tells where it comes from.
        return picture::rect({16, 7, 48, 35}, 4.0F, paper) + picture::rect({33, 47, 14, 1.5F}, 0.75F, bright());
      });
    }

    std::unique_ptr<Node> markPicture(const SettingsDockContext& ctx, std::size_t dots, float width) {
      const float scale = width / pieces::kChoiceWidth;
      const float size = 26.0F * scale;
      Picture picture(width, pieces::kChoiceWidth, pieces::kChoiceHeight, Tokens::radiusR8);
      const auto entries = desktopEntriesSnapshot();
      const auto files =
          std::ranges::find_if(*entries, [](const DesktopEntry& e) { return e.id.starts_with("dev.andromeda.Files"); });
      auto icon = files != entries->end() && ctx.appIcon ? ctx.appIcon(*files, size) : nullptr;
      if (icon == nullptr) {
        icon = spareIcon(size);
      }
      icon->setParticipatesInLayout(false);
      icon->setPosition((width - size) * 0.5F, (dots == 0 ? 12.0F : 8.0F) * scale);
      picture.root().addChild(std::move(icon));
      picture.art([dots] {
        std::string out;
        const float length = static_cast<float>(dots) * 7.0F - 3.0F;
        for (std::size_t i = 0; i < dots; ++i) {
          out += picture::rect(
              {(pieces::kChoiceWidth - length) * 0.5F + static_cast<float>(i) * 7.0F, 39.0F, 4.0F, 4.0F}, 2.0F,
              picture::fill(ColorRole::Label1)
          );
        }
        return out;
      });
      picture.root().setHitTestVisible(false);
      return picture.take();
    }

    // The options of a select row as pictures, those of `order` first; `wording` names an option shorter than its row.
    template <class Draw>
    std::unique_ptr<Flex> pictureRow(
        const SettingsDockContext& ctx, const SettingEntry& row, Draw draw,
        std::initializer_list<std::string_view> order, std::string_view wording = {}
    ) {
      const auto& select = std::get<SelectSetting>(row.control);
      std::vector<SelectOption> options = select.options;
      std::ranges::stable_sort(options, {}, [&](const SelectOption& option) {
        return std::ranges::find(order, option.value) - order.begin();
      });
      std::vector<pieces::PictureChoice> choices;
      for (const auto& option : options) {
        choices.push_back({
            .value = option.value,
            .label = wording.empty() ? option.label : text(std::string(wording) + option.value),
            .selected = option.value == select.selectedValue,
            .draw = [&ctx, draw, value = option.value](float width) { return draw(ctx, value, width); },
        });
      }
      return pieces::pictures(
          std::move(choices), ctx.scale,
          [set = ctx.factory->context().setOverride, setAll = ctx.factory->context().setOverrides, path = row.path,
           grouped = select.groupedCommit](std::string value) {
            if (grouped) {
              setAll(grouped(value, path));
            } else {
              set(path, std::move(value));
            }
          }
      );
    }

    // The picture the row holds, pressed to pick another.
    std::unique_ptr<Node> glyphButton(const SettingsDockContext& ctx, const SettingEntry& row) {
      const std::string& now = std::get<TextSetting>(row.control).value;
      return ui::button({
          .glyph = now.empty() ? std::string("grain") : now,
          .glyphSize = Tokens::sizeSymbol * ctx.scale,
          .variant = ButtonVariant::Default,
          .tooltip = text("launcher-picture"),
          .minWidth = Tokens::sizeControlS * ctx.scale,
          .minHeight = Tokens::sizeControlS * ctx.scale,
          .padding = 0.0F,
          .radius = Style::scaledRadiusMd(ctx.scale),
          .onClick = [set = ctx.factory->context().setOverride, path = row.path, now] {
            GlyphPickerDialogOptions options;
            if (!now.empty()) {
              options.initialGlyph = now;
            }
            (void)GlyphPickerDialog::open(std::move(options), [set, path](std::optional<GlyphPickerResult> result) {
              if (result.has_value()) {
                set(path, result->name);
              }
            });
          },
      });
    }

    std::unique_ptr<Node> sizeIcon(const SettingsDockContext& ctx, float size) {
      const auto entries = desktopEntriesSnapshot();
      const auto files =
          std::ranges::find_if(*entries, [](const DesktopEntry& e) { return e.id.starts_with("dev.andromeda.Files"); });
      auto icon = files != entries->end() && ctx.appIcon ? ctx.appIcon(*files, size) : nullptr;
      return icon != nullptr ? std::move(icon) : spareIcon(size);
    }

  } // namespace

  std::vector<DockScreen> dockScreens(const DockConfig& dock, std::size_t displays) {
    if (displays < 2 && dock.monitorOverrides.empty()) {
      return {};
    }
    std::vector<DockScreen> screens{{.label = text("same"), .table = {}}};
    for (const auto& override : dock.monitorOverrides) {
      screens.push_back({.label = override.match, .table = override.tableName});
    }
    return screens;
  }

  void addSettingsDock(Flex& content, const SettingsDockContext& ctx) {
    const float scale = ctx.scale;
    const auto& calls = ctx.factory->context();
    // A piece stands for its row: a search result lights it up.
    const auto add = [&](Flex& group, std::unique_ptr<Flex> piece, std::initializer_list<const SettingEntry*> rows) {
      Flex* shown = static_cast<Flex*>(group.addChild(std::move(piece)));
      for (const SettingEntry* row : rows) {
        if (row != nullptr && !calls.highlightKey.empty() && calls.highlightKey == settingEntryKey(*row)) {
          if (calls.setScrollTarget) {
            calls.setScrollTarget(shown);
          }
          const ColorSpec rest = shown->fill();
          shown->setFill(selectionStyle().highlightFill);
          if (calls.fadeHighlight) {
            calls.fadeHighlight(*shown, rest);
          }
        }
      }
    };

    content.addChild(ctx.inPanel ? panelStrip(ctx, scale) : dockStrip(ctx, scale));

    auto choices = pieces::pairs(scale);
    if (const auto* row = rowOf(ctx, "dock.position"); row != nullptr) {
      add(*choices,
          pieces::titled(text("place"), pictureRow(ctx, *row, placePicture, {"panel", "left", "bottom", "right", "top"}), scale),
          {row});
    }
    if (const auto* row = rowOf(ctx, "dock.hide"); row != nullptr) {
      add(*choices,
          pieces::titled(text("hide"), pictureRow(ctx, *row, hidePicture, {"never", "covered", "always"}), scale),
          {row});
    }
    const auto* size = rowOf(ctx, "theme-overrides.dock.icon");
    if (size == nullptr) {
      size = rowOf(ctx, "dock.icon_size");
    }
    if (size != nullptr) {
      const auto& slider = std::get<SliderSetting>(size->control);
      add(*choices,
          pieces::titled(
              text("size"),
              pieces::amount(
                  {.value = slider.value,
                   .min = slider.minValue,
                   .max = slider.maxValue,
                   .step = slider.step,
                   .name = text("size"),
                   .low = sizeIcon(ctx, Tokens::sizeSymbolInline * scale),
                   .high = sizeIcon(ctx, Tokens::sizeSymbolL * scale),
                   .moved = {},
                   .commit =
                       [set = calls.setOverride, path = size->path, whole = slider.integerValue](double value) {
                         set(path,
                             whole ? ConfigOverrideValue{static_cast<std::int64_t>(std::llround(value))}
                                   : ConfigOverrideValue{value});
                       }},
                  scale
              ),
              scale
          ),
          {size});
    }
    const auto* grows = rowOf(ctx, "dock.magnification");
    const auto* growth = rowOf(ctx, "dock.magnification_scale");
    if (grows != nullptr && growth != nullptr) {
      const auto& slider = std::get<SliderSetting>(growth->control);
      add(*choices,
          pieces::titled(
              text("grow"),
              pieces::amount(
                  // The lower end is off, so one slider says both whether and how much.
                  {.value = ctx.dock.magnification ? slider.value : slider.minValue,
                   .min = slider.minValue,
                   .max = slider.maxValue,
                   .step = slider.step,
                   .name = text("grow"),
                   .low = pieces::amountWord(text("grow-off"), scale),
                   .high = pieces::amountWord(text("grow-big"), scale),
                   .moved = {},
                   .commit =
                       [setAll = calls.setOverrides, on = grows->path, by = growth->path,
                        off = slider.minValue + slider.step * 0.5](double value) {
                         if (value < off) {
                           setAll({{on, false}});
                         } else {
                           setAll({{on, true}, {by, value}});
                         }
                       }},
                  scale
              ),
              scale
          ),
          {grows, growth});
    }
    content.addChild(std::move(choices));

    content.addChild(pieces::heading(text("in-dock"), scale));
    auto inside = pieces::quarters(scale);
    const auto* launcherAt = rowOf(ctx, "dock.launcher_position");
    const bool launcher = ctx.dock.launcherPosition != DockLauncherPosition::None;
    if (launcherAt != nullptr) {
      add(*inside,
          pieces::line(
              "rocket", text("launcher"), ctx.factory->makeValueToggle(launcher, launcherAt->path, "start", "none"),
              scale
          ),
          {launcherAt});
    }
    for (const auto& [key, glyph, label] : std::initializer_list<std::array<std::string_view, 3>>{
             {"dock.show_running", "app-window", "open-apps"},
             {"dock.show_stacks", "folder", "shelf"},
             {"dock.show_trash", "trash", "trash"},
         }) {
      if (const auto* row = rowOf(ctx, key); row != nullptr) {
        add(*inside, pieces::line(glyph, text(label), ctx.factory->makeEntryControl(*row), scale), {row});
      }
    }
    content.addChild(std::move(inside));

    content.addChild(pieces::heading(text("more"), scale));
    auto more = pieces::pairs(scale);
    if (const auto* row = rowOf(ctx, "dock.show_dots"); row != nullptr) {
      auto marks = pictureRow(
          ctx, *row,
          [](const SettingsDockContext& dock, const std::string& value, float width) {
            return markPicture(dock, value == "dots" ? 3 : value == "bar" ? 1 : 0, width);
          },
          {"none", "bar", "dots"}, "mark-"
      );
      add(*more, pieces::titled(text("mark"), std::move(marks), scale), {row});
    }
    auto button = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP16 * scale});
    if (launcherAt != nullptr && launcher) {
      SelectSetting ends = std::get<SelectSetting>(launcherAt->control);
      std::erase_if(ends.options, [](const SelectOption& option) { return option.value == "none"; });
      ends.preferredWidth = 120.0F;
      auto piece = pieces::line({}, text("launcher-at"), ctx.factory->makeSelect(ends, launcherAt->path), scale);
      piece->setFlexGrow(1.0F);
      add(*button, std::move(piece), {});
    }
    if (const auto* row = rowOf(ctx, "dock.launcher_icon"); row != nullptr && launcher) {
      auto piece = pieces::line({}, text("launcher-picture"), glyphButton(ctx, *row), scale);
      piece->setFlexGrow(1.0F);
      add(*button, std::move(piece), {row});
    }
    if (!button->children().empty()) {
      more->addChild(std::move(button));
    }
    if (const auto* row = rowOf(ctx, "dock.active_monitor_only"); row != nullptr) {
      add(*more, pieces::line({}, text("this-screen"), ctx.factory->makeEntryControl(*row), scale), {row});
    }
    if (!ctx.screens.empty()) {
      std::vector<std::string> names;
      std::size_t selected = 0;
      for (std::size_t i = 0; i < ctx.screens.size(); ++i) {
        names.push_back(ctx.screens[i].label);
        selected = ctx.screens[i].table == ctx.screen ? i : selected;
      }
      more->addChild(
          pieces::line(
              {}, text("each-screen"),
              ui::select({
                  .options = std::move(names),
                  .selectedIndex = selected,
                  .fontSize = Style::fontSizeBody * scale,
                  .controlHeight = Style::controlHeight * scale,
                  .glyphSize = Style::fontSizeBody * scale,
                  .actions = {text("add-screen")},
                  .onAction = [add = ctx.addScreen](std::size_t) { add(); },
                  .width = metrics::kSelectWidth * scale,
                  .height = Style::controlHeight * scale,
                  .onSelectionChanged = [screens = ctx.screens, select = ctx.selectScreen](
                                            std::size_t index, std::string_view
                                        ) { select(screens[index].table); },
              }),
              scale
          )
      );
    }
    content.addChild(std::move(more));
  }

} // namespace settings
