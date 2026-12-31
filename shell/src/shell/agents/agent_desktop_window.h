#pragma once

#include "agents/agent_desktop.h"
#include "core/signal.h"
#include "render/scene/input_dispatcher.h"
#include "render/scene/node.h"
#include "wayland/toplevel_surface.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>

class ConfigService;
class Flex;
class Image;
class RenderContext;
class ShellWaylandConnection;
struct PointerEvent;
struct wl_surface;

// An agent's own desktop in a window, while the user is in control of it and the agent waits. The pointer over the
// picture and every key go to that desktop; the bar below hands it back, as closing the window does. No capture shows
// it and no other agent sees it.
class AgentDesktopWindow {
public:
  struct Hooks {
    std::function<void()> handBack; // the user is done
    std::function<void()> lost;     // the desktop went away under the user
    std::function<void()> stop;
    std::function<std::string()> copied;   // the text the user copied last
    std::function<std::uint64_t()> copies; // another number after each copy
  };

  AgentDesktopWindow(
      ShellWaylandConnection& wayland, ConfigService& config, RenderContext& renderContext, std::string agent,
      std::string name, Hooks hooks
  );
  ~AgentDesktopWindow();
  AgentDesktopWindow(const AgentDesktopWindow&) = delete;
  AgentDesktopWindow& operator=(const AgentDesktopWindow&) = delete;

  // False when that desktop does not answer or no window opens.
  bool open(const std::string& display);
  void close();

  [[nodiscard]] const std::string& agent() const noexcept { return m_agent; }
  [[nodiscard]] AgentDesktop& desktop() noexcept { return m_desktop; }

  [[nodiscard]] bool onPointerEvent(const PointerEvent& event);
  // True when the key is this window's.
  [[nodiscard]] bool onKey(const wl_surface* surface, std::uint32_t key, bool pressed);
  void onModifiers();
  void onThemeChanged();
  void onGraphicsReset();

private:
  void prepareFrame(bool needsLayout);
  void build(float width, float height);
  void showPicture();
  void onState(const ToplevelState& state);
  void handBack();
  void lost();
  void endWith(std::function<void()> Hooks::* hook);
  void hidePointer(bool hidden);
  [[nodiscard]] bool pastes(std::uint32_t key) const;
  [[nodiscard]] bool overPicture(double x, double y) const;
  [[nodiscard]] float uiScale() const;

  ShellWaylandConnection& m_wayland;
  ConfigService& m_config;
  RenderContext& m_renderContext;
  std::string m_agent;
  std::string m_name;
  Hooks m_hooks;
  AgentDesktop m_desktop;

  std::unique_ptr<ToplevelSurface> m_surface;
  InputDispatcher m_dispatcher;
  std::unique_ptr<Node> m_scene;
  Flex* m_body = nullptr;
  Flex* m_header = nullptr;
  Flex* m_view = nullptr;
  Image* m_picture = nullptr;
  Signal<bool> m_activeChanged;
  bool m_active = false;
  bool m_maximized = false;
  bool m_rebuild = false;
  bool m_inside = false; // the pointer is on the window
  bool m_pressedBar = false;
  bool m_hidesPointer = false;
  std::optional<std::uint64_t> m_pasted; // the copy that a paste gave last
  int m_radius = 0;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
