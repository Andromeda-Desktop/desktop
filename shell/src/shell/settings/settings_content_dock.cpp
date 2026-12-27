#include "shell/settings/settings_content_dock.h"

#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "shell/settings/settings_content.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_picture.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_row_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "system/desktop_entry.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/image.h"
#include "ui/controls/reorder_controller.h"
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

    constexpr float kStripHeight = 92.0F;
    // The strip is about as wide as the page; the renderer adds the screen's scale. A size the kept copy has.
    constexpr int kStripPictureSize = 1024;
    constexpr std::string_view kSettingsApp = "dev.andromeda.Settings";
    // A dock drawn this much smaller than it is leaves the strip some wallpaper at the usual sizes.
    constexpr float kStripShrink = 5.0F / 6.0F;
    constexpr float kSliderRowWidth = 400.0F;
    // A kept app and its name; they narrow when there are many.
    constexpr float kTileWidth = 72.0F;
    constexpr float kTileNarrowest = 40.0F;
    constexpr float kTileIcon = 40.0F;

    std::string text(std::string_view key) { return i18n::tr("settings.dock-page." + std::string(key)); }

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
        if (image->load(*ctx.renderer, ctx.wallpaper, picture::wallpaperRequest(kStripPictureSize)) != ImageLoad::Failed) {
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

    // A choice as words side by side, those in `order` first and in that order; `word` renames them.
    void choiceRow(
        Flex& card, const RowPieces& page, const SettingEntry* row, std::string name,
        std::initializer_list<std::string_view> order,
        const std::function<std::string(const SelectOption&)>& word = {}
    ) {
      if (row == nullptr) {
        return;
      }
      SelectSetting choices = std::get<SelectSetting>(row->control);
      const auto rank = [order](const SelectOption& option) {
        return std::ranges::find(order, option.value) - order.begin();
      };
      std::ranges::stable_sort(choices.options, {}, rank);
      if (word) {
        for (SelectOption& option : choices.options) {
          option.label = word(option);
        }
      }
      choices.segmented = true;
      choices.tiles = false;
      page.add(
          card, group::row(std::move(name), page.factory().makeSelect(choices, row->path), page.scale()), {row}
      );
    }

    void controlRow(Flex& card, const RowPieces& page, const SettingEntry* row, std::string name) {
      if (row != nullptr) {
        page.add(card, group::row(std::move(name), page.factory().makeEntryControl(*row), page.scale()), {row});
      }
    }

    std::unique_ptr<Flex> sliderSlot(pieces::Amount amount, float scale) {
      auto slot = ui::row({.align = FlexAlign::Center, .width = kSliderRowWidth * scale});
      auto slider = pieces::amount(std::move(amount), scale);
      slider->setFlexGrow(1.0F);
      slot->addChild(std::move(slider));
      return slot;
    }

    std::unique_ptr<Button> plainButton(
        std::string glyph, std::string name, float size, float scale, std::function<void()> press
    ) {
      return ui::button({
          .glyph = std::move(glyph),
          .glyphSize = Tokens::sizeSymbolInline * scale,
          .variant = ButtonVariant::Ghost,
          .tooltip = name,
          .minWidth = size,
          .minHeight = size,
          .padding = 0.0F,
          .radius = size * 0.5F,
          .onClick = std::move(press),
          .configure = [name](Button& button) {
            button.setAccessible({.role = AccessibleRole::Button, .name = name, .actionName = "press"});
          },
      });
    }

    // The kept apps as they stand in the dock: drag one to move it, "×" takes it out, "+" adds one.
    std::unique_ptr<Flex> keptApps(const SettingsDockContext& ctx, float scale) {
      const std::vector<std::string>& pinned = ctx.dock.pinned;
      const auto set = [commit = ctx.factory->context().setOverride, path = ctx.pinnedPath](
                           std::vector<std::string> apps
                       ) { commit(path, std::move(apps)); };
      const auto places = static_cast<float>(pinned.size() + 1);
      const float room =
          metrics::liveContentWidth() - 2.0F * metrics::kGroupPaddingH - (places - 1.0F) * Tokens::spaceP8;
      const float width = std::clamp(room / places, kTileNarrowest, kTileWidth) * scale;
      const float icon = std::min(kTileIcon * scale, width - Tokens::spaceP8 * scale);
      const float cross = Tokens::sizeSymbol * scale;

      auto list = std::make_unique<ReorderList>(scale, [live = ctx.pinned, set](ReorderDrag::Move move) {
        std::vector<std::string> apps = live();
        if (applyReorder(apps, move)) {
          set(std::move(apps));
        }
      });
      list->setDirection(FlexDirection::Horizontal);
      list->setAlign(FlexAlign::Start);
      list->setGap(Tokens::spaceP8 * scale);
      list->reorder().setHorizontal();

      const auto caption = [&](std::string name) {
        return ui::label({
            .text = std::move(name),
            .fontSize = Style::fontSizeCaption * scale,
            .color = colorSpecFromRole(ColorRole::Label1),
            .maxWidth = width,
            .maxLines = 1,
            .ellipsize = TextEllipsize::End,
        });
      };
      const auto face = [&](std::unique_ptr<Node> picture, std::string name, std::function<void()> press) {
        return ui::button({
            .variant = ButtonVariant::Ghost,
            .minWidth = width,
            .paddingV = Tokens::spaceP4 * scale,
            .paddingH = 0.0F,
            .radius = Style::scaledRadiusMd(scale),
            .onClick = std::move(press),
            .configure = [&](Button& button) {
              button.setDirection(FlexDirection::Vertical);
              button.setAlign(FlexAlign::Center);
              button.setGap(Tokens::spaceP4 * scale);
              button.addChild(std::move(picture));
              button.addChild(caption(name));
              button.setAccessible({.role = AccessibleRole::Button, .name = name, .actionName = "press"});
            },
        });
      };

      const auto entries = desktopEntriesSnapshot();
      std::vector<Node*> tiles;
      for (std::size_t i = 0; i < pinned.size(); ++i) {
        const std::string& id = pinned[i];
        const auto entry = std::ranges::find_if(*entries, [&id](const DesktopEntry& e) {
          return e.id == id || e.id == id + ".desktop";
        });
        const bool gone = entry == entries->end();
        const std::string name = gone ? id : entry->name;
        auto picture = !gone && ctx.appIcon ? ctx.appIcon(*entry, icon) : nullptr;
        auto tile = ui::column({.align = FlexAlign::Stretch, .width = width});
        auto corner = ui::row({.justify = FlexJustify::End, .fillWidth = true});
        corner->addChild(plainButton(
            "x", i18n::tr("settings.dock-page.take-out", "app", name), cross, scale,
            [page = ctx.page, live = ctx.pinned, set, rebuild = ctx.rebuild, id, name] {
              std::vector<std::string> apps = live();
              page->before = apps;
              page->tookOut = name;
              std::erase(apps, id);
              set(std::move(apps));
              rebuild();
            }
        ));
        tile->addChild(std::move(corner));
        auto button = face(
            picture != nullptr ? std::move(picture) : spareIcon(icon), gone ? text("not-installed") : name, {}
        );
        list->reorder().grab(*button, i, name);
        tile->addChild(std::move(button));
        tiles.push_back(list->addChild(std::move(tile)));
      }
      list->reorder().attach(*list, std::move(tiles), {});

      auto add = ui::column({.align = FlexAlign::Stretch, .width = width});
      add->setPadding(cross, 0.0F, 0.0F, 0.0F);
      add->addChild(face(
          ui::glyph({
              .glyph = "plus",
              .glyphSize = Tokens::sizeSymbol * scale,
              .color = colorSpecFromRole(ColorRole::Label1),
              .width = icon,
              .height = icon,
          }),
          text("add"),
          [open = ctx.factory->context().openSearchPickerPopup, live = ctx.pinned, set, path = ctx.pinnedPath] {
            if (!open) {
              return;
            }
            const std::vector<std::string> kept = live();
            std::vector<SelectOption> apps;
            for (const DesktopEntry& entry : desktopEntries()) {
              if (!entry.noDisplay && !entry.hidden && !std::ranges::contains(kept, entry.id)) {
                apps.push_back({.value = entry.id, .label = entry.name});
              }
            }
            std::ranges::sort(apps, {}, &SelectOption::label);
            open(SearchPickerOpenRequest{
                .title = text("add-app"),
                .options = std::move(apps),
                .selectedValue = {},
                .placeholder = {},
                .emptyText = {},
                .settingPath = path,
                .onSelect = [live, set](const std::string& id) {
                  std::vector<std::string> next = live();
                  if (!id.empty() && !std::ranges::contains(next, id)) {
                    next.push_back(id);
                    set(std::move(next));
                  }
                },
            });
          }
      ));

      auto strip = ui::row({.align = FlexAlign::Start, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
      strip->setPadding(Tokens::spaceP8 * scale, 0.0F);
      strip->addChild(std::move(list));
      strip->addChild(std::move(add));
      return strip;
    }

    // The rare rows, those that stand behind "More".
    constexpr std::array<std::string_view, 5> kRarePaths = {
        "dock.show_trash", "dock.show_stacks", "dock.launcher_position", "dock.launcher_icon",
        "dock.active_monitor_only",
    };

    void addKept(Flex& content, const SettingsDockContext& ctx, const RowPieces& page) {
      const float scale = ctx.scale;
      DockPageState* state = ctx.page;
      const bool sought = !ctx.highlight.empty() && std::ranges::any_of(kRarePaths, [&](std::string_view path) {
        const auto* row = page.row(path);
        return row != nullptr && settingEntryKey(*row) == ctx.highlight;
      });
      state->more = state->more || sought;
      auto more = group::more(
          i18n::tr(state->more ? "settings.dock-page.less" : "settings.window.more"), text("more-name"), scale,
          [state, rebuild = ctx.rebuild] {
            state->more = !state->more;
            rebuild();
          }
      );
      Flex& card = group::add(content, text("in-dock"), scale, std::move(more));
      card.addChild(keptApps(ctx, scale));
      if (ctx.dock.pinned.empty()) {
        card.addChild(pieces::note(text("empty"), scale));
      }
      if (!state->tookOut.empty()) {
        card.addChild(group::row(
            i18n::tr("settings.dock-page.took-out", "app", state->tookOut),
            group::button(
                text("undo"), ButtonVariant::Tonal, scale,
                [state, set = ctx.factory->context().setOverride, path = ctx.pinnedPath, rebuild = ctx.rebuild] {
                  state->tookOut.clear();
                  set(path, std::exchange(state->before, {}));
                  rebuild();
                }
            ),
            scale
        ));
      }
      controlRow(card, page, page.row("dock.show_running"), text("open-apps"));
      choiceRow(
          card, page, page.row("dock.show_dots"), text("mark"), {"bar", "dots", "none"},
          [](const SelectOption& option) { return text("mark-" + option.value); }
      );
      if (state->more) {
        controlRow(card, page, page.row("dock.show_trash"), text("trash"));
        controlRow(card, page, page.row("dock.show_stacks"), text("shelf"));
        const auto* launcherAt = page.row("dock.launcher_position");
        const bool launcher = ctx.dock.launcherPosition != DockLauncherPosition::None;
        if (launcherAt != nullptr) {
          page.add(
              card,
              group::row(
                  text("launcher"), ctx.factory->makeValueToggle(launcher, launcherAt->path, "start", "none"), scale
              ),
              {launcherAt}
          );
        }
        if (launcherAt != nullptr && launcher) {
          SelectSetting ends = std::get<SelectSetting>(launcherAt->control);
          std::erase_if(ends.options, [](const SelectOption& option) { return option.value == "none"; });
          ends.segmented = true;
          card.addChild(group::row(text("launcher-at"), ctx.factory->makeSelect(ends, launcherAt->path), scale));
        }
        if (const auto* row = page.row("dock.launcher_icon"); row != nullptr && launcher) {
          page.add(card, group::row(text("launcher-picture"), glyphButton(ctx, *row), scale), {row});
        }
        controlRow(card, page, page.row("dock.active_monitor_only"), text("this-screen"));
        if (!ctx.screens.empty()) {
          std::vector<std::string> names;
          std::size_t selected = 0;
          for (std::size_t i = 0; i < ctx.screens.size(); ++i) {
            names.push_back(ctx.screens[i].label);
            selected = ctx.screens[i].table == ctx.screen ? i : selected;
          }
          card.addChild(group::row(
              text("each-screen"),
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
          ));
        }
      }
      group::rule(card, scale);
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
    const RowPieces page(*ctx.factory, ctx.rows);

    content.addChild(ctx.inPanel ? panelStrip(ctx, scale) : dockStrip(ctx, scale));

    auto card = group::card(scale);
    choiceRow(*card, page, page.row("dock.position"), text("place"), {"bottom", "left", "right", "top", "panel"});
    choiceRow(*card, page, page.row("dock.hide"), text("hide"), {"never", "covered", "always"});
    if (const auto* size = page.row({"theme-overrides.dock.icon", "dock.icon_size"}); size != nullptr) {
      pieces::Amount amount = page.slider(*size, text("size"));
      amount.low = pieces::amountWord(text("size-small"), scale);
      amount.high = pieces::amountWord(text("size-large"), scale);
      page.add(*card, group::row(text("size"), sliderSlot(std::move(amount), scale), scale), {size});
    }
    const auto* grows = page.row("dock.magnification");
    const auto* growth = page.row("dock.magnification_scale");
    if (grows != nullptr && growth != nullptr) {
      const auto& slider = std::get<SliderSetting>(growth->control);
      page.add(
          *card,
          group::row(
              text("grow"),
              sliderSlot(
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
          {grows, growth}
      );
    }
    if (ctx.inPanel) {
      card->addChild(group::link(text("bar-settings"), {}, scale, ctx.openBar));
    }
    group::rule(*card, scale);
    content.addChild(std::move(card));

    addKept(content, ctx, page);
  }

} // namespace settings
