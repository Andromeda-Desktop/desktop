#include "open_with_menu.h"

#include "design_tokens.h"
#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "system/default_apps.h"
#include "ui/app_icon.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <gio/gdesktopappinfo.h>
#include <gio/gio.h>

namespace open_with {

  namespace {
    constexpr std::size_t kMaxApps = 8;
    constexpr std::size_t kShownExtensions = 3;

    std::string describe(std::string_view contentType) {
      gchar* description = g_content_type_get_description(std::string(contentType).c_str());
      std::string text = description != nullptr ? description : std::string(contentType);
      g_free(description);
      return text;
    }
  } // namespace

  std::string withoutDesktop(std::string id) {
    constexpr std::string_view kSuffix = ".desktop";
    if (id.ends_with(kSuffix)) {
      id.resize(id.size() - kSuffix.size());
    }
    return id;
  }

  std::optional<DefaultApp> defaultApp(std::string_view contentType) {
    const std::string id = withoutDesktop(default_apps::defaultFor(contentType));
    if (id.empty()) {
      return std::nullopt;
    }
    DefaultApp app{.id = id, .name = id, .iconFile = appIconFile(id)};
    if (GDesktopAppInfo* info = g_desktop_app_info_new((id + ".desktop").c_str())) {
      if (const char* name = g_app_info_get_display_name(G_APP_INFO(info)); name != nullptr) {
        app.name = name;
      }
      g_object_unref(info);
    }
    return app;
  }

  std::string kindNoun(std::string_view contentType) {
    using default_apps::Category;
    if (const std::optional<Category> kind = default_apps::kindOf(contentType)) {
      switch (*kind) {
        case Category::VideoPlayer: return i18n::tr("files.chooser.kind.video");
        case Category::MusicPlayer: return i18n::tr("files.chooser.kind.music");
        case Category::ImageViewer: return i18n::tr("files.chooser.kind.image");
        case Category::TextEditor: return i18n::tr("files.chooser.kind.text");
        case Category::PdfViewer: return i18n::tr("files.chooser.kind.pdf");
        case Category::WebBrowser: return i18n::tr("files.chooser.kind.web");
        case Category::Mail:
        case Category::FileManager:
        case Category::Terminal: break;
      }
    }
    return i18n::tr("files.chooser.kind.other", "type", describe(contentType));
  }

  std::string scopeLabel(std::string_view contentType) {
    return i18n::tr("files.menu.always-scope", "kind", kindNoun(contentType));
  }

  std::string scopeSummary(std::string_view contentType, const std::string& desktopId) {
    std::string label = scopeLabel(contentType);
    if (!default_apps::kindOf(contentType)) {
      return label;
    }
    std::vector<std::string> extensions;
    for (const std::string& type : default_apps::scopeTypes(contentType, desktopId)) {
      std::string extension = default_apps::extensionOf(type);
      if (!extension.empty() && !std::ranges::contains(extensions, extension)) {
        extensions.push_back(std::move(extension));
      }
    }
    if (extensions.empty()) {
      return label;
    }
    std::string list;
    for (std::size_t i = 0; i < std::min(extensions.size(), kShownExtensions); ++i) {
      list += (i == 0 ? "" : ", ") + extensions[i];
    }
    if (extensions.size() > kShownExtensions) {
      list += " " + i18n::tr("files.chooser.and-more", "count", extensions.size() - kShownExtensions);
    }
    return label + " · " + list;
  }

  std::vector<ContextMenuControlEntry> openRows(std::string_view contentType, std::vector<std::string>& ids) {
    std::vector<ContextMenuControlEntry> rows;
    std::vector<default_apps::Handler> handlers = default_apps::handlersFor(contentType);
    handlers.resize(std::min(handlers.size(), kMaxApps));
    for (const default_apps::Handler& app : handlers) {
      const std::string id = withoutDesktop(app.id);
      ids.push_back(std::string(kOpenAppCommand) + id);
      rows.push_back({.id = static_cast<std::int32_t>(ids.size()),
                      .label = app.name,
                      .shortcut = app.isDefault ? i18n::tr("files.menu.default") : std::string(),
                      .iconFile = appIconFile(id)});
    }
    return rows;
  }

  std::vector<ContextMenuControlEntry> alwaysRows(std::string_view contentType, std::vector<std::string>& ids) {
    std::vector<ContextMenuControlEntry> rows;
    rows.push_back({.label = scopeLabel(contentType), .header = true});
    std::vector<default_apps::Handler> handlers = default_apps::handlersFor(contentType);
    handlers.resize(std::min(handlers.size(), kMaxApps));
    for (const default_apps::Handler& app : handlers) {
      const std::string id = withoutDesktop(app.id);
      ids.push_back(std::string(kDefaultAppCommand) + id);
      rows.push_back({.id = static_cast<std::int32_t>(ids.size()),
                      .label = app.name,
                      .checkmark = true,
                      .toggleState = app.isDefault ? 1 : 0,
                      .iconFile = appIconFile(id)});
    }
    if (!handlers.empty()) {
      rows.push_back({.separator = true});
    }
    ids.emplace_back(kAlwaysOtherCommand);
    rows.push_back({.id = static_cast<std::int32_t>(ids.size()), .label = i18n::tr("files.menu.other-app")});
    return rows;
  }

  std::unique_ptr<Flex> popupButton(const std::optional<DefaultApp>& app, float s, float maxWidth,
                                    std::function<void(float, float)> open) {
    auto holder = std::make_shared<Flex*>(nullptr);
    const std::string name = app ? app->name : i18n::tr("files.details.choose-app");
    auto button = ui::row({.out = holder.get(), .align = FlexAlign::Center, .gap = Tokens::spaceP8 * s,
                           .paddingH = Tokens::spaceP4 * s, .fill = colorSpecFromRole(ColorRole::Fill1),
                           .radius = Style::scaledRadius(Tokens::radiusR8, s), .maxWidth = maxWidth,
                           .height = Tokens::sizeControlS * s,
                           .onClick = [holder, open = std::move(open)] {
                             if (Flex* node = *holder; node != nullptr && open) {
                               float x = 0.0F;
                               float y = 0.0F;
                               Node::mapToScene(node, 0.0F, node->height(), x, y);
                               open(x, y);
                             }
                           },
                           .hoverFill = colorSpecFromRole(ColorRole::Fill2)});
    button->accessibleState().name = name;
    if (app && !app->iconFile.empty()) {
      button->addChild(std::make_unique<AppIconNode>(app->iconFile, Tokens::sizeSymbol * s));
    }
    button->addChild(ui::label({.text = name, .fontSize = Style::fontSizeCaption * s, .fontWeight = FontWeight::Medium,
                                .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1,
                                .ellipsize = TextEllipsize::End, .flexGrow = 1.0F}));
    auto chevron = ui::row({.align = FlexAlign::Center, .width = (Tokens::sizeSymbolInline + Tokens::spaceP4) * s});
    chevron->addChild(ui::glyph({.glyph = std::string("chevron-down"), .glyphSize = Tokens::sizeSymbolInline * s,
                                 .color = colorSpecFromRole(ColorRole::Label3)}));
    button->addChild(std::move(chevron));
    return button;
  }

} // namespace open_with
