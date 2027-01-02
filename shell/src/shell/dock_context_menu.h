#pragma once

#include "ui/popup_parent.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class CompositorPlatform;
class ContextMenuPopup;
class Surface;
class ConfigService;
class RenderContext;
struct DesktopAction;
struct DesktopEntry;
struct DockSettings;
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
    // The graphics card rows, on a computer with two: whether the app always uses the fast one (empty hides them).
    std::optional<bool> alwaysFastGraphics;
    std::function<void()> openOnFastGraphics;
    std::function<void(bool fast)> setAlwaysFastGraphics;
    // The connected phone that can go on with what the app shows; empty hides the row.
    std::string phone;
    std::function<void()> continueOnPhone;
    std::function<void()> closeMenu;
    std::function<void()> onFirstPresent;
  };

  // The dock's own menu: Dock Settings, and the Trash entries when openTrash is set.
  struct DockOwnMenuCallbacks {
    std::function<void()> openTrash;
    std::function<void()> hideTrash;
    std::function<void()> openSettings;
    std::function<void()> closeMenu;
  };

  // What a menu clears: its icon as drawn, across the whole dock at screen edge `edge`.
  struct DockMenuPlace {
    PopupAnchorRect anchor;
    std::string_view edge;
  };

  // Route a pointer event to an open popup; returns true if consumed.
  bool routePopupEvent(DockPopup& popup, const PointerEvent& event);

  [[nodiscard]] std::unique_ptr<DockPopup> createItemMenu(
      CompositorPlatform& platform, ConfigService& config, RenderContext& renderContext,
      Surface* parent, wl_output* output, const DockMenuPlace& place, const DockSettings& dockConfig,
      const DesktopEntry& entry, const std::vector<ToplevelInfo>& windows, const DockMenuCallbacks& callbacks
  );

  [[nodiscard]] std::unique_ptr<DockPopup> createDockMenu(
      CompositorPlatform& platform, ConfigService& config, RenderContext& renderContext,
      Surface* parent, wl_output* output, const DockMenuPlace& place, const DockOwnMenuCallbacks& callbacks
  );

} // namespace shell::dock
