#include "launcher/app_provider.h"

#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "launcher/launcher_provider.h"
#include "shell/panel/panel_manager.h"
#include "system/app_identity.h"
#include "system/default_apps.h"
#include "system/desktop_entry_launch.h"
#include "system/launch_files.h"
#include "util/fuzzy_match.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cctype>
#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>

namespace {

  constexpr Logger kLog("app-provider");
  constexpr std::size_t kMaxSearchResults = 50;
  constexpr std::string_view kDefaultAppIcon = "application-x-executable";
  constexpr double kNameMatchPriority = 3'000.0;
  constexpr double kLocalizedNameMatchPriority = 1'500.0;
  // Below any fuzzy score: those stay within a few points of zero even with their field weights.
  constexpr double kTypoMatchScore = -1'000.0;
  // A default app wins a tie on the match, ahead of the usage boost a typed query caps at 0.5 (search_ranker).
  constexpr double kDefaultAppScore = 0.75;

  bool isWordStart(std::string_view text, std::size_t i) {
    const auto alnum = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };
    return alnum(text[i]) && (i == 0 || !alnum(text[i - 1]));
  }

  // The pattern splits into prefixes of words in order: "qz" is Quill Zephyr, "vsco" Visual Studio Code.
  bool matchesWordPrefixes(std::string_view pattern, std::string_view text, std::size_t from) {
    if (pattern.empty()) return true;
    if (from > text.size() || pattern.size() > text.size() - from) return false;
    std::size_t at = from;
    for(char c : pattern) {
      at = text.find(c,at);
      if(at == std::string_view::npos) return false;
      ++at;
    }
    thread_local std::vector<std::size_t> end;
    end.assign(pattern.size()+1, std::string_view::npos);
    end[0]=from;
    for (std::size_t start=from; start<text.size(); ++start) {
      if (!isWordStart(text,start)) continue;
      for (std::size_t i=0; i<pattern.size(); ++i) {
        if (end[i]>start) continue;
        for (std::size_t j=0; j<pattern.size()-i && j<text.size()-start && pattern[i+j]==text[start+j]; ++j) {
          if(i+j+1==pattern.size()) return true;
          end[i+j+1]=std::min(end[i+j+1],start+j+1);
        }
      }
    }
    return false;
  }

  // fzy ranks, but a hit must be a substring or word prefixes: a bare subsequence ("fire" in LibreOffice Impress) is noise.
  double wordScore(std::string_view pattern, std::string_view text) {
    if (text.find(pattern) == std::string_view::npos && (pattern.size() == 1 || !matchesWordPrefixes(pattern, text, 0))) {
      return FuzzyMatch::noMatchScore;
    }
    return FuzzyMatch::score(pattern, text);
  }

  double scoreEntry(std::string_view pattern, const DesktopEntry& entry) {
    if (pattern.empty()) {
      return 0.0;
    }

    double nameScore = wordScore(pattern, entry.nameLower) * 5.0;
    if (FuzzyMatch::isMatch(nameScore) && entry.nameLower.starts_with(pattern)) {
      nameScore += 500.0;
    }
    // Keep the application name as the primary match field.
    if (FuzzyMatch::isMatch(nameScore)) {
      return nameScore + kNameMatchPriority;
    }

    double localizedNameScore = FuzzyMatch::noMatchScore;
    for (const std::string& name : entry.localizedNamesLower) {
      localizedNameScore = std::max(localizedNameScore, wordScore(pattern, name) * 5.0);
    }
    if (FuzzyMatch::isMatch(localizedNameScore)) {
      return localizedNameScore + kLocalizedNameMatchPriority;
    }

    const double genericScore = wordScore(pattern, entry.genericNameLower) * 2.0;
    auto scoreList = [&](std::string_view list, double weight) {
      double best = FuzzyMatch::noMatchScore;
      std::size_t start = 0;
      while (start < list.size()) {
        auto semi = list.find(';', start);
        auto word = (semi == std::string_view::npos) ? list.substr(start) : list.substr(start, semi - start);
        if (!word.empty()) {
          best = std::max(best, wordScore(pattern, word) * weight);
        }
        if (semi == std::string_view::npos)
          break;
        start = semi + 1;
      }
      return best;
    };

    const double keywordScore = scoreList(entry.keywordsLower, 0.8);
    const double catScore = scoreList(entry.categoriesLower, 0.3);
    const double idScore = wordScore(pattern, entry.idLower) * 1.5;
    const double execScore = wordScore(pattern, entry.execLower);

    const double best = std::max({nameScore, genericScore, keywordScore, catScore, idScore, execScore});
    if (FuzzyMatch::isMatch(best)) {
      return best;
    }
    // Nothing matched: a misspelt name ranks below every real match, fewer typos first.
    std::optional<int> typos = FuzzyMatch::typoDistance(pattern, entry.nameLower);
    for (const std::string& name : entry.localizedNamesLower) {
      if (typos == 0) break;
      if (const auto localized = FuzzyMatch::typoDistance(pattern, name)) {
        typos = std::min(typos.value_or(*localized), *localized);
      }
    }
    return typos.has_value() ? kTypoMatchScore - *typos : FuzzyMatch::noMatchScore;
  }

  double scoreAction(std::string_view pattern, const DesktopAction& action) {
    if (pattern.empty()) {
      return 0.0;
    }

    double nameScore = wordScore(pattern, action.nameLower) * 5.0;
    if (FuzzyMatch::isMatch(nameScore) && action.nameLower.starts_with(pattern)) {
      nameScore += 500.0;
    }
    const double execScore = wordScore(pattern, action.execLower);

    return std::max(nameScore, execScore);
  }

  struct AppCategoryDef {
    std::string_view id;
    std::string_view glyph;
    std::string_view desktopTokens;
  };

  // Stable category ids (used for matching) paired with chip glyphs and freedesktop
  // Categories keys. Display labels are resolved from i18n via appCategoryLabel().
  constexpr std::array<AppCategoryDef, 9> kAppCategories = {{
      {"internet", "world", "Network"},
      {"multimedia", "player-play", "AudioVideo;Audio;Video"},
      {"development", "code", "Development"},
      {"games", "device-gamepad-2", "Game"},
      {"graphics", "photo", "Graphics"},
      {"office", "briefcase", "Office"},
      {"education", "school", "Education;Science"},
      {"system", "settings", "System"},
      {"utilities", "tool", "Utility;Settings"},
  }};

  template <typename Fn> void forEachSemicolonToken(std::string_view list, Fn&& fn) {
    std::size_t start = 0;
    while (start < list.size()) {
      const auto semi = list.find(';', start);
      const auto token = (semi == std::string_view::npos) ? list.substr(start) : list.substr(start, semi - start);
      if (!token.empty() && !fn(token)) {
        return;
      }
      if (semi == std::string_view::npos) {
        break;
      }
      start = semi + 1;
    }
  }

  const std::unordered_map<std::string_view, std::size_t>& desktopCategoryIndexByToken() {
    static const auto map = [] {
      std::unordered_map<std::string_view, std::size_t> result;
      for (std::size_t i = 0; i < kAppCategories.size(); ++i) {
        forEachSemicolonToken(kAppCategories[i].desktopTokens, [&](std::string_view token) {
          result.emplace(token, i);
          return true;
        });
      }
      return result;
    }();
    return map;
  }

  std::string appCategoryLabel(std::string_view id) {
    return i18n::tr("launcher.categories.applications." + std::string(id));
  }

  std::string originLabel(DesktopEntryOrigin origin) {
    switch (origin) {
    case DesktopEntryOrigin::User:
      return i18n::tr("launcher.origins.user");
    case DesktopEntryOrigin::System:
      return i18n::tr("launcher.origins.system");
    case DesktopEntryOrigin::Flatpak:
      return i18n::tr("launcher.origins.flatpak");
    case DesktopEntryOrigin::Snap:
      return i18n::tr("launcher.origins.snap");
    case DesktopEntryOrigin::Nix:
      return i18n::tr("launcher.origins.nix");
    case DesktopEntryOrigin::AppImage:
      return i18n::tr("launcher.origins.appimage");
    case DesktopEntryOrigin::Unknown:
      return {};
    }
    return {};
  }

  std::string_view originGlyph(DesktopEntryOrigin origin) {
    switch (origin) {
    case DesktopEntryOrigin::Flatpak:
    case DesktopEntryOrigin::Snap:
    case DesktopEntryOrigin::AppImage:
      return "package";
    case DesktopEntryOrigin::Unknown:
    case DesktopEntryOrigin::User:
    case DesktopEntryOrigin::System:
    case DesktopEntryOrigin::Nix:
      return {};
    }
    return {};
  }

  std::optional<std::size_t> primaryCategoryIndex(std::string_view categories) {
    const auto& indexByToken = desktopCategoryIndexByToken();
    std::optional<std::size_t> found;
    forEachSemicolonToken(categories, [&](std::string_view token) {
      if (const auto it = indexByToken.find(token); it != indexByToken.end()) {
        found = it->second;
        return false;
      }
      return true;
    });
    return found;
  }

} // namespace

AppProvider::AppProvider(ConfigService* config, CompositorPlatform* platform)
    : m_config(config), m_platform(platform) {}

std::string AppProvider::actionResultId(std::string_view desktopEntryPath, std::string_view desktopActionId) {
  constexpr std::string_view prefix = "desktop-action:";
  const std::string pathLength = std::to_string(desktopEntryPath.size());
  std::string result;
  result.reserve(prefix.size() + pathLength.size() + 2 + desktopEntryPath.size() + desktopActionId.size());
  result.append(prefix);
  result.append(pathLength);
  result.push_back(':');
  result.append(desktopEntryPath);
  result.push_back(':');
  result.append(desktopActionId);
  return result;
}

void AppProvider::initialize() { refreshEntriesIfNeeded(); }

void AppProvider::onLauncherOpened() { m_defaultAppsStale = true; }

std::string AppProvider::displayName() const { return i18n::tr("launcher.providers.applications.title"); }

std::vector<LauncherCategory> AppProvider::categories() const {
  refreshEntriesIfNeeded();

  std::array<bool, kAppCategories.size()> populated{};
  for (const auto& entry : m_entries) {
    if (const auto index = primaryCategoryIndex(entry.categories)) {
      populated[*index] = true;
    }
  }

  std::vector<LauncherCategory> result;
  for (std::size_t i = 0; i < kAppCategories.size(); ++i) {
    if (!populated[i]) {
      continue;
    }
    result.push_back({appCategoryLabel(kAppCategories[i].id), std::string(kAppCategories[i].glyph)});
  }
  return result;
}

void AppProvider::refreshEntriesIfNeeded() const {
  const auto version = desktopEntriesVersion();
  if (version == m_entriesVersion) {
    return;
  }

  m_entries = desktopEntries();
  m_entriesVersion = version;
}

std::vector<LauncherResult> AppProvider::query(std::string_view text) const {
  refreshEntriesIfNeeded();
  const std::string normalizedText = StringUtils::toLower(text);
  const std::string_view pattern = normalizedText;

  auto buildResult = [&](const DesktopEntry& entry, double s) {
    LauncherResult result;
    result.id = entry.path;
    result.desktopEntryPath = entry.path;
    result.title = entry.name;
    result.subtitle = entry.genericName.empty() ? entry.comment : entry.genericName;
    result.origin = originLabel(entry.origin);
    result.originGlyph = originGlyph(entry.origin);
    result.iconName = entry.icon.empty() ? std::string(kDefaultAppIcon) : entry.icon;
    result.glyphName = "app-window";
    if (const auto index = primaryCategoryIndex(entry.categories)) {
      result.category = appCategoryLabel(kAppCategories[*index].id);
    }
    result.score = s;
    return result;
  };

  auto buildActionResult = [&](const DesktopEntry& entry, const DesktopAction& action, double s) {
    LauncherResult result = buildResult(entry, s);
    result.id = actionResultId(entry.path, action.id);
    result.title = action.name;
    result.subtitle = entry.name;
    result.desktopActionId = action.id;
    return result;
  };

  std::vector<std::pair<double, std::pair<const DesktopEntry*, const DesktopAction*>>> scored;
  // Empty query: return all entries in alphabetical order (as stored)
  if (pattern.empty()) {
    std::vector<LauncherResult> results;
    results.reserve(m_entries.size());
    for (const auto& entry : m_entries) {
      results.push_back(buildResult(entry, 0));
    }
    return results;
  }

  if (m_defaultAppsStale) {
    m_defaultApps = default_apps::effectiveDefaults();
    m_defaultAppsStale = false;
  }
  for (const auto& entry : m_entries) {
    double s = scoreEntry(pattern, entry);
    if (FuzzyMatch::isMatch(s)) {
      if (std::ranges::contains(m_defaultApps, entry.id + ".desktop")) {
        s += kDefaultAppScore;
      }
      scored.emplace_back(s, std::make_pair(&entry, nullptr));
    }
  }

  // Equal scores keep one order across queries: by name, then by file.
  const auto cmp = [](const auto& a, const auto& b) {
    if (a.first != b.first) {
      return a.first > b.first;
    }
    const auto key = [](const auto& item) {
      const auto& [entry, action] = item.second;
      return std::tuple(action != nullptr ? std::string_view(action->nameLower) : std::string_view(entry->nameLower),
                        std::string_view(entry->path), action != nullptr);
    };
    return key(a) < key(b);
  };
  const std::size_t limit = std::min(scored.size(), kMaxSearchResults);
  std::partial_sort(scored.begin(), scored.begin() + static_cast<std::ptrdiff_t>(limit), scored.end(), cmp);

  std::vector<LauncherResult> results;
  results.reserve(limit);
  for (std::size_t i = 0; i < limit; ++i) {
    const auto& [s, pair] = scored[i];
    const auto& [entry, action] = pair;
    results.push_back(action ? buildActionResult(*entry, *action, s) : buildResult(*entry, s));
  }

  return results;
}

std::optional<LauncherResult> AppProvider::resultById(const std::string& id) const { return resultWithId(query({}), id); }

std::optional<std::string> AppProvider::openAppId(const LauncherResult& result) const {
  if (m_platform == nullptr || result.desktopEntryPath.empty() || !result.desktopActionId.empty()) {
    return std::nullopt;
  }
  for (const auto& run : app_identity::resolveRunningApps(m_platform->runningAppIds(), windowDesktopEntries())) {
    if (run.entry.path == result.desktopEntryPath) {
      return run.runningLower;
    }
  }
  return std::nullopt;
}

bool AppProvider::opensWindow(const LauncherResult& result) const {
  return !result.desktopEntryPath.empty() && !openAppId(result).has_value();
}

void AppProvider::selected(const LauncherResult& result) const {
  const auto entry = std::ranges::find(m_entries, result.desktopEntryPath, &DesktopEntry::path);
  launch_files::expect(entry != m_entries.end() && !openAppId(result) ? entry->id : std::string{});
}

bool AppProvider::activate(const LauncherResult& result) {
  refreshEntriesIfNeeded();

  // An app with a window open comes forward, as from the dock; its New Window action opens another.
  if (const auto appId = openAppId(result)) {
    m_platform->activateToplevelForAppId(*appId);
    return true;
  }

  for (const auto& entry : m_entries) {
    if (entry.path != result.desktopEntryPath) {
      continue;
    }

    const DesktopAction* chosen = nullptr;
    if (!result.desktopActionId.empty()) {
      for (const auto& action : entry.actions) {
        if (action.id == result.desktopActionId) {
          chosen = &action;
          break;
        }
      }
      if (chosen == nullptr || (chosen->exec.empty() && !entry.dbusActivatable)) {
        kLog.warn(
            "launcher activate: missing desktop action '{}' for '{}'", result.desktopActionId,
            entry.id.empty() ? entry.path : entry.id
        );
        return false;
      }
    }

    launchEntry(entry, chosen);
    return true;
  }
  kLog.warn("launcher activate: no desktop entry for '{}'", result.id);
  return false;
}

void AppProvider::launchEntry(const DesktopEntry& entry, const DesktopAction* chosen) {
  wl_surface* launchSurface = nullptr;
  wl_output* launchOutput = nullptr;
  if (m_platform != nullptr) {
    if (auto context = PanelManager::instance().popupParentContextForPanel("launcher"); context.has_value()) {
      launchSurface = WaylandSurface::wlOf(context->surface);
      launchOutput = m_platform->wayland().wlOutput(context->output);
    }

    if (launchOutput == nullptr) {
      if (wl_surface* pointerSurface = m_platform->lastPointerSurface(); pointerSurface != nullptr) {
        launchOutput = m_platform->outputForSurface(pointerSurface);
      }
    }
    if (launchOutput == nullptr) {
      launchOutput = m_platform->preferredInteractiveOutput();
    }
  }

  desktop_entry_launch::LaunchOptions launchOptions{
      .runAsSystemdService = m_config->config().shell.launchAppsAsSystemdServices,
      .dbusActivatable = entry.dbusActivatable,
      .dbusAppId = entry.id,
  };
  if (m_platform != nullptr) {
    m_platform->prepareAppLaunchOnOutput(launchOutput);
  }
  auto launch = [entry, action = chosen != nullptr ? std::optional<DesktopAction>(*chosen) : std::nullopt,
                 launchOptions](std::string token) mutable {
    launchOptions.activationToken = std::move(token);
    const bool launched = action.has_value()
        ? desktop_entry_launch::launchAction(*action, entry.id, entry.workingDir, entry.terminal, launchOptions)
        : desktop_entry_launch::launchEntry(entry, launchOptions);
    if (!launched) {
      kLog.warn("launcher activate: failed to launch '{}'", entry.id.empty() ? entry.path : entry.id);
    }
  };
  if (m_platform != nullptr && m_platform->hasXdgActivation()) {
    m_platform->requestActivationTokenAsync(launchSurface, desktopEntryAppId(entry.id), std::move(launch));
  } else {
    launch({});
  }
}
