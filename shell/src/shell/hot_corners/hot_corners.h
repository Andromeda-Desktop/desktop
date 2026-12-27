#pragma once

#include "core/timer_manager.h"
#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "wayland/layer_surface.h"
#include "wayland/wayland_seat.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

class SettingsControl;
class ConfigService;
class RenderContext;
class ShellWaylandConnection;
struct wl_output;

class HotCorners {
public:
  struct Hooks {
    std::function<void(const std::string& command)> runCommand;
    std::function<void(const std::string& action, wl_output* output)> triggerAction;
    std::function<LayerShellLayer(wl_output* output)> layerForOutput;
  };

  explicit HotCorners(Hooks hooks);
  ~HotCorners();

  HotCorners(const HotCorners&) = delete;
  HotCorners& operator=(const HotCorners&) = delete;

  void initialize(ShellWaylandConnection& wayland, ConfigService* config, RenderContext* renderContext);
  void onOutputChange();
  void onConfigReload();
  bool onPointerEvent(const PointerEvent& event);

private:
  struct Corner {
    std::unique_ptr<LayerSurface> surface;
    std::unique_ptr<Node> sceneRoot;
    InputDispatcher inputDispatcher;
    Timer triggerTimer;
  };

  struct OutputInstance {
    wl_output* output = nullptr;
    Corner topLeft;
    Corner topRight;
    Corner bottomLeft;
    Corner bottomRight;
  };

  void ensureSurfaces();
  void destroySurfaces();
  void buildCorner(Corner& corner, int position, wl_output* output);
  void armCorner(Corner& corner, int position, wl_output* output);
  void disarmCorner(Corner& corner);
  void triggerAction(const std::string& action, const std::string& command, wl_output* output);
  // On Andromeda the compositor detects corners, so these surfaces stay down there.
  [[nodiscard]] bool active() const;
  // Moves corners configured here to the compositor's hot corners once, when the compositor has none of its own.
  void migrateToCompositor();

  Hooks m_hooks;
  ShellWaylandConnection* m_wayland = nullptr;
  ConfigService* m_config = nullptr;
  RenderContext* m_renderContext = nullptr;
  bool m_lastEnabled = false;
  std::unique_ptr<SettingsControl> m_migration;
  bool m_migrated = false;

  std::vector<std::unique_ptr<OutputInstance>> m_instances;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
