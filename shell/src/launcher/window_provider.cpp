#include "launcher/window_provider.h"

#include "compositors/compositor_platform.h"
#include "i18n/i18n.h"
#include "app_catalog/app_identity.h"
#include "app_catalog/desktop_entry.h"
#include "app_catalog/internal_app_metadata.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <format>
#include <functional>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

  constexpr std::size_t kMaxResults = 50;
  constexpr std::string_view kWorkspace = "workspace:";

  [[nodiscard]] std::vector<WorkspaceWindowAssignment> collectWindows(const CompositorPlatform* platform) {
    if (platform == nullptr) {
      return {};
    }

    // No output filter: surface windows from every monitor/workspace.
    auto assignments = platform->workspaceWindowAssignments();
    std::unordered_set<std::string> windowIds;
    for (const auto& assignment : assignments) {
      windowIds.insert(assignment.windowId);
    }
    const auto addToplevels = [&](const std::vector<ToplevelInfo>& windows) {
      for (const auto& window : windows) {
        if (!window.minimizeState.has_value()) {
          continue;
        }
        const auto id = window.handle != nullptr
            ? toplevel_identity::wlr(reinterpret_cast<std::uintptr_t>(window.handle))
            : window.identifier;
        if (id.empty() || !windowIds.insert(id).second) {
          continue;
        }
        assignments.push_back(
            WorkspaceWindowAssignment{
                .windowId = id,
                .appId = window.appId,
                .title = window.title,
                .minimizeState = window.minimizeState,
            }
        );
      }
    };
    for (const auto& appId : platform->runningAppIds()) {
      const auto lower = StringUtils::toLower(appId);
      addToplevels(platform->enrichedWindowsForApp(lower, lower));
    }
    addToplevels(platform->enrichedWindowsWithoutAppId());
    std::erase_if(assignments, [](const auto& window) { return window.windowId.empty(); });
    return assignments;
  }

  bool wordStart(std::string_view text, std::string_view word) {
    const auto at = text.find(word);
    return at != std::string_view::npos && (at == 0 || std::isalnum(static_cast<unsigned char>(text[at - 1])) == 0);
  }

  // Between an app's own name (3000 up) and settings rows (1600 down), see launcher::windowResults.
  std::optional<double> scoreWindow(std::string_view query, const launcher::WindowRow& row) {
    const std::string title = StringUtils::foldForSearch(row.title);
    const std::string app = StringUtils::foldForSearch(row.app + ' ' + row.appId);
    if (title == query) {
      return 2100.0;
    }
    if (title.starts_with(query)) {
      return 1750.0;
    }
    if (wordStart(title, query)) {
      return 1700.0;
    }
    bool inTitle = true;
    for (const auto part : std::views::split(query, ' ')) {
      const std::string_view word(part);
      const bool here = title.contains(word);
      if (!here && !app.contains(word)) {
        return std::nullopt;
      }
      inTitle = inTitle && here;
    }
    return inTitle ? 1650.0 : 1350.0;
  }

} // namespace

std::string launcher::workspaceTitle(const WindowWorkspace& workspace, bool withOutput) {
  std::string title =
      !workspace.name.empty() ? workspace.name : i18n::tr("launcher.actions.workspace", "index", workspace.position);
  return withOutput && !workspace.output.empty() ? title + " · " + workspace.output : title;
}

std::vector<LauncherResult>
launcher::windowResults(const std::vector<WindowRow>& rows, std::string_view text, bool mainSearch) {
  const std::string query = StringUtils::foldForSearch(StringUtils::trim(text));
  std::vector<LauncherResult> results;
  for (const WindowRow& row : rows) {
    if (const auto* own = mainSearch ? internal_apps::appDefinitionForAppId(row.appId) : nullptr;
        own != nullptr && row.title == own->windowTitle) {
      continue;
    }
    const auto score = query.empty() ? std::optional(0.0) : scoreWindow(query, row);
    if (!score.has_value()) {
      continue;
    }
    LauncherResult result{.id = row.id, .title = row.title.empty() ? row.app : row.title, .glyphName = "app-window",
                          .score = *score};
    for (const std::string& part :
         {row.app, row.workspace, row.minimized ? i18n::tr("common.minimized") : std::string{}}) {
      if (!part.empty() && part != result.title) {
        result.subtitle += (result.subtitle.empty() ? "" : " · ") + part;
      }
    }
    results.push_back(std::move(result));
  }
  std::ranges::stable_sort(results, {}, [](const LauncherResult& r) { return StringUtils::toLower(r.title); });
  std::ranges::stable_sort(results, std::ranges::greater{}, &LauncherResult::score);
  if (results.size() > kMaxResults) {
    results.resize(kMaxResults);
  }
  return results;
}

WindowProvider::WindowProvider(CompositorPlatform* platform) : m_platform(platform) {}

std::string WindowProvider::displayName() const { return i18n::tr("launcher.providers.window.title"); }

const WindowProvider::App& WindowProvider::appFor(const std::string& appId) const {
  const auto [it, inserted] = m_apps.try_emplace(appId, App{.name = appId, .icon = appId, .iconPath = {}});
  if (!inserted || appId.empty()) {
    return it->second;
  }
  // A Wayland app id ("dev.zed.Zed") is rarely an icon theme name: the desktop entry has the icon and the name.
  if (const auto entry = app_identity::findDesktopEntry(appId, windowDesktopEntries())) {
    it->second.name = entry->name;
    if (!entry->icon.empty()) {
      it->second.icon = entry->icon;
    }
  }
  if (const auto internal = internal_apps::metadataForAppId(appId);
      internal.has_value() && !internal->iconPath.empty()) {
    it->second.iconPath = internal->iconPath;
  }
  return it->second;
}

std::vector<LauncherResult> WindowProvider::search(std::string_view text, bool mainSearch) const {
  std::vector<launcher::WindowRow> rows;
  for (auto& window : collectWindows(m_platform)) {
    const auto places = m_platform->workspacesForWindow(window.windowId);
    const auto place = std::ranges::find(places, true, &WindowWorkspace::current);
    rows.push_back({
        .id = std::move(window.windowId),
        .title = std::move(window.title),
        .app = appFor(window.appId).name,
        .appId = window.appId,
        .workspace = place != places.end() ? launcher::workspaceTitle(*place, false) : std::string{},
        .minimized = window.minimizeState.has_value() && window.minimizeState->minimized,
    });
  }
  auto results = launcher::windowResults(rows, text, mainSearch);
  for (LauncherResult& result : results) {
    const App& app = appFor(std::ranges::find(rows, result.id, &launcher::WindowRow::id)->appId);
    result.iconName = app.icon;
    result.iconPath = app.iconPath;
    result.appName = app.name;
  }
  return results;
}

bool WindowProvider::activate(const LauncherResult& result) {
  if (m_platform == nullptr || result.id.empty()) {
    return false;
  }
  if (!result.providerId.empty() && result.providerId != id()) {
    return false;
  }

  m_platform->focusCompositorWindow(result.id);
  return true;
}

std::vector<LauncherAction> WindowProvider::actions(const LauncherResult& result) const {
  std::vector<LauncherAction> out{
      {.id = "open", .title = i18n::tr("launcher.actions.switch-to"), .glyph = "arrow-right"},
      {.id = "close", .title = i18n::tr("launcher.actions.close-window"), .glyph = "x", .key = LauncherActionKey::Delete},
  };
  const auto state = m_platform != nullptr ? m_platform->windowMinimizeState(result.id) : std::nullopt;
  if (state.has_value() && state->minimizable && !state->minimized) {
    out.push_back({.id = "minimize", .title = i18n::tr("launcher.actions.minimize"), .glyph = "minus"});
  }
  if (m_platform != nullptr) {
    LauncherAction move{.id = "move", .title = i18n::tr("launcher.actions.move-to-workspace"), .glyph = "layout-board"};
    const auto places = m_platform->workspacesForWindow(result.id);
    const bool outputs = std::ranges::adjacent_find(places, {}, &WindowWorkspace::output) != places.end()
        && std::ranges::any_of(places, [&](const auto& place) { return place.output != places.front().output; });
    for (const WindowWorkspace& place : places) {
      move.children.push_back({.id = std::format("{}{}/{}", kWorkspace, place.position, place.output),
                               .title = launcher::workspaceTitle(place, outputs), .checked = place.current});
    }
    if (move.children.size() > 1) {
      out.push_back(std::move(move));
    }
  }
  out.push_back({.id = "float", .title = i18n::tr("launcher.actions.float-or-tile"), .glyph = "picture-in-picture"});
  out.push_back({.id = "force-close", .title = i18n::tr("launcher.actions.force-close"), .glyph = "alert-triangle",
                 .danger = true, .askAgain = true});
  return out;
}

LauncherActionOutcome WindowProvider::runAction(const LauncherResult& result, std::string_view actionId) {
  using Command = CompositorPlatform::WindowCommand;
  if (m_platform == nullptr) {
    return LauncherActionOutcome::Ignored;
  }
  if (actionId.starts_with(kWorkspace)) {
    for (const WindowWorkspace& place : m_platform->workspacesForWindow(result.id)) {
      if (actionId.substr(kWorkspace.size()) == std::format("{}/{}", place.position, place.output)) {
        return m_platform->moveWindowToWorkspace(result.id, place) ? refreshSoon() : LauncherActionOutcome::Ignored;
      }
    }
    return LauncherActionOutcome::Ignored;
  }
  std::optional<Command> command;
  if (actionId == "close") {
    command = Command::Close;
  } else if (actionId == "minimize") {
    command = Command::Minimize;
  } else if (actionId == "float") {
    command = Command::ToggleFloating;
  } else if (actionId == "force-close") {
    command = Command::Kill;
  }
  if (!command.has_value() || !m_platform->commandWindow(result.id, *command)) {
    return LauncherActionOutcome::Ignored;
  }
  return refreshSoon();
}

// The launcher stays: closing several windows in a row is the point. The window leaves the list, or shows its new place,
// once the compositor has said so; an app that asks to save keeps it.
LauncherActionOutcome WindowProvider::refreshSoon() {
  m_afterChange.start(std::chrono::milliseconds(250), [this] {
    if (m_onResultsChanged) {
      m_onResultsChanged();
    }
  });
  return LauncherActionOutcome::Stay;
}
