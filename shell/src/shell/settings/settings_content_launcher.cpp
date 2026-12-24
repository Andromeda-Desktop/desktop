#include "shell/settings/settings_content_launcher.h"

#include "i18n/i18n.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_picture.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_registry.h"
#include "shell/settings/settings_row_pieces.h"
#include "ui/builders.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <array>
#include <string_view>
#include <utility>
#include <variant>

namespace settings {
  namespace {

    // Larger than other choices: the launcher is small on the desktop.
    constexpr float kLookWidth = pieces::kChoiceWidth * 1.3F;

    std::string text(std::string_view key) { return i18n::tr("settings.launcher-page." + std::string(key)); }

    std::string strong() { return picture::fill(ColorRole::Label2); }
    std::string quiet() { return picture::fill(ColorRole::Fill3); }

    // Rows of a list: a small icon and a name, from (x, y) down.
    std::string listRows(float x, float y, float width, int count) {
      constexpr float kStep = 6.0F;
      std::string out;
      for (int i = 0; i < count; ++i) {
        const float top = y + static_cast<float>(i) * kStep;
        out += picture::rect({x, top, 4.0F, 4.0F}, 1.2F, strong());
        out +=
            picture::rect({x + 6.0F, top + 1.0F, width - 6.0F - static_cast<float>(i % 2) * 6.0F, 2.0F}, 1.0F, quiet());
      }
      return out;
    }

    // Icons in a grid, from (x, y).
    std::string iconGrid(float x, float y, int columns, int rows) {
      constexpr float kStep = 7.0F;
      std::string out;
      for (int row = 0; row < rows; ++row) {
        for (int column = 0; column < columns; ++column) {
          out += picture::rect(
              {x + static_cast<float>(column) * kStep, y + static_cast<float>(row) * kStep, 5.0F, 5.0F}, 1.5F, strong()
          );
        }
      }
      return out;
    }

    // The launcher over the desktop in each of its looks.
    std::string lookBody(const std::string& look) {
      const std::string paper = picture::fill(picture::sheetColor());
      if (look == "simple") {
        return picture::rect({22, 12, 36, 26}, 4.0F, paper)
            + picture::rect({25, 15, 30, 4}, 2.0F, quiet())
            + listRows(26, 22, 27, 2);
      }
      if (look == "start") {
        return picture::rect({17, 6, 46, 38}, 4.0F, paper)
            + iconGrid(20, 10, 6, 2)
            + picture::rect({20, 26, 40, 1}, 0.5F, quiet())
            + listRows(20, 29, 18, 1)
            + listRows(41, 29, 18, 1)
            + picture::rect({20, 38, 12, 2}, 1.0F, quiet())
            + picture::rect({56, 37, 4, 4}, 2.0F, strong());
      }
      std::string modes;
      for (const float x : {50.0F, 54.0F, 58.0F, 62.0F}) {
        modes += picture::rect({x, 11, 2, 2}, 0.7F, strong());
      }
      return picture::rect({13, 7, 54, 36}, 4.0F, paper)
          + picture::rect({17, 11, 18, 2}, 1.0F, quiet())
          + modes
          + picture::rect({13, 16, 54, 0.6F}, 0.0F, quiet())
          + listRows(17, 20, 26, 4)
          + picture::rect({50, 21, 12, 12}, 3.0F, strong())
          + picture::rect({51, 36, 10, 2}, 1.0F, quiet());
    }

    // What fills the page of a launcher: a list, a grid, or a grid under headings.
    std::string resultsBody(std::string_view kind) {
      std::string out = picture::rect({17, 7, 46, 36}, 4.0F, picture::fill(picture::sheetColor()));
      if (kind == "grid") {
        return out + iconGrid(20, 11, 6, 4);
      }
      if (kind == "list") {
        return out + listRows(21, 12, 36, 5);
      }
      for (const float top : {10.0F, 26.0F}) {
        out += picture::rect({20, top, 14, 2}, 1.0F, quiet()) + iconGrid(20, top + 5.0F, 6, 1);
      }
      return out;
    }

    // On and off of one row as two pictures.
    std::unique_ptr<Flex> resultPictures(const RowPieces& page, const SettingEntry& row, const Miniature& mini) {
      const bool grid = std::get<ToggleSetting>(row.control).checked;
      std::vector<pieces::PictureChoice> kinds;
      for (const std::string_view kind : {"list", "grid"}) {
        kinds.push_back({
            .value = std::string(kind),
            .label = text(kind),
            .selected = grid == (kind == "grid"),
            .draw = [mini, kind](float width) { return mini.draw(width, [kind] { return resultsBody(kind); }); },
        });
      }
      return pieces::pictures(
          std::move(kinds), page.scale(),
          [set = page.factory().context().setOverride, path = row.path](const std::string& value) {
            set(path, value == "grid");
          }
      );
    }

    // What a search finds beside apps, files and settings.
    void addFinds(Flex& group, const RowPieces& page) {
      const float scale = page.scale();
      constexpr std::string_view kStore = "store";
      constexpr std::array<std::string_view, 7> kFinds{"calculator", "windows", "session", "emoji",
                                                       "wallpaper",  "panels",  kStore};
      std::vector<pieces::Chip> chips;
      std::vector<const SettingEntry*> stands;
      bool store = false;
      for (const std::string_view find : kFinds) {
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
        });
      }
      if (chips.empty()) {
        return;
      }
      auto body = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * scale, .fillWidth = true});
      body->addChild(pieces::chips(std::move(chips), scale));
      if (store) {
        body->addChild(pieces::note(text("store-note"), scale));
      }
      page.add(group, pieces::titled(text("finds"), std::move(body), scale), stands);
    }

    // Two short pieces as high as the pictures beside them.
    std::unique_ptr<Flex> stacked(
        const RowPieces& page, const SettingEntry* first, std::string firstTitle, const SettingEntry* second,
        std::string secondTitle
    ) {
      auto stack = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP16 * page.scale()});
      page.line(*stack, first, std::move(firstTitle));
      page.line(*stack, second, std::move(secondTitle));
      for (const auto& piece : stack->children()) {
        piece->setFlexGrow(1.0F);
      }
      return stack;
    }

    // Rows of a section that only press something, with what that does under their name.
    void addButtons(
        Flex& content, const RowPieces& page, const std::vector<const SettingEntry*>& rows, SettingsSection section
    ) {
      const float scale = page.scale();
      for (const SettingEntry* row : rows) {
        const auto* button = std::get_if<ButtonSetting>(&row->control);
        if (button == nullptr || row->section != section || !row->path.empty()) {
          continue;
        }
        page.add(
            content,
            pieces::titled(
                row->title, pieces::note(row->subtitle, scale), scale, pieces::Room::Tight,
                page_rows::plainButton(button->label, ButtonVariant::Default, scale, button->action)
            ),
            {row}
        );
      }
    }

  } // namespace

  void addSettingsLauncher(Flex& content, SettingsLauncherContext ctx) {
    const std::vector<const SettingEntry*> rows = ctx.rows;
    const RowPieces page(*ctx.factory, std::move(ctx.rows));
    const float scale = page.scale();
    const Miniature mini{.renderer = ctx.renderer, .wallpaper = std::move(ctx.wallpaper)};

    auto looks = pieces::pairs(scale);
    if (const auto* row = page.row("shell.launcher.layout"); row != nullptr) {
      page.add(
          *looks,
          pieces::titled(
              text("look"),
              page.pictures(
                  *row, {"full", "simple", "start"},
                  [mini](const std::string& value, float width) {
                    return mini.draw(width, [value] { return lookBody(value); });
                  },
                  {}, kLookWidth
              ),
              scale
          ),
          {row}
      );
    }
    addFinds(*looks, page);
    const auto* icons = page.row("shell.launcher.show_icons");
    const auto* tone = page.row("shell.launcher.emoji_skin_tone");
    const auto* grid = page.row("shell.launcher.app_grid");
    const auto* categories = page.row("shell.launcher.categories");
    const auto* categoryIcons = page.row("shell.launcher.category_icons_only");
    const auto* start = page.row("shell.launcher.start_view");
    // Only the simple look shows its results as a grid and has categories over them.
    const bool simple = categories != nullptr;
    if (simple && grid != nullptr) {
      page.add(*looks, pieces::titled(text("results"), resultPictures(page, *grid, mini), scale), {grid});
      looks->addChild(stacked(page, categories, text("categories"), categoryIcons, text("category-icons")));
    } else if (start != nullptr) {
      page.add(
          *looks,
          pieces::titled(
              text("all-apps"),
              page.pictures(
                  *start, {"category", "grid", "list"},
                  [mini](const std::string& value, float width) {
                    return mini.draw(width, [value] { return resultsBody(value); });
                  }
              ),
              scale
          ),
          {start}
      );
      looks->addChild(stacked(page, icons, text("icons"), tone, text("skin-tone")));
    }
    content.addChild(std::move(looks));

    auto more = pieces::pairs(scale);
    page.line(*more, page.row("shell.launcher.track_usage"), text("remember"));
    page.line(*more, page.row("shell.launcher.sort_by_usage"), text("most-used"));
    if (start == nullptr) {
      page.line(*more, icons, text("icons"));
      page.line(*more, tone, text("skin-tone"));
    }
    page.line(*more, page.row("shell.launcher.default_view"), text("opens-with"));
    page.amount(
        *more, page.row("shell.launcher.width"), text("width"), pieces::amountWord(text("narrow"), scale),
        pieces::amountWord(text("wide"), scale)
    );
    if (!more->children().empty()) {
      content.addChild(std::move(more));
    }
    addButtons(content, page, rows, SettingsSection::Launcher);

    if (const auto* clipboard = page.row("shell.clipboard_enabled"); clipboard != nullptr) {
      content.addChild(pieces::heading(text("clipboard"), scale));
      auto copies = pieces::pairs(scale);
      page.line(*copies, clipboard, text("clipboard-keep"));
      page.line(*copies, page.row("shell.clipboard_history_max_entries"), text("clipboard-size"));
      page.line(*copies, page.row("shell.clipboard_auto_paste"), text("clipboard-paste"));
      content.addChild(std::move(copies));
      page.line(content, page.row("shell.clipboard_image_action_command"), text("clipboard-images"));
      addButtons(content, page, rows, clipboard->section);
    }
  }

} // namespace settings
