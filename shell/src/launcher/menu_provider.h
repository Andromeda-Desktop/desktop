#pragma once

#include "launcher/launcher_provider.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class AppMenuSource;
struct DbusMenuNode;

// One menu command the launcher can run: a leaf that is visible and enabled.
struct AppMenuCommand {
  std::int32_t id = 0;
  std::string label;
  std::string path; // the menus above it, "Edit › Find"
  std::string shortcut;
};

// The commands of a menu tree, in menu order.
[[nodiscard]] std::vector<AppMenuCommand> flattenAppMenu(const DbusMenuNode& root);

// The focused app's own menu commands (macOS Help-menu search). The menu of the window focused when the launcher
// opens loads on each open and is dropped on close; queries match its cached commands, so typing makes no D-Bus call.
class MenuProvider : public LauncherProvider {
public:
  // The menu of the window focused now, or null when it has none; `onChanged` runs after each load.
  using OpenFocusedMenu = std::function<std::shared_ptr<AppMenuSource>(std::function<void()> onChanged)>;

  explicit MenuProvider(OpenFocusedMenu openFocusedMenu);
  ~MenuProvider() override;

  [[nodiscard]] std::string_view defaultPrefix() const override { return "menu"; }
  [[nodiscard]] std::string_view id() const override { return "Menu"; }
  [[nodiscard]] std::string displayName() const override;
  [[nodiscard]] std::string_view defaultGlyphName() const override { return "menu-2"; }
  [[nodiscard]] bool defaultIncludeInGlobalSearch() const override { return true; }
  void setResultsChangedCallback(std::function<void()> callback) override { m_resultsChanged = std::move(callback); }

  void onLauncherOpened() override;
  void reset() override;
  [[nodiscard]] std::vector<LauncherResult> query(std::string_view text) const override;
  bool activate(const LauncherResult& result) override;

private:
  OpenFocusedMenu m_openFocusedMenu;
  std::shared_ptr<AppMenuSource> m_menu;
  std::function<void()> m_resultsChanged;
};
