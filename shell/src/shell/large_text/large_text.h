#pragma once

#include "compositors/shell_wayland_connection.h"
#include "render/animation/animation_manager.h"
#include "system/accessibility_text.h"
#include "wayland/glass_surface.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

class Box;
class ConfigService;
class Label;
class LayerSurface;
class Node;
class RenderContext;
struct wl_output;

// Large text under the pointer: answers the compositor's large_text with the text at that point, shown in a card beside
// the pointer. It takes no input. While the setting is off it holds no surface and stays off the accessibility bus.
class LargeText {
public:
  LargeText(ShellWaylandConnection& wayland, ConfigService& config, RenderContext& context, AccessibilityBus& bus);
  ~LargeText();
  LargeText(const LargeText&) = delete;
  LargeText& operator=(const LargeText&) = delete;

  // The setting input.accessibility.large_text.
  void setEnabled(sdbus::IConnection& sessionBus, bool enabled);
  void show(const ShellWaylandConnection::LargeTextRequest& request);
  // The keys were let go.
  void end();
  // The setting input.cursor.size: a larger pointer pushes the card further out.
  void setPointerSize(std::string_view value);

private:
  void answer(const ShellWaylandConnection::LargeTextRequest& request, const PointedText& found);
  [[nodiscard]] bool showCard(const ShellWaylandConnection::LargeTextRequest& request, const std::string& text);
  void prepare();
  void destroyCard();

  ShellWaylandConnection& m_wayland;
  ConfigService& m_config;
  RenderContext& m_context;
  AccessibilityText m_reader;
  bool m_enabled = false;
  int m_pointerSize = 0;
  wl_output* m_output = nullptr;
  std::unique_ptr<Node> m_root;
  Box* m_card = nullptr;
  Label* m_label = nullptr;
  float m_padX = 0.0F;
  float m_padY = 0.0F;
  float m_radius = 0.0F;
  AnimationManager m_animations;
  std::unique_ptr<LayerSurface> m_surface;
  GlassSurface m_glass;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
