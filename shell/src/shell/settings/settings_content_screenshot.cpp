#include "shell/settings/settings_content_screenshot.h"

#include "i18n/i18n.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_registry.h"
#include "shell/settings/settings_row_pieces.h"
#include "ui/controls/flex.h"

#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace settings {
  namespace {

    std::string text(std::string_view key) { return i18n::tr("settings.screenshot-page." + std::string(key)); }

    void addGroup(Flex& content, std::unique_ptr<Flex> group) {
      if (!group->children().empty()) {
        content.addChild(std::move(group));
      }
    }

  } // namespace

  void addSettingsScreenshot(Flex& content, std::vector<const SettingEntry*> rows, SettingsControlFactory& factory) {
    const std::vector<const SettingEntry*> shown = rows;
    const RowPieces page(factory, std::move(rows));
    const float scale = page.scale();
    const auto row = [&](std::string_view key) { return page.row("shell.screenshot." + std::string(key)); };

    auto after = pieces::pairs(scale);
    page.line(*after, row("copy_to_clipboard"), text("copy"), "clipboard");
    page.line(*after, row("annotate"), text("edit"), "pencil");
    page.line(*after, row("save_to_file"), text("save"), "folder");
    page.line(*after, row("format"), text("format"));
    addGroup(content, std::move(after));
    page.line(content, row("directory"), text("folder"));
    page.line(content, row("filename_pattern"), text("name"));

    auto how = pieces::pairs(scale);
    page.line(*how, row("show_cursor"), text("pointer"));
    page.line(*how, row("freeze_screen"), text("freeze"));
    page.line(*how, row("remember_last_region"), text("region"));
    page.line(*how, row("pipe_to_command"), text("command-on"));
    addGroup(content, std::move(how));
    page.line(content, row("pipe_command"), text("command"));

    auto reading = pieces::pairs(scale);
    page.line(*reading, page.row("shell.picture_text.keep_line_breaks"), text("line-breaks"));
    page.line(*reading, page.row("shell.picture_text.select_in_viewer"), text("in-viewer"));
    auto scripts = pieces::pairs(scale);
    for (const SettingEntry* entry : shown) {
      if (entry->section != SettingsSection::TextInPictures || !std::holds_alternative<ButtonSetting>(entry->control)) {
        continue;
      }
      auto control = page.factory().makeEntryControl(*entry);
      auto piece = entry->subtitle.empty()
          ? pieces::line({}, entry->title, std::move(control), scale)
          : pieces::titled(
                entry->title, pieces::note(entry->subtitle, scale), scale, pieces::Room::Tight, std::move(control)
            );
      page.add(*scripts, std::move(piece), {entry});
    }
    if (reading->children().empty() && scripts->children().empty()) {
      return;
    }
    content.addChild(pieces::heading(text("text"), scale));
    addGroup(content, std::move(reading));
    addGroup(content, std::move(scripts));
    content.addChild(pieces::note(i18n::tr("settings.picture-text.footnote"), scale));
  }

} // namespace settings
