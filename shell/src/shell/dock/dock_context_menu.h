#pragma once


#include <functional>
#include <memory>
#include <vector>

class CompositorPlatform;
class ContextMenuPopup;
class Surface;
class ConfigService;
class RenderContext;
struct DesktopAction;
struct DesktopEntry;
struct DockConfig;
struct PointerEvent;
struct ToplevelInfo;
struct wl_output;
struct zwlr_foreign_toplevel_handle_v1;

namespace shell::dock {

  struct DockPopup {
    DockPopup();
    ~DockPopup();
    std::shared_ptr<int> lifetime = std::make_shared<int>(0);
    std::unique_ptr<ContextMenuPopup> menu;
    std::vector<zwlr_foreign_toplevel_handle_v1*> handles;
    std::vector<ToplevelInfo> windows;
  };

  struct DockMenuCallbacks {
    std::function<void(std::size_t windowIndex)> closeWindow;
    std::function<void(const DesktopAction&)> launchAction;
    std::function<void(bool pinned)> setEntryPinned;
    std::function<void()> closeMenu;
    std::function<void()> onFirstPresent;
  };

  struct DockTrashMenuCallbacks {
    std::function<void()> openTrash;
    std::function<void()> hideTrash;
    std::function<void()> closeMenu;
  };

  // Route a pointer event to an open popup; returns true if consumed.
  bool routePopupEvent(DockPopup& popup, const PointerEvent& event);

  [[nodiscard]] std::unique_ptr<DockPopup> createItemMenu(
      CompositorPlatform& platform, ConfigService& config, RenderContext& renderContext,
      Surface* parent, wl_output* output, const DockConfig& dockConfig,
      const DesktopEntry& entry, const std::vector<ToplevelInfo>& windows, const DockMenuCallbacks& callbacks
  );

  [[nodiscard]] std::unique_ptr<DockPopup> createTrashMenu(
      CompositorPlatform& platform, ConfigService& config, RenderContext& renderContext,
      Surface* parent, wl_output* output, const DockConfig& dockConfig,
      const DockTrashMenuCallbacks& callbacks
  );

} // namespace shell::dock
