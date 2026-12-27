#include "shell/settings/settings_content_default_apps.h"

#include "i18n/i18n.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pieces.h"
#include "system/default_app_candidates.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/style.h"

#include <algorithm>
#include <optional>
#include <utility>

namespace settings {

  namespace {

    std::string_view categoryLabelKey(default_apps::Category category) {
      switch (category) {
      case default_apps::Category::WebBrowser:
        return "settings.default-apps.web-browser";
      case default_apps::Category::Mail:
        return "settings.default-apps.mail";
      case default_apps::Category::FileManager:
        return "settings.default-apps.file-manager";
      case default_apps::Category::Terminal:
        return "settings.default-apps.terminal";
      case default_apps::Category::TextEditor:
        return "settings.default-apps.text-editor";
      case default_apps::Category::ImageViewer:
        return "settings.default-apps.image-viewer";
      case default_apps::Category::VideoPlayer:
        return "settings.default-apps.video-player";
      case default_apps::Category::MusicPlayer:
        return "settings.default-apps.music-player";
      case default_apps::Category::PdfViewer:
        return "settings.default-apps.pdf-viewer";
      }
      return {};
    }

    void addCategory(Flex& grid, const SettingsDefaultAppsContext& ctx, default_apps::Category category) {
      const std::vector<const DesktopEntry*> candidates = default_apps::candidatesForCategory(ctx.entries, category);
      if (candidates.empty()) {
        return;
      }
      const std::string current = ctx.currentDefault(category);
      std::vector<std::string> labels;
      std::vector<std::string> ids;
      std::optional<std::size_t> selected;
      const DesktopEntry* chosen = nullptr;
      for (const DesktopEntry* entry : candidates) {
        const std::string id = entry->id + ".desktop";
        if (id == current) {
          selected = ids.size();
          chosen = entry;
        }
        ids.push_back(id);
        labels.push_back(entry->name);
      }
      // The app in use shows its icon beside the picker.
      auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * ctx.scale, .fillWidth = true});
      if (chosen != nullptr && ctx.appIcon) {
        const float size = Tokens::spaceP32 * ctx.scale;
        auto icon = ctx.appIcon(*chosen, size);
        // An app whose icon the theme does not have still gets one, so the tiles stand alike.
        line->addChild(
            icon != nullptr ? std::move(icon) : page_rows::symbol("app-window", size, ColorRole::Label2)
        );
      }
      line->addChild(
          ui::select({
                  .options = std::move(labels),
                  .selectedIndex = selected,
                  // No default yet (or one not installed): the trigger says so instead of showing the first app.
                  .clearSelection = !selected.has_value(),
                  .placeholder = i18n::tr("settings.default-apps.none"),
                  .fontSize = Style::fontSizeBody * ctx.scale,
                  .controlHeight = Style::controlHeight * ctx.scale,
                  .glyphSize = Style::fontSizeBody * ctx.scale,
                  .height = Style::controlHeight * ctx.scale,
                  .flexGrow = 1.0F,
                  .onSelectionChanged = [set = ctx.setDefault, category, ids = std::move(ids)](
                                            std::size_t index, std::string_view
                                        ) { set(category, ids[index]); },
          })
      );
      grid.addChild(pieces::titled(i18n::tr(categoryLabelKey(category)), std::move(line), ctx.scale));
    }

  } // namespace

  void addSettingsDefaultApps(Flex& content, const SettingsDefaultAppsContext& ctx) {
    auto grid = pieces::thirds(ctx.scale);
    for (const default_apps::CategorySpec& spec : default_apps::categories()) {
      addCategory(*grid, ctx, spec.category);
    }
    content.addChild(std::move(grid));
  }

} // namespace settings
