#pragma once

#include "shell/window_menu/window_rule_choices.h"
#include "ui/controls/context_menu_popup.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class CompositorPlatform;
class ConfigService;
class IpcService;
class LayerSurface;
class Node;
class RenderContext;
class WindowRulesService;
struct PointerEvent;
struct wl_output;

// The menu of a window, where its title bar was right-clicked. The compositor sends "window-menu <id> <output> <x> <y>"
// for its own title bars and tabs, and for apps that draw theirs and ask for the menu.
class WindowMenu {
public:
  WindowMenu();
  ~WindowMenu();
  WindowMenu(const WindowMenu&) = delete;
  WindowMenu& operator=(const WindowMenu&) = delete;

  // `rules` is null without a session bus: the menu then has no "Always" rows.
  void initialize(CompositorPlatform& platform, ConfigService* config, RenderContext* renderContext);
  void setRules(WindowRulesService* rules) { m_rules = rules; }
  // Opens an app's rule in Settings, for what the menu has no row for.
  void setOpenRule(std::function<void(const std::string& appId)> open) { m_openRule = std::move(open); }
  void registerIpc(IpcService& ipc);

  bool show(const std::string& windowId, std::string_view output, std::int32_t x, std::int32_t y);
  void close();
  [[nodiscard]] bool onPointerEvent(const PointerEvent& event);

private:
  void openPopup();
  [[nodiscard]] std::vector<ContextMenuControlEntry> entries() const;
  void activate(std::int32_t id);
  [[nodiscard]] shell::window_menu::WindowNow windowNow() const;

  CompositorPlatform* m_platform = nullptr;
  ConfigService* m_config = nullptr;
  RenderContext* m_renderContext = nullptr;
  WindowRulesService* m_rules = nullptr;
  std::function<void(const std::string& appId)> m_openRule;

  std::string m_windowId;
  wl_output* m_output = nullptr;
  // A popup needs a mapped parent: one clear pixel at the click, which takes no input.
  std::unique_ptr<LayerSurface> m_anchor;
  std::unique_ptr<Node> m_anchorScene;
  std::unique_ptr<ContextMenuPopup> m_menu;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
