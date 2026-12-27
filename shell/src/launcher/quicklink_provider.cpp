#include "launcher/quicklink_provider.h"

#include "clipboard/clipboard_service.h"
#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "i18n/i18n.h"
#include "launcher/launcher_settings.h"
#include "launcher/web_links.h"
#include "net/url_open.h"
#include "shell/panel/panel_manager.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>

namespace {

  constexpr std::string_view kValue = "{query}";

  constexpr std::array<std::pair<std::string_view, std::string_view>, 4> kBuiltin{{
      {"aw", "https://wiki.archlinux.org/index.php?search={query}"},
      {"gh", "https://github.com/search?q={query}"},
      {"wiki", "https://en.wikipedia.org/w/index.php?search={query}"},
      {"yt", "https://www.youtube.com/results?search_query={query}"},
  }};

  // A result's id: "url:https://…" a typed address, "link:gh:andromeda" a quicklink with its value (empty for one that
  // takes none), "ask:gh" a quicklink that waits for its value.
  constexpr std::string_view kUrl = "url:";
  constexpr std::string_view kLink = "link:";
  constexpr std::string_view kAsk = "ask:";

  // Over every app and window: the user typed the whole name. Under a nickname (search_ranker.h).
  constexpr double kNamedScore = 18'000.0;
  constexpr double kAddressScore = 3600.0;
  constexpr double kPartScore = 1200.0;

  bool takesValue(std::string_view address) { return address.contains(kValue); }

  std::string fill(std::string address, std::string_view value) {
    const std::string encoded = launcher::percentEncode(value);
    for (std::size_t at = 0; (at = address.find(kValue, at)) != std::string::npos; at += encoded.size()) {
      address.replace(at, kValue.size(), encoded);
    }
    return address;
  }

  // "https://github.com/" of a search address, for a value that is still empty.
  std::string frontPage(std::string_view address) {
    const std::size_t host = address.find("://");
    const std::size_t end = host == std::string_view::npos ? host : address.find_first_of("/?#", host + 3);
    return std::string(address.substr(0, end)) + "/";
  }

} // namespace

std::string QuicklinkProvider::displayName() const { return i18n::tr("launcher.quicklinks.title"); }

std::vector<std::pair<std::string, std::string>> QuicklinkProvider::links() const {
  std::vector<std::pair<std::string, std::string>> out;
  if (m_config != nullptr) {
    for (const auto& [name, address] : launcherSettings(m_config->config()).quicklinks) {
      out.emplace_back(StringUtils::foldForSearch(name), address);
    }
  }
  for (const auto& [name, address] : kBuiltin) {
    if (!std::ranges::contains(out, name, [](const auto& link) { return std::string_view(link.first); })) {
      out.emplace_back(name, address);
    }
  }
  std::erase_if(out, [](const auto& link) {
    return link.first.empty() || link.first.contains(' ') || link.first.contains(':')
        || !(link.second.starts_with("https://") || link.second.starts_with("http://"));
  });
  std::ranges::sort(out);
  return out;
}

std::string QuicklinkProvider::address(std::string_view name) const {
  const auto all = links();
  const auto it = std::ranges::find(all, StringUtils::foldForSearch(name), [](const auto& link) { return link.first; });
  return it == all.end() ? std::string() : it->second;
}

std::optional<std::pair<std::string, std::string>> QuicklinkProvider::splitValue(std::string_view text) const {
  text = StringUtils::trimLeftView(text);
  const std::size_t space = text.find(' ');
  if (space == 0 || space == std::string_view::npos || !takesValue(address(text.substr(0, space)))) {
    return std::nullopt;
  }
  return std::pair(std::string(text.substr(0, space)), std::string(text.substr(space + 1)));
}

std::string QuicklinkProvider::site(std::string_view name) const {
  const std::string to = address(name);
  return takesValue(to) ? launcher::urlHost(to) : std::string();
}

std::optional<LauncherResult> QuicklinkProvider::resultById(const std::string& id) const {
  LauncherResult result{.id = id, .glyphName = std::string(defaultGlyphName())};
  if (id.starts_with(kUrl)) {
    const std::string to = url(id);
    if (to.empty()) {
      return std::nullopt;
    }
    result.title = i18n::tr("launcher.quicklinks.open", "name", launcher::shownUrl(to));
    result.subtitle = i18n::tr("launcher.quicklinks.address");
    result.glyphName = "world";
    return result;
  }
  if (!id.starts_with(kLink)) {
    return std::nullopt; // a name alone needs the field for its value
  }
  const std::size_t colon = id.find(':', kLink.size());
  const std::string name = id.substr(kLink.size(), colon == std::string::npos ? colon : colon - kLink.size());
  const std::string to = address(name);
  if (to.empty() || colon == std::string::npos) {
    return std::nullopt;
  }
  const std::string value = StringUtils::trim(id.substr(colon + 1));
  result.title = value.empty() || !takesValue(to)
      ? i18n::tr("launcher.quicklinks.open", "name", takesValue(to) ? launcher::urlHost(to) : launcher::shownUrl(to))
      : i18n::tr("launcher.quicklinks.search", "site", launcher::urlHost(to), "query", value);
  result.subtitle = name;
  return result;
}

std::string QuicklinkProvider::url(const std::string& resultId) const {
  if (resultId.starts_with(kUrl)) {
    // Out of the usage history or a key as well as the field, so it is checked again.
    return launcher::webAddress(resultId.substr(kUrl.size())).value_or(std::string());
  }
  const std::size_t colon = resultId.find(':', kLink.size());
  if (!resultId.starts_with(kLink) || colon == std::string::npos) {
    return {};
  }
  const std::string to = address(resultId.substr(kLink.size(), colon - kLink.size()));
  const std::string value = StringUtils::trim(resultId.substr(colon + 1));
  return !takesValue(to) ? to : value.empty() ? frontPage(to) : fill(to, value);
}

std::vector<LauncherResult> QuicklinkProvider::query(std::string_view text) const {
  std::vector<LauncherResult> out;
  const auto add = [&](std::string id, double score) {
    if (auto result = resultById(id)) {
      result->score = score;
      out.push_back(std::move(*result));
    }
  };
  if (const auto to = launcher::webAddress(text)) {
    add(std::string(kUrl) + *to, kAddressScore);
    return out;
  }
  if (const auto split = splitValue(text)) {
    add(std::string(kLink) + StringUtils::foldForSearch(split->first) + ":" + StringUtils::trim(split->second), kNamedScore);
    return out;
  }
  const std::string typed = StringUtils::foldForSearch(StringUtils::trim(text));
  if (typed.empty()) {
    return out;
  }
  constexpr std::size_t kHostLetters = 3;
  for (const auto& [name, to] : links()) {
    const bool whole = name == typed;
    if (!whole && !name.starts_with(typed) && (typed.size() < kHostLetters || !launcher::urlHost(to).contains(typed))) {
      continue;
    }
    const double score = whole ? kNamedScore : kPartScore;
    if (!takesValue(to)) {
      add(std::string(kLink) + name + ":", score);
      continue;
    }
    out.push_back({.id = std::string(kAsk) + name,
                   .title = i18n::tr("launcher.quicklinks.search-site", "site", launcher::urlHost(to)),
                   .subtitle = name,
                   .glyphName = std::string(defaultGlyphName()),
                   .score = score});
  }
  return out;
}

std::vector<LauncherResult> QuicklinkProvider::queryPrefixed(std::string_view text) const {
  if (!StringUtils::trim(text).empty()) {
    return query(text);
  }
  std::vector<LauncherResult> out;
  for (const auto& [name, to] : links()) {
    for (auto& result : query(name)) {
      if (result.subtitle == name) {
        out.push_back(std::move(result));
      }
    }
  }
  return out;
}

bool QuicklinkProvider::activate(const LauncherResult& result) {
  if (result.id.starts_with(kAsk)) {
    if (m_setQuery) {
      m_setQuery(result.id.substr(kAsk.size()) + " ");
    }
    return false; // the launcher stays for the value
  }
  std::string to = url(result.id);
  if (to.empty()) {
    return false;
  }
  // A token from the launcher surface lets the browser raise its window, also on another workspace.
  if (m_platform == nullptr || !m_platform->hasXdgActivation()) {
    return net::openInBrowser(to);
  }
  PanelManager::instance().requestActivationToken("launcher", [to = std::move(to)](const std::string& token) {
    (void)net::openInBrowser(to, token);
  });
  return true;
}

std::vector<LauncherAction> QuicklinkProvider::actions(const LauncherResult& result) const {
  std::vector<LauncherAction> out{{.id = "open", .title = i18n::tr("launcher.pill.open"), .glyph = "world"}};
  if (m_clipboard != nullptr && !url(result.id).empty()) {
    out.push_back({.id = "copy-link", .title = i18n::tr("launcher.actions.copy-link"), .glyph = "link",
                   .key = LauncherActionKey::Copy});
  }
  if (m_config != nullptr) {
    out.push_back(result.id.starts_with(kUrl)
                      ? LauncherAction{.id = std::string(kSaveAction), .title = i18n::tr("launcher.quicklinks.save"),
                                       .glyph = "bookmark"}
                      : LauncherAction{.id = "remove", .title = i18n::tr("launcher.quicklinks.remove", "name", result.subtitle),
                                       .glyph = "trash", .danger = true});
  }
  return out;
}

LauncherActionOutcome QuicklinkProvider::runAction(const LauncherResult& result, std::string_view actionId) {
  if (actionId == "copy-link" && m_clipboard != nullptr) {
    return m_clipboard->copyText(url(result.id)) ? LauncherActionOutcome::Close : LauncherActionOutcome::Ignored;
  }
  if (actionId != "remove" || m_config == nullptr) {
    return LauncherActionOutcome::Ignored;
  }
  // Cleared where only Settings or the launcher wrote it; turned off when it is built in or in config.toml.
  const std::vector<std::string> path{"shell", "launcher", "quicklinks", result.subtitle};
  bool gone = m_config->hasOverride(path) && m_config->clearOverride(path);
  if (!address(result.subtitle).empty()) {
    gone = m_config->setOverride(path, std::string());
  }
  return gone ? LauncherActionOutcome::Refresh : LauncherActionOutcome::Ignored;
}
