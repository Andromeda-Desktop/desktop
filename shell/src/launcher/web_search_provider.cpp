#include "launcher/web_search_provider.h"

#include "clipboard/clipboard_service.h"
#include "compositors/compositor_platform.h"
#include "i18n/i18n.h"
#include "launcher/web_links.h"
#include "net/url_open.h"
#include "shell/panel/panel_manager.h"

std::string WebSearchProvider::displayName() const { return i18n::tr("launcher.providers.web.title"); }

std::vector<LauncherResult> WebSearchProvider::query(std::string_view text) const {
  if (text.empty()) {
    return {};
  }
  LauncherResult result;
  result.id = std::string(text);
  result.title = i18n::tr("launcher.pill.search-web", "query", std::string(text));
  result.glyphName = std::string(defaultGlyphName());
  return {std::move(result)};
}

bool WebSearchProvider::activate(const LauncherResult& result) { return search(result.id, {}); }

bool WebSearchProvider::search(const std::string& query, const std::string& activationToken) {
  std::string url = launcher::searchUrl(query);
  // A token from the launcher surface lets the browser raise its window, also on another workspace.
  if (!activationToken.empty() || m_platform == nullptr || !m_platform->hasXdgActivation()) {
    return net::openInBrowser(url, activationToken);
  }
  PanelManager::instance().requestActivationToken("launcher", [url = std::move(url)](const std::string& token) {
    (void)net::openInBrowser(url, token);
  });
  return true;
}

std::vector<LauncherAction> WebSearchProvider::actions(const LauncherResult& /*result*/) const {
  std::vector<LauncherAction> out{{.id = "open", .title = i18n::tr("launcher.actions.search-web"), .glyph = "world"}};
  if (m_clipboard != nullptr) {
    out.push_back({.id = "copy-link", .title = i18n::tr("launcher.actions.copy-link"), .glyph = "link",
                   .key = LauncherActionKey::Copy});
  }
  return out;
}

LauncherActionOutcome WebSearchProvider::runAction(const LauncherResult& result, std::string_view actionId) {
  return actionId == "copy-link" && m_clipboard != nullptr && m_clipboard->copyText(launcher::searchUrl(result.id))
      ? LauncherActionOutcome::Close
      : LauncherActionOutcome::Ignored;
}
