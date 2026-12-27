#pragma once

#include "core/signal.h"
#include "render/animation/animation_manager.h"
#include "render/scene/input_dispatcher.h"
#include "system/icon_resolver.h"
#include "ui/controls/lens_track.h"
#include "ui/popup_chrome.h"
#include "ui/popup_parent.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class CompositorPlatform;
class ConfigService;
class Node;
class PopupSurface;
class RenderContext;
struct PointerEvent;
struct wl_output;
struct zwlr_layer_surface_v1;

// The apps behind a dock's "+N": a card with an icon of 40 and a name each, over or under the button. A press outside
// closes it.
class DockMorePopup {
public:
  struct App {
    ResolvedIcon icon;
    std::string name;
    bool active = false;
    bool open = false;
    // On a workspace that shows now.
    bool here = true;
    std::size_t unread = 0;
  };
  struct Request {
    zwlr_layer_surface_v1* parent = nullptr;
    wl_output* output = nullptr;
    PopupAnchorRect anchor;
    std::string barPosition;
    float contentScale = 1.0F;
    std::vector<App> apps = {};
    // An app was pressed, with the right button for its menu; the card is closing by then.
    std::function<void(std::size_t index, bool menu)> onPress = {};
  };

  DockMorePopup(CompositorPlatform& platform, ConfigService& config, RenderContext& renderContext);
  ~DockMorePopup();
  DockMorePopup(const DockMorePopup&) = delete;
  DockMorePopup& operator=(const DockMorePopup&) = delete;

  void open(Request request);
  void close();
  [[nodiscard]] bool isOpen() const noexcept { return m_surface != nullptr && !m_closing; }
  bool onPointerEvent(const PointerEvent& event);

private:
  void closeNow();
  void build();
  void driveShown(bool shown);
  void applyTransform();
  void defer(std::function<void()> fn);

  CompositorPlatform& m_platform;
  ConfigService& m_config;
  RenderContext& m_renderContext;
  std::unique_ptr<PopupSurface> m_surface;
  std::unique_ptr<Node> m_sceneRoot;
  Signal<>::ScopedConnection m_glassConn;
  popup_chrome::Geometry m_chrome;
  popup_chrome::CardGlass m_cardGlass;
  InputDispatcher m_input;
  AnimationManager m_animations;
  AnimationManager::Id m_scaleAnim = 0;
  AnimationManager::Id m_opacityAnim = 0;
  LensTrack m_lens;
  Request m_request;
  std::size_t m_columns = 1;
  float m_scale = 1.0F;
  float m_opacity = 1.0F;
  bool m_closing = false;
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
