#include "launcher/menu_provider.h"

#include "core/log.h"
#include "i18n/i18n.h"
#include "shell/bar/widgets/app_menu_source.h"
#include "shell/bar/widgets/dbus_menu_client.h"
#include "util/fuzzy_match.h"
#include "util/string_utils.h"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <utility>

namespace {

  constexpr Logger kLog("launcher-menu");
  constexpr std::size_t kMaxResults = 20;

  void collect(const DbusMenuNode& node, const std::string& path, std::vector<AppMenuCommand>& out) {
    for (const DbusMenuNode& child : node.children) {
      if (child.separator || !child.visible || !child.enabled || child.label.empty()) {
        continue;
      }
      if (!child.children.empty()) {
        collect(child, path.empty() ? child.label : path + " › " + child.label, out);
        continue;
      }
      // A menubar's top level holds only menus; an empty one has not loaded its items yet.
      if (path.empty()) {
        continue;
      }
      out.push_back({.id = child.id, .label = child.label, .path = path, .shortcut = child.shortcut});
    }
  }

} // namespace

std::vector<AppMenuCommand> flattenAppMenu(const DbusMenuNode& root) {
  std::vector<AppMenuCommand> commands;
  collect(root, {}, commands);
  return commands;
}

MenuProvider::MenuProvider(CompositorPlatform* platform, SessionBus* bus, const AppMenuRegistrar* registrar)
    : m_platform(platform), m_bus(bus), m_registrar(registrar) {}

MenuProvider::~MenuProvider() = default;

std::string MenuProvider::displayName() const { return i18n::tr("launcher.providers.menu.title"); }

void MenuProvider::onLauncherOpened() {
  if (m_platform == nullptr) {
    return;
  }
  // The launcher has not taken focus yet: this is the window the user came from.
  const std::optional<WindowAppMenu> address = focusedAppMenuAddress(*m_platform, m_registrar);
  if (appMenuKey(address, m_bus != nullptr).empty()) {
    return;
  }
  m_menu = openAppMenu(*address, *m_platform, m_bus, [this] {
    if (m_resultsChanged) {
      m_resultsChanged();
    }
  });
}

std::vector<LauncherResult> MenuProvider::query(std::string_view text) const {
  const std::string query = StringUtils::toLower(StringUtils::trim(text));
  if (query.empty()) {
    return {};
  }
  if (m_menu == nullptr || !m_menu->loaded()) {
    kLog.debug("0 menu commands for \"{}\": {}", Private{text}, m_menu == nullptr ? "no menu" : "not loaded");
    return {};
  }
  std::vector<std::pair<double, AppMenuCommand>> scored;
  for (AppMenuCommand& command : flattenAppMenu(m_menu->root())) {
    const double score = FuzzyMatch::score(query, StringUtils::toLower(command.label));
    if (FuzzyMatch::isMatch(score)) {
      scored.emplace_back(score, std::move(command));
    }
  }
  const std::size_t limit = std::min(scored.size(), kMaxResults);
  std::partial_sort(
      scored.begin(), scored.begin() + static_cast<std::ptrdiff_t>(limit), scored.end(),
      [](const auto& a, const auto& b) { return a.first > b.first; }
  );
  std::vector<LauncherResult> results;
  results.reserve(limit);
  for (std::size_t i = 0; i < limit; ++i) {
    const auto& [score, command] = scored[i];
    LauncherResult result;
    result.id = std::to_string(command.id);
    result.title = command.label;
    result.subtitle = command.shortcut.empty() ? command.path : command.path + " · " + command.shortcut;
    result.glyphName = "menu-2";
    result.score = score;
    results.push_back(std::move(result));
  }
  kLog.debug("{} menu commands for \"{}\"", results.size(), Private{text});
  return results;
}

// A closed launcher holds no menu: no subscription outlives it, and a failed load is tried again on the next open.
void MenuProvider::reset() { m_menu.reset(); }

bool MenuProvider::activate(const LauncherResult& result) {
  std::int32_t itemId = 0;
  const char* end = result.id.data() + result.id.size();
  if (m_menu == nullptr || std::from_chars(result.id.data(), end, itemId).ptr != end) {
    return false;
  }
  m_menu->activate(itemId);
  return true;
}
