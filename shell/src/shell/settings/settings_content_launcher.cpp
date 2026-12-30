#include "shell/settings/settings_content_launcher.h"

#include "config/config_types.h"
#include "i18n/i18n.h"
#include "launcher/launcher_settings.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_content.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_picture.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_registry.h"
#include "shell/settings/settings_selection_style.h"
#include "shell/settings/settings_row_pieces.h"
#include "ui/builders.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "tokens/settings.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>
#include <utility>
#include <variant>

namespace settings {
  namespace {

    constexpr const float& kPreviewHeight = Tokens::componentSettingsLauncherPreview;

    std::string text(std::string_view key) { return i18n::tr("settings.launcher-page." + std::string(key)); }

    // The launcher over the wallpaper at its width: the search field, then icons or rows.
    std::string launcherBody(float unit, float wide, bool grid) {
      const float x = (unit - wide) * 0.5F;
      const float tall = grid ? 108.0F : 120.0F;
      const float y = (kPreviewHeight - tall) * 0.5F;
      std::string out = picture::rect({x, y, wide, tall}, 14.0F, picture::fill(picture::sheetColor()) + picture::paleEdge())
          + picture::rect({x + 10.0F, y + 10.0F, wide - 20.0F, 30.0F}, 10.0F, picture::fill(ColorRole::Fill3))
          + picture::rect({x + 22.0F, y + 23.0F, wide * 0.3F, 4.0F}, 2.0F, picture::fill(ColorRole::Label3));
      if (grid) {
        constexpr float kIcon = 28.0F;
        const int count = std::max(3, static_cast<int>(wide / 72.0F));
        const float step = (wide - 20.0F) / static_cast<float>(count);
      }
      return out;
    }

    // The first apps of the list in the picture's launcher: icons in a line, or rows.
    void standApps(Picture& drawing, const std::vector<SettingsLauncherContext::App>& apps, float unit, float wide,
                   bool grid) {
      const float scale = drawing.scale();
      const float x = (unit - wide) * 0.5F;
      const float tall = grid ? 108.0F : 120.0F;
      const float y = (kPreviewHeight - tall) * 0.5F;
      const auto name = [&](const std::string& text, float width, TextAlign align) {
        Label* out = nullptr;
        auto label = ui::label({
            .out = &out,
            .text = text,
            .fontSize = 10.0F * scale,
            .color = colorSpecFromRole(ColorRole::Label1),
            .maxWidth = width * scale,
            .maxLines = 1,
            .textAlign = align,
            .ellipsize = TextEllipsize::End,
        });
        label->setSize(width * scale, 14.0F * scale);
        return label;
      };
      const std::size_t most = grid ? static_cast<std::size_t>(std::max(3, static_cast<int>(wide / 72.0F))) : 4;
      const float step = (wide - 20.0F) / static_cast<float>(most);
      for (std::size_t i = 0; i < std::min(most, apps.size()); ++i) {
        const float size = grid ? 28.0F : 12.0F;
        const float cx = grid ? x + 10.0F + step * (static_cast<float>(i) + 0.5F) : x + 22.0F;
        const float cy = grid ? y + 66.0F : y + 55.0F + 16.0F * static_cast<float>(i);
        if (auto icon = apps[i].icon ? apps[i].icon(size * scale) : nullptr; icon != nullptr) {
          icon->setSize(size * scale, size * scale);
          drawing.stand(std::move(icon), cx, cy);
        }
        if (grid) {
          drawing.stand(name(apps[i].name, step - 4.0F, TextAlign::Center), cx, y + 90.0F);
        } else {
          const float width = wide - 50.0F;
          drawing.stand(name(apps[i].name, width, TextAlign::Start), x + 34.0F + width * 0.5F, cy);
        }
      }
    }

    void addPreview(
        Flex& content, const SettingsLauncherContext& ctx, const RowPieces& page
    ) {
      const float scale = page.scale();
      const float unit = metrics::liveContentWidth();
      const auto* width = page.row("shell.launcher.width");
      const auto* grid = page.row("shell.launcher.app_grid");
      const double now = width != nullptr ? std::get<SliderSetting>(width->control).value
                                          : static_cast<double>(LauncherSettings::kDefaultWidth);
      // The usual width stands at a little over half the picture.
      const float wide = std::clamp(
          static_cast<float>(now / LauncherSettings::kDefaultWidth) * unit * 0.55F, 160.0F, unit - 24.0F
      );
      const bool icons = grid != nullptr && std::get<ToggleSetting>(grid->control).checked;
      Picture drawing(unit * scale, unit, kPreviewHeight, Tokens::radiusR12);
      drawing.wallpaper(ctx.renderer, ctx.wallpaper, {0, 0, unit, kPreviewHeight}, Tokens::radiusR12);
      drawing.art([unit, wide, icons] { return launcherBody(unit, wide, icons); });
      standApps(drawing, ctx.apps, unit, wide, icons);
      drawing.root().setHitTestVisible(false);
      content.addChild(drawing.take());
    }

    // Width with its way back, how results show and what the launcher opens with.
    void addShape(Flex& content, const RowPieces& page) {
      const float scale = page.scale();
      auto card = group::card(scale);
      if (const auto* width = page.row("shell.launcher.width"); width != nullptr) {
        pieces::Amount amount = page.slider(*width, text("width"));
        amount.low = pieces::amountWord(text("narrow"), scale);
        amount.high = pieces::amountWord(text("wide"), scale);
        page.add(*card, page.sliderRow(text("width"), std::move(amount)), {width});
        static constexpr auto kUsual = LauncherSettings::kDefaultWidth;
        const double now = std::get<SliderSetting>(width->control).value;
        if (static_cast<std::int32_t>(std::lround(now)) != kUsual) {
          card->addChild(
              group::row(
                  text(now < kUsual ? "width-narrower" : "width-wider"),
                  group::button(
                      text("width-usual"), ButtonVariant::Default, scale,
                      [set = page.factory().context().setOverride, path = width->path] {
                        set(path, static_cast<std::int64_t>(kUsual));
                      }
                  ),
                  scale
              )
          );
        }
      }
      if (const auto* grid = page.row("shell.launcher.app_grid"); grid != nullptr) {
        const bool icons = std::get<ToggleSetting>(grid->control).checked;
        page.add(
            *card,
            group::row(
                text("results"),
                ui::segmented({
                    .options = std::vector<ui::SegmentedOption>{{.label = text("list")}, {.label = text("grid")}},
                    .selectedIndex = icons ? std::size_t{1} : std::size_t{0},
                    .scale = scale,
                    .onChange =
                        [set = page.factory().context().setOverride, path = grid->path](std::size_t index) {
                          set(path, index == 1);
                        },
                }),
                scale
            ),
            {grid}
        );
      }
      page.words(*card, page.row("shell.launcher.layout"), text("opens-with"), {"simple", "start", "full"},
                 [](const SelectOption& option) { return text("layout-" + option.value); });
      if (group::hasRows(*card)) {
        group::rule(*card, scale);
        content.addChild(std::move(card));
      }
    }

    // What a search finds beside apps, files and settings; "More" holds how results are shown and remembered.
    void addFinds(Flex& content, const SettingsLauncherContext& ctx, const RowPieces& page) {
      const float scale = page.scale();
      constexpr std::string_view kStore = "store";
      constexpr std::array<std::pair<std::string_view, std::string_view>, 7> kFinds{{
          {"windows", "app-window"}, {"calculator", "calculator"}, {"emoji", "mood-smile"}, {"wallpaper", "photo"},
          {"panels", "layout-grid"}, {"session", "lock"},          {kStore, "download"},
      }};
      std::vector<pieces::Chip> chips;
      std::vector<const SettingEntry*> stands;
      bool store = false;
      for (const auto& [find, glyph] : kFinds) {
        const auto* row = page.row("shell.launcher.providers." + std::string(find) + ".global");
        if (row == nullptr) {
          continue;
        }
        const bool on = std::get<ToggleSetting>(row->control).checked;
        store = store || find == kStore;
        stands.push_back(row);
        chips.push_back({
            .label = text("find-" + std::string(find)),
            .on = on,
            .press = [set = page.factory().context().setOverride, path = row->path, on] { set(path, !on); },
            .glyph = std::string(glyph),
        });
      }
      const auto* tone = page.row("shell.launcher.emoji_skin_tone");
      const auto* icons = page.row("shell.launcher.show_icons");
      const auto* categories = page.row("shell.launcher.categories");
      const auto* categoryIcons = page.row("shell.launcher.category_icons_only");
      const auto* start = page.row("shell.launcher.start_view");
      const auto* view = page.row("shell.launcher.default_view");
      const auto* track = page.row("shell.launcher.track_usage");
      const auto* sort = page.row("shell.launcher.sort_by_usage");
      const bool more = page.opened(
          ctx.parts, "finds-more", {tone, icons, categories, categoryIcons, start, view, track, sort}
      );
      Flex& card =
          group::add(content, text("finds"), scale, page.more(ctx.parts, "finds-more", text("finds-more")));
      if (!chips.empty()) {
        auto body = ui::column({
            .align = FlexAlign::Stretch,
            .gap = Tokens::spaceP8 * scale,
            .paddingV = Tokens::spaceP12 * scale,
            .fillWidth = true,
        });
        body->addChild(pieces::chips(std::move(chips), scale));
        if (store) {
          body->addChild(pieces::note(text("store-note"), scale));
        }
        page.add(card, std::move(body), stands);
      }
      if (more) {
        page.words(card, start, text("all-apps"), {"category", "grid", "list"});
        page.words(card, view, text("starts-with"));
        page.control(card, categories, text("categories"));
        page.control(card, categoryIcons, text("category-icons"));
        page.control(card, icons, text("icons"));
        page.control(card, tone, text("skin-tone"));
        page.control(card, track, text("remember"));
        page.control(card, sort, text("most-used"));
      }
      group::rule(card, scale);
    }

    void addClipboard(Flex& card, const SettingsLauncherContext& ctx, const RowPieces& page) {
      const auto* keep = page.row("shell.clipboard_enabled");
      if (keep == nullptr) {
        return;
      }
      const auto* size = page.row("shell.clipboard_history_max_entries");
      const auto* paste = page.row("shell.clipboard_auto_paste");
      const auto* images = page.row("shell.clipboard_image_action_command");
      std::string value = text("clipboard-off");
      if (std::get<ToggleSetting>(keep->control).checked) {
        const auto* slider = size != nullptr ? std::get_if<SliderSetting>(&size->control) : nullptr;
        value = slider != nullptr
            ? i18n::tr("settings.launcher-page.clipboard-copies", "count", std::to_string(std::lround(slider->value)))
            : std::string{};
      }
      page.part(
          card, ctx.parts, "clipboard", text("clipboard"), std::move(value), {keep, size, paste, images},
          [&](Flex& into) {
            page.control(into, keep, text("clipboard-keep"));
            page.control(into, size, text("clipboard-size"));
            page.control(into, paste, text("clipboard-paste"));
            page.control(into, images, text("clipboard-images"));
          },
          "clipboard"
      );
    }

    // Short words that open an app or a web address; the row opens both lists.
    void addNames(Flex& card, const SettingsLauncherContext& ctx, const RowPieces& page) {
      const auto* nicknames = page.row("shell.launcher.nicknames");
      const auto* links = page.row("shell.launcher.quicklinks");
      std::size_t count = 0;
      for (const auto* row : {nicknames, links}) {
        if (row != nullptr) {
          count += std::get<StringMapSetting>(row->control).entries.size();
        }
      }
      page.part(
          card, ctx.parts, "names", text("names"), count == 0 ? i18n::tr("settings.window.none") : std::to_string(count),
          {nicknames, links},
          [&](Flex& into) {
            for (const auto* row : {nicknames, links}) {
              if (row == nullptr) {
                continue;
              }
              auto block = ui::column({
                  .align = FlexAlign::Stretch,
                  .paddingV = Tokens::spaceP8 * page.scale(),
                  .fillWidth = true,
              });
              page.factory().makeStringMapBlock(*block, *row, std::get<StringMapSetting>(row->control));
              page.add(into, std::move(block), {row});
            }
          },
          "link"
      );
    }

  } // namespace

  void addSettingsLauncher(Flex& content, SettingsLauncherContext ctx) {
    const RowPieces page(*ctx.factory, std::move(ctx.rows));
    addPreview(content, ctx, page);
    addShape(content, page);
    addFinds(content, ctx, page);
    auto card = group::card(page.scale());
    addClipboard(*card, ctx, page);
    addNames(*card, ctx, page);
    if (group::hasRows(*card)) {
      group::rule(*card, page.scale());
      content.addChild(std::move(card));
    }
    page.buttons(content, SettingsSection::Launcher);
    if (const auto* clipboard = page.row("shell.clipboard_enabled"); clipboard != nullptr) {
      page.buttons(content, clipboard->section);
    }
  }

} // namespace settings
