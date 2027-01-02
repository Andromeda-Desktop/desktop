#include "shell/chrome_windows.h"
#include "shell/dock/dock.h"

#include "bar/bar_settings.h"
#include "compositors/compositor_platform.h"
#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "config/chrome_hiding_option.h"
#include "config/look_settings.h"
#include "config/output_selector.h"
#include "config/shadow_settings.h"
#include "system/app_launch_settings.h"
#include "core/deferred_call.h"
#include "core/files/directory_watcher.h"
#include "core/log.h"
#include "dock/dock_in_panel.h"
#include "dock/dock_settings.h"
#include "ipc/ipc_service.h"
#include "i18n/i18n.h"
#include "notification/notifications.h"
#include "render/animation/motion_service.h"
#include "render/scene/node.h"
#include "shell/chrome_motion.h"
#include "dbus/desktop_file_ops.h"
#include "dbus/link/link_service.h"
#include "phone/phone_state.h"
#include "system/app_handoff.h"
#include "shell/dock_context_menu.h"
#include "dock/dock_drop.h"
#include "render/scene/input_area.h"
#include "dock/dock_geometry.h"
#include "shell/dock/dock_instance.h"
#include "shell/dock/dock_items.h"
#include "shell/chrome_edges.h"
#include "dock/dock_model.h"
#include "shell/dock/dock_preview.h"
#include "system/pinned_apps.h"
#include "net/uri.h"
#include "shell/focus/pressables.h"
#include "shell/panel/panel_manager.h"
#include "shell/tooltip/tooltip_manager.h"
#include "app_catalog/app_identity.h"
#include "app_catalog/desktop_entry.h"
#include "system/desktop_entry_launch.h"
#include "system/launch_files.h"
#include "ui/app_icon_colorization.h"
#include "ui/style.h"
#include "util/string_utils.h"
#include "wayland/drag_and_drop.h"
#include "wayland/dsk_surface_client.h"
#include "wayland/layer_surface.h"
#include "wayland/surface.h"
#include "compositors/wayland_toplevels.h"
#include "util/file_utils.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <format>
#include <optional>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <wayland-client-core.h>

#include "shelf/shelf_store.h"

using shell::chromeAnimateArrival;
using shell::chromeAnimateExit;
using shell::ChromeArrivalPlan;
using shell::chromeArrivalPlan;
using shell::ChromeEdge;
using shell::chromeEdgeOffset;
using shell::ChromeRetirePlan;
using shell::chromeRetirePlan;
using shell::ChromeRole;
using shell::chromeSetStartPose;
using shell::ChromeTransition;

namespace {

  constexpr Logger kLog("dock");
  // Time to cross from a dock icon to its preview card before the card closes.
  constexpr auto kPreviewCloseGrace = std::chrono::milliseconds(150);
  // The same with a drag in hand, which moves slower (R6).
  constexpr auto kDragCloseGrace = std::chrono::milliseconds(300);

  void assertDockInitialized(
      [[maybe_unused]] const CompositorPlatform* platform, [[maybe_unused]] const ConfigService* config,
      [[maybe_unused]] const RenderContext* renderContext
  ) {
    assert(platform != nullptr);
    assert(config != nullptr);
    assert(renderContext != nullptr);
  }

  void assertDockCoreInitialized(
      [[maybe_unused]] const CompositorPlatform* platform, [[maybe_unused]] const ConfigService* config
  ) {
    assert(platform != nullptr);
    assert(config != nullptr);
  }

  // Runs `launch` with the dock's launch options once the activation token arrives.
  void launchWithDockToken(
      const CompositorPlatform& platform, const ConfigService& config, const DesktopEntry& entry,
      std::function<void(desktop_entry_launch::LaunchOptions)> launch
  ) {
    desktop_entry_launch::LaunchOptions options{
        .runAsSystemdService = launchAppsAsSystemdServices(config.config()),
        .dbusActivatable = entry.dbusActivatable,
        .dbusAppId = entry.id,
    };
    if (!platform.hasXdgActivation()) {
      launch(std::move(options));
      return;
    }
    // No layer-shell surface — binding it can misplace first launches on Hyprland.
    platform.requestActivationTokenAsync(
        nullptr, entry.id,
        [options = std::move(options), launch = std::move(launch)](std::string token) mutable {
          options.activationToken = std::move(token);
          launch(std::move(options));
        }
    );
  }

  // File drags over the dock reveal and magnify it like the pointer; a drop on an app that takes files opens them.
  void attachDropTarget(
      CompositorPlatform& platform, ConfigService& config, shell::dock::DockInstance& instance,
      std::function<void(const std::vector<std::filesystem::path>&, DropTarget::Done)> trashPaths,
      std::function<void(const DragPoint*)> over
  ) {
    DragAndDrop* dnd = platform.wayland().dragAndDrop();
    if (dnd == nullptr || instance.surface == nullptr) {
      return;
    }
    shell::dock::DockInstance* inst = &instance;
    const auto accepting = [inst](float x, float y) -> std::optional<std::size_t> {
      const auto index = shell::dock::itemAt(*inst, x, y);
      if (index.has_value() && *index < inst->snapshot.items.size()
          && shell::dock::takesFiles(inst->snapshot.items[*index].entry)) {
        return index;
      }
      return std::nullopt;
    };
    // An auto-hidden dock keeps an edge strip for input: a drag there shows it, as the pointer does.
    const auto reveal = [inst](const std::vector<std::string>&) {
      if (!shell::chromeReservesEdge(inst->config.hide) && !inst->visibility.aside() && inst->sceneRoot != nullptr
          && inst->surface != nullptr) {
        shell::dock::animateDockHide(*inst, true);
        // The full surface takes the drag, as on a pointer enter: the strip alone would lose it on the way up.
        inst->surface->setInputRegion(
            {InputRect{0, 0, static_cast<int>(inst->surface->width()), static_cast<int>(inst->surface->height())}});
        inst->surface->requestRedraw();
        kLog.debug("dock shown for a drag");
      }
      return true;
    };
    const auto settle = [inst, &platform, &config] {
      inst->hoverPointerValid = false;
      shell::dock::clearHoverZoom(*inst, inst->snapshot);
      // A pointer still on the dock after the drop gets its enter from the compositor, which shows the dock again.
      if (!shell::chromeReservesEdge(inst->config.hide)
          && !shell::dock::dockShouldShow(*inst, platform, shadowSettings(config.config()), false)) {
        inst->shown = false;
        shell::dock::startHideFadeOut(*inst);
        kLog.debug("dock hides after a drag");
      }
    };
    const auto onShelf = [inst](float x, float y) {
      if (!inst->shelf || !inst->shelf->canReceive()) return false;
      const auto i = shell::dock::itemAt(*inst, x, y);
      return i && *i < inst->snapshot.items.size() && inst->snapshot.items[*i].stack == shell::dock::Stack::Held;
    };
    if (inst->shelf) {
      auto receiver = inst->shelf->receiver(onShelf);
      receiver.released = settle;
      dnd->setReceiver(instance.surface->wlSurface(), std::move(receiver));
    }
    dnd->setTarget(instance.surface->wlSurface(), {
        .enter = reveal,
        .motion = [inst, accepting, onShelf](float x, float y) -> std::uint32_t {
          if (shell::dock::syncHoverPointerFromScene(*inst, inst->config, x, y) && inst->surface != nullptr) {
            inst->surface->requestFrameTick();
            inst->surface->requestRedraw();
          }
          if (shell::dock::onTrash(*inst, x, y)) {
            return DragAndDrop::Move;
          }
          return onShelf(x, y) || accepting(x, y).has_value() ? DragAndDrop::Copy : DragAndDrop::None;
        },
        .leave = settle,
        .drop =
            [&platform, &config, inst, accepting, settle, trashPaths = std::move(trashPaths)](
                float x, float y, std::uint32_t, const std::string&, std::string data, DropTarget::Done done
            ) {
              settle();
              if (shell::dock::onTrash(*inst, x, y)) {
                if (const auto paths = uri::localPaths(data); !paths.empty()) {
                  if (done.take()) trashPaths(paths, std::move(done));
                } else {
                  done(false);
                }
                return;
              }
              const auto index = accepting(x, y);
              if (!index.has_value()) {
                done(false);
                return;
              }
              const DesktopEntry entry = inst->snapshot.items[*index].entry;
              kLog.debug("dock drop on {}", entry.id);
              const auto lines = shell::dock::execLines(entry.exec, data);
              if (lines.empty()) {
                done(false);
                return;
              }
              // Through desktop_entry_launch, so the systemd-service and custom-command options apply as on a click.
              launchWithDockToken(platform, config, entry, [entry, lines, done = std::move(done)](auto options) {
                if (!done.take()) return;
                const auto accepted = shell::dock::launchDropExecs(entry, lines, std::move(options));
                done(accepted == lines.size());
                kLog.debug("dock queued {} of {} launches with {}", accepted, lines.size(), entry.id);
              });
            },
        .over = std::move(over),
    });
  }

  template <typename T> void appendOptionalStackPart(std::string& out, const std::optional<T>& value) {
    out += value.has_value() ? std::format("{}", *value) : "-";
    out.push_back('\x1F');
  }

  std::vector<std::string> barLayerStackSignature(const Config& config) {
    std::vector<std::string> signature;
    signature.reserve(bars(config).size());

    for (const auto& bar : bars(config)) {
      std::string item = std::format(
          "{}\x1F{}\x1F{}\x1F{}\x1F{}\x1F{}\x1F{}\x1F{}", bar.name, bar.position, bar.enabled,
          shell::chromeReservesEdge(bar.hide), bar.thickness, bar.marginEnds, bar.marginEdge, bar.shadow
      );

      item.push_back('\x1e');
      for (const auto& override : bar.monitorOverrides) {
        item += override.match;
        item.push_back('\x1F');
        appendOptionalStackPart(item, override.enabled);
        appendOptionalStackPart(
            item,
            override.hide.has_value() ? std::optional<bool>(shell::chromeReservesEdge(*override.hide)) : std::nullopt
        );
        appendOptionalStackPart(item, override.thickness);
        appendOptionalStackPart(item, override.marginEnds);
        appendOptionalStackPart(item, override.marginEdge);
        appendOptionalStackPart(item, override.shadow);
        item.push_back('\x1e');
      }

      signature.push_back(std::move(item));
    }

    return signature;
  }

  [[nodiscard]] bool canActivateWindow(const ToplevelInfo& window) {
    return window.handle != nullptr || !window.identifier.empty();
  }

  std::string activeWorkspaceId(const CompositorPlatform& platform, wl_output* output) {
    for (const auto& workspace : platform.workspaces(output)) {
      if (workspace.active) return workspace.id;
    }
    return {};
  }

  [[nodiscard]] bool matchesActiveWindow(
      const ToplevelInfo& window, const ActiveToplevel& active, std::string_view focusedCompositorWindowId,
      const std::vector<ToplevelInfo>& windows
  ) {
    if (active.handle != nullptr && window.handle == active.handle) {
      return true;
    }

    // Exact-identity ext toplevels have no wlr handle; match them by the compositor's focused
    // window id, since `active.identifier` is an appId+title synthetic key for wlr toplevels.
    if (window.exactIdentity
        && !window.identifier.empty()
        && !focusedCompositorWindowId.empty()
        && window.identifier == focusedCompositorWindowId) {
      return true;
    }

    if (active.identifier.empty() || window.identifier.empty() || active.identifier != window.identifier) {
      return false;
    }

    int count = 0;
    for (const auto& w : windows) {
      if (w.identifier == active.identifier && ++count > 1) {
        return false;
      }
    }
    return true;
  }

  const ToplevelInfo* nextActivatableWindow(
      const std::vector<ToplevelInfo>& windows, const std::optional<ActiveToplevel>& active,
      std::string_view focusedCompositorWindowId, std::string_view preferredIdentifier,
      zwlr_foreign_toplevel_handle_v1* preferredHandle
  ) {
    if (windows.empty()) {
      return nullptr;
    }

    if (active.has_value()) {
      for (std::size_t i = 0; i < windows.size(); ++i) {
        if (!matchesActiveWindow(windows[i], *active, focusedCompositorWindowId, windows)) {
          continue;
        }
        for (std::size_t offset = 1; offset <= windows.size(); ++offset) {
          const auto& candidate = windows[(i + offset) % windows.size()];
          if (canActivateWindow(candidate)) {
            return &candidate;
          }
        }
        return nullptr;
      }
    }

    // The app's last active window by handle. preferredIdentifier can be a compositor window id
    // (Hyprland), which matches no wlr window.
    if (preferredHandle != nullptr) {
      for (const auto& window : windows) {
        if (window.handle == preferredHandle && canActivateWindow(window)) {
          return &window;
        }
      }
    }

    if (!preferredIdentifier.empty()) {
      for (const auto& window : windows) {
        if (window.identifier == preferredIdentifier && canActivateWindow(window)) {
          return &window;
        }
      }
    }

    for (const auto& window : windows) {
      if (canActivateWindow(window)) {
        return &window;
      }
    }
    return nullptr;
  }

  [[nodiscard]] const DockMonitorOverride*
  matchingDockMonitorOverride(const DockSettings& cfg, const WaylandOutput& output) {
    const auto it = std::ranges::find_if(cfg.monitorOverrides, [&output](const DockMonitorOverride& override) {
      return outputMatchesSelector(override.match, output);
    });
    return it != cfg.monitorOverrides.end() ? &*it : nullptr;
  }

  [[nodiscard]] bool dockMayBeEnabled(const DockSettings& cfg) {
    return cfg.enabled || std::ranges::any_of(cfg.monitorOverrides, [](const DockMonitorOverride& override) {
             return override.enabled.value_or(false);
           });
  }

  [[nodiscard]] std::vector<std::string> dockPinnedOverridePath(const shell::dock::DockInstance& instance) {
    if (instance.pinnedOverridden && !instance.monitorOverrideTable.empty()) {
      return {"dock", "monitor", instance.monitorOverrideTable, "pinned"};
    }
    return {"dock", "pinned"};
  }

  [[nodiscard]] std::vector<std::string> dockPinnedAt(const DockSettings& cfg, const std::vector<std::string>& path) {
    if (path.size() == 4) {
      for (const DockMonitorOverride& override : cfg.monitorOverrides) {
        if (override.tableName == path[2] && override.pinned.has_value()) {
          return *override.pinned;
        }
      }
    }
    return cfg.pinned;
  }

  // The icon of `area` as drawn, not its cell: a magnified icon reaches past the cell toward the screen.
  [[nodiscard]] PopupAnchorRect iconRect(const InputArea& area) {
    const auto px = [](float value) { return static_cast<std::int32_t>(std::lround(value)); };
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(&area, x, y);
    const TooltipAnchorInsets inset = area.tooltipAnchorInsets();
    return {
        .x = px(x + inset.left),
        .y = px(y + inset.top),
        .width = px(area.width() - inset.left - inset.right),
        .height = px(area.height() - inset.top - inset.bottom),
    };
  }

  // Along the dock the menu centres on its icon; across, it clears the dock and an icon that reaches out of it.
  [[nodiscard]] shell::dock::DockMenuPlace menuPlace(const shell::dock::DockInstance& instance, const InputArea* area) {
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(instance.panel, x, y);
    const auto panelX = static_cast<std::int32_t>(std::lround(x));
    const auto panelY = static_cast<std::int32_t>(std::lround(y));
    const auto panelW = static_cast<std::int32_t>(std::lround(instance.panel->width()));
    const auto panelH = static_cast<std::int32_t>(std::lround(instance.panel->height()));
    PopupAnchorRect rect{.x = panelX, .y = panelY, .width = panelW, .height = panelH};
    if (area != nullptr) {
      rect = iconRect(*area);
      const auto cover = [](std::int32_t& start, std::int32_t& extent, std::int32_t from, std::int32_t size) {
        const std::int32_t end = std::max(start + extent, from + size);
        start = std::min(start, from);
        extent = end - start;
      };
      if (instance.config.position == DockEdge::Left || instance.config.position == DockEdge::Right) {
        cover(rect.x, rect.width, panelX, panelW);
      } else {
        cover(rect.y, rect.height, panelY, panelH);
      }
    }
    return {.anchor = rect, .edge = shell::dock::dockEdgeKey(instance.config.position)};
  }

} // namespace

// ── Lifecycle ─────────────────────────────────────────────────────────────────

Dock::Dock() : m_transition(transitionHooks()) {}
Dock::~Dock() { cancelLaunches(); }

void Dock::cancelLaunches() {
  m_launchFocus.cancel();
  for (const auto& launch : m_launches) launch.attempt->retired = true;
  m_launches.clear();
  m_launchTimer.stop();
}

bool Dock::initialize(
    CompositorPlatform& platform, ConfigService* config, RenderContext* renderContext,
    const NotificationManager* notifications
) {
  m_platform = &platform;
  m_config = config;
  m_renderContext = renderContext;
  m_notifications = notifications;

  const auto& cfg = dockSettings(m_config->config());
  m_config->addReloadCallback(
      [this](const ConfigChangeSet& change) {
        return change.changed<DockSettings>()
            || change.changed<BarSettings>()
            || change.changed([](const Config& config) {
                 return std::tie(
                     shadowSettings(config), lookSettings(config).cornerRadiusScale, accessibilitySettings(config).uiScale
                 );
               })
            || outputsInPanel() != m_lastInPanel;
      },
      [this] {
        const auto& newCfg = dockSettings(m_config->config());
        const auto& newShadow = shadowSettings(m_config->config());
        const auto newBarLayerStack = barLayerStackSignature(m_config->config());
        if (newBarLayerStack != m_lastBarLayerStack && newCfg == m_lastDockConfig && newShadow == m_lastShadow) {
          kLog.info("bar layer stack changed; recreating dock surfaces");
        }
        reload();
      },
      "dock"
  );

  m_appIconColorizeConn = shellAppIconColorizationChanged().connect([this] {
    if (m_config == nullptr) {
      return;
    }
    for (const auto& instance : m_instances) {
      if (instance != nullptr) {
        updateVisuals(*instance);
      }
    }
    requestRedraw();
  });

  m_lastDockConfig = cfg;
  m_lastShadow = shadowSettings(m_config->config());
  m_lastBarLayerStack = barLayerStackSignature(m_config->config());
  m_lastInPanel = outputsInPanel();
  m_lastUiScale = accessibilitySettings(m_config->config()).uiScale;
  m_lastCornerRadiusScale = lookSettings(m_config->config()).cornerRadiusScale;

  if (!dockMayBeEnabled(cfg)) {
    kLog.info("dock disabled in config");
    return true;
  }
  return true;
}

void Dock::reload() {
  kLog.info("reloading config");
  const auto& cfg = dockSettings(m_config->config());
  const auto barLayerStack = barLayerStackSignature(m_config->config());
  const float uiScale = accessibilitySettings(m_config->config()).uiScale;
  const bool globalChange = shadowSettings(m_config->config()) != m_lastShadow || barLayerStack != m_lastBarLayerStack
      || uiScale != m_lastUiScale || lookSettings(m_config->config()).cornerRadiusScale != m_lastCornerRadiusScale;
  m_lastDockConfig = cfg;
  m_lastShadow = shadowSettings(m_config->config());
  m_lastBarLayerStack = barLayerStack;
  m_lastInPanel = outputsInPanel();
  m_lastUiScale = uiScale;
  m_lastCornerRadiusScale = lookSettings(m_config->config()).cornerRadiusScale;

  if (!dockMayBeEnabled(cfg)) {
    retireAllInstances();
    return;
  }

  enum class Fate : std::uint8_t { Keep, Retire, DestroyNow };
  const auto& outputs = m_platform->outputs();
  std::vector<std::unique_ptr<shell::dock::DockInstance>> kept;
  std::vector<std::unique_ptr<shell::dock::DockInstance>> leaving;
  std::vector<std::unique_ptr<shell::dock::DockInstance>> destroyed;
  // Recreated surfaces keep the model's item order; the leaving instance keeps its own copy for its exit.
  std::unordered_map<std::uint32_t, std::vector<shell::dock::DockItemModel>> previousItems;
  for (auto& instance : m_instances) {
    const auto output = std::ranges::find(outputs, instance->outputName, &WaylandOutput::name);
    Fate fate = Fate::DestroyNow;
    if (output != outputs.end()) {
      const DockSettings resolved = dockForOutput(cfg, *output, accessibilitySettings(m_config->config()).uiScale);
      DockSettings current = instance->config;
      current.iconSize = instance->restIconSize;
      if (!outputAllowed(*output) || globalChange || !shell::dock::dockSurfaceFieldsEqual(current, resolved)) {
        fate = Fate::Retire;
      } else {
        fate = Fate::Keep;
        const std::int32_t fittedIconSize = instance->config.iconSize;
        instance->config = resolved;
        instance->config.iconSize = fittedIconSize;
        shell::dock::applyPanelPalette(*instance, instance->config);
        shell::dock::applyDockCompositorBlur(*instance, instance->config);
        // A kept dock resolves its icons and item visuals again: a reload also follows icon theme changes. The model
        // first, so a new pin order is in the same rebuild and the icons glide once.
        if (instance->sceneRoot != nullptr) {
          (void)syncInstanceModel(*instance);
          rebuildItems(*instance);
        }
        if (instance->surface != nullptr) {
          instance->surface->requestLayout();
        }
      }
    }
    if (fate == Fate::Retire) {
      previousItems.emplace(instance->outputName, instance->snapshot.items);
    }
    (fate == Fate::Keep ? kept : fate == Fate::Retire ? leaving : destroyed).push_back(std::move(instance));
  }
  m_instances = std::move(kept);

  for (auto& instance : destroyed) {
    detachInstanceState(*instance);
    m_transition.forget(instance->transitionId);
    m_transition.outputGone(instance->outputName);
  }
  bool destroyedAny = !destroyed.empty();
  destroyed.clear();
  for (auto& instance : leaving) {
    destroyedAny = retireInstance(std::move(instance)) || destroyedAny;
  }

  if (destroyedAny && wl_display_roundtrip(m_platform->display()) < 0) {
    const int roundtripErrno = errno;
    kLog.error(
        "Wayland roundtrip failed while reloading dock surfaces: {}",
        m_platform->wayland().describeDisplayError(roundtripErrno)
    );
  }
  m_arrivalsEnabled = true;
  syncInstances();
  m_arrivalsEnabled = false;
  for (auto& instance : m_instances) {
    if (const auto it = previousItems.find(instance->outputName); it != previousItems.end()) {
      instance->snapshot.items = std::move(it->second);
    }
  }
}

void Dock::show() {
  if (m_overlayDisplaySuppressed) {
    return;
  }
  if (m_config == nullptr || !dockMayBeEnabled(dockSettings(m_config->config()))) {
    return;
  }

  pruneCachedToplevelHandles();
  if (m_instances.empty()) {
    syncInstances();
    return;
  }

  refresh();
}

void Dock::closeAllInstances() {
  releaseInstanceState();
  for (const auto& inst : m_instances) {
    m_transition.forget(inst->transitionId);
  }
  m_transition.flushRetiring();
  m_instances.clear();
  if (m_visibilityChanged) m_visibilityChanged();
}

void Dock::releaseInstanceState() {
  for (auto& inst : m_instances) {
    detachInstanceState(*inst);
  }
  m_previewOpenTimer.stop();
  m_previewCloseTimer.stop();
  if (m_preview != nullptr) {
    m_preview->closeNow();
  }
  m_itemMenu.reset();
  m_lastActiveHandleByAppIdLower.clear();
  if (DragAndDrop* dnd = m_platform != nullptr ? m_platform->wayland().dragAndDrop() : nullptr) {
    for (const auto& [surface, inst] : m_surfaceMap) {
      dnd->clearTarget(surface);
    }
  }
  m_surfaceMap.clear();
  m_hoveredInstance = nullptr;
  m_popupOwnerInstance = nullptr;
}

void Dock::suppressDisplay() {
  if (m_overlayDisplaySuppressed) {
    return;
  }
  m_overlayDisplaySuppressed = true;
  cancelLaunches();
  closeAllInstances();
}

void Dock::unsuppressDisplay() {
  if (!m_overlayDisplaySuppressed) {
    return;
  }
  m_overlayDisplaySuppressed = false;
  // The setting, the displays and the open apps may all have changed meanwhile.
  show();
  // The overview may have opened or closed while suppressed.
  scheduleSmartAutoHideReevaluation();
}

void Dock::pruneCachedToplevelHandles() {
  if (m_platform == nullptr) {
    m_lastActiveHandleByAppIdLower.clear();
    return;
  }

  std::erase_if(m_lastActiveHandleByAppIdLower, [this](const auto& cached) {
    return cached.second == nullptr || !m_platform->containsWlrToplevelHandle(cached.second);
  });
}

void Dock::detachInstanceState(shell::dock::DockInstance& inst) {
  // The instance's InputDispatcher dies before its scene, so it cannot report the hovered item's destruction; the
  // tooltip popup is also parented to this layer surface and must die before it.
  TooltipManager::instance().forceDestroy();
  if (inst.surface != nullptr) {
    if (wl_surface* const wls = inst.surface->wlSurface()) {
      if (DragAndDrop* dnd = m_platform != nullptr ? m_platform->wayland().dragAndDrop() : nullptr) {
        dnd->clearTarget(wls);
      }
      m_surfaceMap.erase(wls);
    }
  }
  if (m_hoveredInstance == &inst) {
    m_hoveredInstance = nullptr;
  }
  if (m_popupOwnerInstance == &inst) {
    m_itemMenu.reset();
    m_popupOwnerInstance = nullptr;
  }
  m_dragHold.end();
  // The preview is a child of this instance's surface, and open() compares its parent pointer.
  if (m_previewInstance == &inst) {
    m_previewOpenTimer.stop();
    m_previewCloseTimer.stop();
    if (m_preview != nullptr) {
      m_preview->closeNow();
    }
    m_previewInstance = nullptr;
  }
}

void Dock::onOutputChange() {
  if (m_config == nullptr || !dockMayBeEnabled(dockSettings(m_config->config()))) {
    return;
  }
  syncInstances();
  tryFulfillPendingLaunchFocus();
}

void Dock::setShelf(shelf::Store* store, std::function<void()> changed) {
  m_shelf = store;
  m_visibilityChanged = std::move(changed);
  for (auto& inst : m_instances) {
    inst->shelf = m_shelf;
    inst->visibilityChanged = m_visibilityChanged;
    if (!inst->surface || !m_platform || !m_config) continue;
    if (auto* dnd = m_platform->wayland().dragAndDrop()) dnd->clearTarget(inst->surface->wlSurface());
    attachDropTarget(*m_platform, *m_config, *inst, [this](const auto& paths, DropTarget::Done done) {
      if (!m_fileOps || !m_fileOps->trash(paths, done)) done(false);
    }, [this, held = inst.get()](const DragPoint* at) { dragOver(*held, at); });
  }
  shelfChanged();
}

bool Dock::visibleOn(wl_output* output) const {
  return std::ranges::any_of(m_instances, [output](const auto& inst) {
    return inst->output == output && inst->surface && inst->hideOpacity > 0.02F;
  });
}

int Dock::reservedBottom(wl_output* output) const {
  for (const auto& inst : m_instances) {
    if (inst->output == output && inst->surface && inst->config.position == DockEdge::Bottom) {
      return std::max(0, inst->surface->exclusiveZone()) + inst->barDepth;
    }
  }
  return 0;
}

float Dock::bottomReach(wl_output* output) const {
  float reach = 0.0F;
  for (const auto& inst : m_instances) {
    if (inst->output != output || !inst->surface || inst->config.position != DockEdge::Bottom
        || inst->hideOpacity <= 0.02F) {
      continue;
    }
    // Before its first frame a dock that hides itself has not shown.
    if (!shell::chromeReservesEdge(inst->config.hide) && inst->restPanel.panelW <= 0.0F) {
      continue;
    }
    const shell::ChromeRect panel = shell::dock::dockRestPanelRect(*inst, shadowSettings(m_config->config()));
    reach = std::max(reach, static_cast<float>(inst->outputLogicalHeight) - panel.y);
  }
  return reach;
}

float Dock::rightReach(wl_output* output) const {
  float reach = 0.0F;
  for (const auto& inst : m_instances) {
    if (inst->output != output || !inst->surface || inst->config.position != DockEdge::Right
        || inst->hideOpacity <= 0.02F) {
      continue;
    }
    if (!shell::chromeReservesEdge(inst->config.hide) && inst->restPanel.panelW <= 0.0F) {
      continue;
    }
    const shell::ChromeRect panel = shell::dock::dockRestPanelRect(*inst, shadowSettings(m_config->config()));
    reach = std::max(reach, static_cast<float>(inst->outputLogicalWidth) - panel.x);
  }
  return reach;
}

std::optional<Dock::RestPlace> Dock::restPlace(wl_output* output) const {
  for (const auto& inst : m_instances) {
    if (inst->output == output && inst->surface) {
      return RestPlace{
          .rect = shell::dock::dockRestPanelRect(*inst, shadowSettings(m_config->config())), .edge = inst->config.position
      };
    }
  }
  return std::nullopt;
}

void Dock::shelfChanged() {
  for (auto& inst : m_instances) {
    if (!inst->config.showStacks) continue;
    // A fan can change without a count change. Never defer removal on lock or teardown.
    inst->shelfDirty = m_shelf != nullptr && m_shelf->enabled();
    if (inst->surface) inst->surface->requestUpdate();
  }
}

void Dock::refresh() {
  if (m_visibilityChanged) m_visibilityChanged();
  if (m_config == nullptr || m_platform == nullptr || !dockMayBeEnabled(dockSettings(m_config->config()))) {
    return;
  }

  pruneCachedToplevelHandles();
  syncInstances();

  if (m_instances.empty()) {
    return;
  }
  // A toplevel can disappear with the pointer stationary on the popup. Don't wait for another hover event.
  if (m_previewInstance != nullptr && m_preview != nullptr && m_preview->isOpen()
      && m_popupOwnerInstance == nullptr) {
    updateItemPreview(*m_previewInstance, std::string(m_preview->key()));
  }

  for (auto& inst : m_instances) {
    if (inst->surface == nullptr) {
      continue;
    }
    inst->surface->requestUpdateOnly();
  }

  tryFulfillPendingLaunchFocus();
}

void Dock::toggleVisibility() {
  if (m_instances.empty()) {
    show();
  } else {
    closeAllInstances();
  }
}

void Dock::onTimeTick() {
  for (auto& inst : m_instances) {
    bool moved = false;
    for (const auto& item : inst->items) {
      moved = shell::syncClockHands(item.clock) || moved;
    }
    if (moved && inst->surface != nullptr) {
      inst->surface->requestRedraw();
    }
  }
}

void Dock::requestRedraw() {
  for (auto& inst : m_instances) {
    if (inst->surface != nullptr) {
      inst->surface->requestRedraw();
    }
  }
}

void Dock::requestLayout() {
  for (auto& inst : m_instances) {
    if (inst->surface != nullptr) {
      inst->surface->requestLayout();
    }
  }
}

// ── Input ─────────────────────────────────────────────────────────────────────

std::vector<wl_surface*> Dock::surfaces() const {
  std::vector<wl_surface*> out;
  out.reserve(m_surfaceMap.size());
  for (const auto& [surface, instance] : m_surfaceMap) {
    out.push_back(surface);
  }
  return out;
}

bool Dock::onPopupPointerEvent(const PointerEvent& event) {
  if (m_preview != nullptr && m_preview->isOpen() && m_preview->onPointerEvent(event)) {
    return true;
  }
  // Unconsumed presses dismiss the menu; only a press on the dock itself goes on to dock hit-testing.
  if (m_itemMenu != nullptr) {
    if (shell::dock::routePopupEvent(*m_itemMenu, event)) {
      return true;
    }
    if (event.type == PointerEvent::Type::Button && event.pressed) {
      closeItemMenu();
      return event.surface == nullptr || !m_surfaceMap.contains(WaylandSurface::wlOf(event.surface));
    }
  }
  return false;
}

bool Dock::onPointerEvent(const PointerEvent& event) {
  switch (event.type) {
  case PointerEvent::Type::Enter: {
    auto it = m_surfaceMap.find(WaylandSurface::wlOf(event.surface));
    if (it == m_surfaceMap.end()) {
      break;
    }
    m_hoveredInstance = it->second;
    shell::dock::DockInstance* const entered = m_hoveredInstance;
    entered->pointerInside = true;
    entered->inputDispatcher.pointerEnter(static_cast<float>(event.sx), static_cast<float>(event.sy), event.serial);
    // pointerEnter can re-enter the Wayland event loop (tooltip popup creation),
    // which may clear or change m_hoveredInstance before we dereference it.
    if (m_hoveredInstance != entered) {
      break;
    }
    updateHoverZoomPointer(*m_hoveredInstance, static_cast<float>(event.sx), static_cast<float>(event.sy));
    // Auto-hide: show the dock when the pointer enters.
    if (!shell::chromeReservesEdge(m_hoveredInstance->config.hide)
        && !m_hoveredInstance->visibility.aside()
        && m_hoveredInstance->sceneRoot != nullptr) {
      m_hoveredInstance->shown = true;
      shell::dock::animateDockHide(*m_hoveredInstance, true);
      // Restore full input region (full surface so shadow-margin edges don't
      // cause an immediate Leave when triggered from the edge of the strip).
      if (m_hoveredInstance->surface != nullptr) {
        const int sw = static_cast<int>(m_hoveredInstance->surface->width());
        const int sh = static_cast<int>(m_hoveredInstance->surface->height());
        m_hoveredInstance->surface->setInputRegion({InputRect{0, 0, sw, sh}});
      }
      m_hoveredInstance->surface->requestRedraw();
    }
    break;
  }
  case PointerEvent::Type::Leave: {
    if (m_hoveredInstance != nullptr) {
      if (m_hoveredInstance->drag.engaged()) {
        endDrag(*m_hoveredInstance, false);
      }
      clearHoverZoomPointer(*m_hoveredInstance);
      m_hoveredInstance->pointerInside = false;
      m_hoveredInstance->inputDispatcher.pointerLeave();

      if (!shell::chromeReservesEdge(m_hoveredInstance->config.hide) && !m_hoveredInstance->visibility.aside()
          && m_config != nullptr && m_platform != nullptr) {
        const bool shown = shell::dock::dockShouldShow(
            *m_hoveredInstance, *m_platform, shadowSettings(m_config->config()), popupHolds(*m_hoveredInstance)
        );
        m_hoveredInstance->shown = shown;
        if (!shown) {
          shell::dock::startHideFadeOut(*m_hoveredInstance);
          kLog.debug("dock hides after the pointer");
        }
      }
      m_hoveredInstance = nullptr;
    }
    break;
  }
  case PointerEvent::Type::Motion: {
    if (m_hoveredInstance == nullptr)
      break;
    shell::dock::DockInstance* const hovered = m_hoveredInstance;
    hovered->inputDispatcher.pointerMotion(static_cast<float>(event.sx), static_cast<float>(event.sy), 0);
    // pointerMotion can re-enter the Wayland event loop (tooltip popup creation),
    // which may clear or change m_hoveredInstance before we dereference it.
    if (m_hoveredInstance != hovered)
      break;
    updateHoverZoomPointer(*m_hoveredInstance, static_cast<float>(event.sx), static_cast<float>(event.sy));
    break;
  }
  case PointerEvent::Type::Button: {
    auto* const nativeSurface = WaylandSurface::wlOf(event.surface);
    auto it = m_surfaceMap.find(nativeSurface);
    if (it != m_surfaceMap.end()) {
      shell::dock::DockInstance* targetInstance = it->second;
      if (m_hoveredInstance != targetInstance) {
        if (m_hoveredInstance != nullptr) {
          clearHoverZoomPointer(*m_hoveredInstance);
          m_hoveredInstance->pointerInside = false;
          m_hoveredInstance->inputDispatcher.pointerLeave();
        }
        m_hoveredInstance = targetInstance;
        m_hoveredInstance->pointerInside = true;
        m_hoveredInstance->inputDispatcher.pointerEnter(
            static_cast<float>(event.sx), static_cast<float>(event.sy), event.serial
        );
      } else {
        m_hoveredInstance->inputDispatcher.pointerMotion(
            static_cast<float>(event.sx), static_cast<float>(event.sy), event.serial
        );
      }
      // pointerEnter/pointerMotion can re-enter the Wayland event loop (tooltip
      // popup creation), which may clear m_hoveredInstance before we use it.
      if (m_hoveredInstance != nullptr) {
        updateHoverZoomPointer(*m_hoveredInstance, static_cast<float>(event.sx), static_cast<float>(event.sy));
      }
    }

    if (m_hoveredInstance == nullptr)
      break;
    const bool pressed = event.pressed;
    auto& panels = PanelManager::instance();
    // The Dock is in the panel focus-grab whitelist. Ordinary presses dismiss a panel here, but
    // Shelf must toggle its own panel on release. Closing it on press would make release reopen it.
    const bool togglesOpenShelf = pressed && event.button == BTN_LEFT && panels.activePanelId() == "shelf" &&
        m_hoveredInstance->surface != nullptr && m_hoveredInstance->surface->wlSurface() == nativeSurface &&
        m_hoveredInstance->shelf != nullptr && m_hoveredInstance->shelf->enabled() &&
        m_hoveredInstance->shelfToggleArea != nullptr &&
        m_hoveredInstance->inputDispatcher.hoveredArea() == m_hoveredInstance->shelfToggleArea;
    if (pressed && panels.isOpen() && !togglesOpenShelf &&
        (m_hoveredInstance->launcherArea == nullptr || !m_hoveredInstance->launcherArea->hovered())) {
      panels.closePanel();
    }
    m_hoveredInstance->inputDispatcher.pointerButton(
        static_cast<float>(event.sx), static_cast<float>(event.sy), event.button, pressed, event.serial, event.time,
        event.touch
    );
    break;
  }
  case PointerEvent::Type::Axis:
    if (m_hoveredInstance != nullptr) {
      m_hoveredInstance->inputDispatcher.pointerAxis(
          static_cast<float>(event.sx), static_cast<float>(event.sy), event.axis, event.axisSource, event.axisValue,
          event.axisDiscrete, event.axisValue120, event.axisLines, event.axisGestureSerial
      );
    }
    break;
  }

  if (m_hoveredInstance != nullptr
      && m_hoveredInstance->sceneRoot != nullptr
      && (m_hoveredInstance->sceneRoot->paintDirty() || m_hoveredInstance->sceneRoot->layoutDirty())) {
    // Hover zoom resizes the pill and viewport itself; a rebuild would reset that zoom mid-hover and shake the dock.
    const bool zoomOnly = shell::dock::hoverZoomRunning(*m_hoveredInstance);
    if (m_hoveredInstance->sceneRoot->layoutDirty() && !zoomOnly) {
      m_hoveredInstance->surface->requestLayout();
    } else {
      m_hoveredInstance->surface->requestRedraw();
    }
  }

  return m_hoveredInstance != nullptr;
}

// ── Private: instance management ─────────────────────────────────────────────

void Dock::syncInstances() {
  if (m_overlayDisplaySuppressed) {
    return;
  }
  const auto& outputs = m_platform->outputs();

  // A leaving dock whose output is gone or unusable has nothing left to animate on.
  m_transition.retiringOutputsGone([&outputs](std::uint32_t name) {
    const auto it = std::ranges::find(outputs, name, &WaylandOutput::name);
    return it != outputs.end() && it->done && it->hasUsableGeometry();
  });

  // Remove instances for dead outputs or outputs no longer selected.
  std::erase_if(m_instances, [this, &outputs](const auto& inst) {
    const auto it = std::ranges::find(outputs, inst->outputName, &WaylandOutput::name);
    const bool geometryChanged = it != outputs.end()
        && (inst->outputLogicalX != it->logicalX
            || inst->outputLogicalY != it->logicalY
            || inst->outputLogicalWidth != it->effectiveLogicalWidth()
            || inst->outputLogicalHeight != it->effectiveLogicalHeight());
    const bool drop = (it == outputs.end()) || !outputAllowed(*it) || geometryChanged;
    if (drop) {
      detachInstanceState(*inst);
      m_transition.forget(inst->transitionId);
    }
    return drop;
  });

  for (const auto& output : outputs) {
    if (!outputAllowed(output))
      continue;
    const bool exists =
        std::ranges::any_of(m_instances, [&output](const auto& inst) { return inst->outputName == output.name; });
    if (!exists) {
      createInstance(output);
    }
  }
  m_lastInPanel = outputsInPanel();
  if (m_visibilityChanged) m_visibilityChanged();
  scheduleSmartAutoHideReevaluation();
}

void Dock::setFocusBars(std::optional<std::vector<std::string>> names) {
  m_focusBars = std::move(names);
  if (m_platform != nullptr && !m_overlayDisplaySuppressed && outputsInPanel() != m_lastInPanel) {
    reload();
  }
}

std::vector<std::string> Dock::outputsInPanel() const {
  std::vector<std::string> out;
  for (const auto& output : m_platform->outputs()) {
    if (output.done && shell::dock::panelHolding(m_config->config(), output, m_focusBars)) {
      out.push_back(output.connectorName);
    }
  }
  return out;
}

bool Dock::outputAllowed(const WaylandOutput& output) const {
  if (!output.done || !output.hasUsableGeometry()) {
    return false;
  }
  const DockSettings cfg =
      dockForOutput(dockSettings(m_config->config()), output, accessibilitySettings(m_config->config()).uiScale);
  if (!cfg.enabled || shell::dock::panelHolding(m_config->config(), output, m_focusBars)) {
    return false;
  }
  const bool hasStaticContent = !cfg.pinned.empty() || shell::dock::dockLauncherButtonCount(cfg) > 0;
  if (hasStaticContent) {
    return true;
  }
  if (!cfg.showRunning) {
    return false;
  }
  if (cfg.activeMonitorOnly) {
    return !m_platform->runningAppIds(output.output).empty();
  }
  return !m_platform->runningAppIds(nullptr).empty();
}

void Dock::onWorkspaceChanged() {
  if (m_platform == nullptr || m_overlayDisplaySuppressed) {
    return;
  }
  // Workspace/focus events can occur without a toplevel change. Retire at the
  // first mismatch: coming back to the same workspace must not revive a token.
  tryFulfillPendingLaunchFocus();
  scheduleSmartAutoHideReevaluation();
}

void Dock::scheduleSmartAutoHideReevaluation() {
  if (m_smartAutoHideReevalQueued) {
    return;
  }
  m_smartAutoHideReevalQueued = true;
  DeferredCall::callLaterIfAlive(m_alive, [this] {
    m_smartAutoHideReevalQueued = false;
    reevaluateSmartAutoHide();
  });
}

void Dock::onBarPointer(const shell::PointerOnBar& pointer) {
  for (const auto& instance : m_instances) {
    if (instance->output != pointer.output || instance->config.position != pointer.edge || instance->surface == nullptr
        || shell::chromeReservesEdge(instance->config.hide)) {
      continue;
    }
    const shell::ChromeRect rest = shell::dock::dockRestPanelRect(*instance, shadowSettings(m_config->config()));
    const bool vertical = shell::dock::isVerticalEdge(pointer.edge);
    if (pointer.event == shell::BarPointer::Leave) {
      // It may be on the dock or on the bar's clock already: that comes with the events after this one.
      scheduleSmartAutoHideReevaluation();
      continue;
    }
    // From the bar to its clock and back is a move along the bar.
    const bool stays = pointer.event == shell::BarPointer::Enter && instance->pointerBar != nullptr;
    const bool holds = shell::barPointerHoldsDock(
        instance->heldFromBar, stays ? shell::BarPointer::Move : pointer.event, pointer.along,
        vertical ? rest.y : rest.x, vertical ? rest.height : rest.width
    );
    instance->pointerBar = pointer.surface;
    if (std::exchange(instance->heldFromBar, holds) != holds) {
      scheduleSmartAutoHideReevaluation();
    }
  }
}

void Dock::reevaluateSmartAutoHide() {
  if (m_platform == nullptr || m_config == nullptr || m_overlayDisplaySuppressed) {
    return;
  }

  if (!dockMayBeEnabled(dockSettings(m_config->config()))) {
    return;
  }

  const bool overviewAside = m_platform->overviewStepsChromeAside();
  const std::optional<float> overviewFollow = m_platform->overviewGestureProgress();
  for (const auto& instanceUp : m_instances) {
    shell::dock::DockInstance* instance = instanceUp.get();
    if (instance == nullptr || instance->surface == nullptr) {
      continue;
    }
    if (overviewFollow.has_value()) {
      if (m_popupOwnerInstance == instance) {
        closeItemMenu();
      }
      shell::dock::followOverviewGesture(*instance, *overviewFollow);
      continue;
    }
    // A released swipe settles from where the fingers left the dock to the overview's state.
    const std::optional<float> releasedRest = instance->visibility.followRest();
    if (shell::dock::overviewRelationChanged(releasedRest, overviewAside, instance->visibility.aside())) {
      if (overviewAside && m_popupOwnerInstance == instance) {
        closeItemMenu();
      }
      shell::dock::setOverviewSteppedAside(*instance, overviewAside);
    }
    // Stepping back in animates only a fixed dock; an auto-hide dock the pointer had shown returns to that.
    if (releasedRest.has_value() && !overviewAside && !shell::chromeReservesEdge(instance->config.hide)
        && *releasedRest > 0.0F) {
      shell::dock::animateDockHide(*instance, *releasedRest > 0.5F);
    }
    if (instance->visibility.aside()) {
      continue;
    }
    const auto& cfg = instance->config;
    if (shell::chromeReservesEdge(cfg.hide)) {
      continue;
    }

    // Stale pointerInside blocks hide (and can leave hiding stuck after grabs / focus
    // changes). Resync from the compositor before deciding.
    const wl_surface* surface = instance->surface->wlSurface();
    const bool pointerOnDock =
        m_platform->hasPointerPosition() && surface != nullptr && m_platform->lastPointerSurface() == surface;
    if (instance->pointerInside && !pointerOnDock) {
      clearHoverZoomPointer(*instance);
      instance->pointerInside = false;
      instance->inputDispatcher.pointerLeave();
      if (m_hoveredInstance == instance) {
        m_hoveredInstance = nullptr;
      }
    } else if (!instance->pointerInside && pointerOnDock) {
      instance->pointerInside = true;
      instance->inputDispatcher.pointerEnter(
          static_cast<float>(m_platform->lastPointerX()), static_cast<float>(m_platform->lastPointerY()),
          m_platform->lastInputSerial()
      );
      m_hoveredInstance = instance;
    }

    if (!m_platform->hasPointerPosition() || m_platform->lastPointerSurface() != instance->pointerBar) {
      instance->pointerBar = nullptr;
      instance->heldFromBar = false;
    }

    const bool shown = shell::dock::dockShouldShow(
        *instance, *m_platform, shadowSettings(m_config->config()), popupHolds(*instance)
    );
    const bool changed = shown != instance->shown;
    instance->shown = shown;

    bool needsRedraw = changed;
    if (shown) {
      if (instance->hideOpacity < 1.0F || (instance->compositorSliding && !instance->compositorSlideTarget) || changed) {
        shell::dock::revealAutoHideDock(*instance);
        needsRedraw = true;
      }
    } else if ((instance->hideOpacity > 0.0F && !(instance->compositorSliding && !instance->compositorSlideTarget))
               || changed) {
      shell::dock::startHideFadeOut(*instance);
      needsRedraw = true;
    }

    if (needsRedraw && instance->surface != nullptr) {
      instance->surface->requestRedraw();
    }
  }
}

void Dock::createInstance(const WaylandOutput& output) {
  assertDockInitialized(m_platform, m_config, m_renderContext);

  const auto& baseConfig = dockSettings(m_config->config());
  const DockSettings cfg = dockForOutput(baseConfig, output, accessibilitySettings(m_config->config()).uiScale);
  kLog.info(
      "creating dock on {} ({}) icon_size={} position={}", output.connectorName, output.description, cfg.iconSize,
      enumToKey(kDockEdges, cfg.position)
  );

  auto instance = std::make_unique<shell::dock::DockInstance>();
  instance->outputName = output.name;
  instance->output = output.output;
  instance->scale = output.scale;
  instance->fractionalScale = (output.configuredScaleNumerator % wayland::kScaleNumeratorBase) != 0;
  instance->outputLogicalX = output.logicalX;
  instance->outputLogicalY = output.logicalY;
  instance->outputLogicalWidth = output.effectiveLogicalWidth();
  instance->outputLogicalHeight = output.effectiveLogicalHeight();
  instance->config = cfg;
  instance->restIconSize = cfg.iconSize;
  instance->hasTrash = cfg.showTrash && m_fileOps != nullptr;
  instance->config.iconSize = shell::dock::dockFitIconSize(
      cfg, cfg.iconSize, cfg.pinned.size() + shell::dock::dockLauncherButtonCount(cfg) + instance->trashCells(),
      instance->separatorCount(), shell::dock::dockGlyphCells(cfg, instance->trashCells()),
      shell::dock::isVerticalEdge(cfg.position) ? instance->outputLogicalHeight : instance->outputLogicalWidth
  );
  instance->trashFull = m_trashFull;
  if (const auto* override = matchingDockMonitorOverride(baseConfig, output); override != nullptr) {
    instance->monitorOverrideTable = override->tableName;
    instance->pinnedOverridden = override->pinned.has_value();
    instance->trashOverridden = override->showTrash.has_value();
  }

  const auto& shadowConfig = shadowSettings(m_config->config());
  instance->barDepth = shell::hidingBarDepth(m_config->config(), output, cfg.position);
  LayerSurfaceConfig lsCfg = shell::dock::makeLayerSurfaceConfig(
      instance->config, shadowConfig, cfg.pinned.size() + shell::dock::dockLauncherButtonCount(cfg) + instance->trashCells(),
      instance->fractionalScale, instance->outputLogicalWidth, instance->outputLogicalHeight, instance->separatorCount(),
      shell::dock::dockGlyphCells(cfg, instance->trashCells()), instance->barDepth
  );

  {
    const auto edge = instance->config.position;
    const ChromeEdge chromeEdge = edge == DockEdge::Top ? ChromeEdge::Top
        : edge == DockEdge::Left                        ? ChromeEdge::Left
        : edge == DockEdge::Right                       ? ChromeEdge::Right
                                                        : ChromeEdge::Bottom;
    const float edgeMargin = static_cast<float>(
        chromeEdge == ChromeEdge::Top ? lsCfg.marginTop
            : chromeEdge == ChromeEdge::Left ? lsCfg.marginLeft
            : chromeEdge == ChromeEdge::Right ? lsCfg.marginRight
                                              : lsCfg.marginBottom
    );
    instance->chromeOffset = chromeEdgeOffset(
        chromeEdge, static_cast<float>(lsCfg.width), static_cast<float>(lsCfg.height), edgeMargin
    );
    const auto& motion = MotionService::instance();
    const ChromeArrivalPlan plan =
        chromeArrivalPlan(ChromeRole::Dock, motion.enabled(), motion.reduced(), motion.speed());
    // A dock that starts hidden has no resting pose to arrive at.
    const bool restsHidden = !shell::dock::dockShouldShow(*instance, *m_platform, shadowConfig, false);
    instance->transitionArrival = m_arrivalsEnabled && plan.animate && !restsHidden;
  }

  instance->surface = std::make_unique<LayerSurface>(m_platform->wayland(), std::move(lsCfg));
  instance->surface->setRenderContext(m_renderContext);

  auto* inst = instance.get();
  instance->surface->setConfigureCallback([inst](std::uint32_t w, std::uint32_t h) {
    inst->requestedSurfaceW = w;
    inst->requestedSurfaceH = h;
    if (std::exchange(inst->awaitingResizeConfigure, false)) {
      inst->surface->holdRender(false);
    }
    inst->surface->requestLayout();
  });
  instance->surface->setPrepareFrameCallback([this, inst](bool needsUpdate, bool needsLayout) {
    assertDockInitialized(m_platform, m_config, m_renderContext);
    const bool laidOut = shell::dock::prepareFrame(
        *inst, {.platform = *m_platform, .config = *m_config, .renderContext = *m_renderContext},
        shell::dock::DockInstanceCallbacks{
            .syncModel =
                [this](shell::dock::DockInstance& callbackInstance) { return syncInstanceModel(callbackInstance); },
            .rebuildItems = [this](shell::dock::DockInstance& callbackInstance) { rebuildItems(callbackInstance); },
            .updateVisuals = [this](shell::dock::DockInstance& callbackInstance) { updateVisuals(callbackInstance); },
            .itemHover = [this](shell::dock::DockInstance& callbackInstance,
                                InputArea* area) { onItemHover(callbackInstance, area); },
        },
        needsUpdate, needsLayout
    );
    if (laidOut || needsUpdate) {
      sendWindowRectangles(*inst);
    }
    if (laidOut && inst->sceneRoot != nullptr) {
      // Its controls get their names for assistive technology, and the keyboard focus hears of new ones.
      shell_focus::markPressables(*inst->sceneRoot, {});
      if (m_rowsChangedCallback) {
        m_rowsChangedCallback();
      }
    }
    // E2E: item rects in surface coordinates, logged when they change.
    static const bool geometry = std::getenv("DESK_DOCK_GEOMETRY") != nullptr;
    if (geometry && laidOut) {
      for (std::size_t i = 0; i < inst->items.size() && i < inst->snapshot.items.size(); ++i) {
        if (const InputArea* area = inst->items[i].area; area != nullptr) {
          float x = 0.0F;
          float y = 0.0F;
          Node::absolutePosition(area, x, y);
          // Where the item rests when shown: without the auto-hide slide.
          if (inst->slideRoot != nullptr) {
            x -= inst->slideRoot->x();
            y -= inst->slideRoot->y();
          }
          kLog.debug("dock item {} {} {} {} {}", inst->snapshot.items[i].entry.id, std::lround(x), std::lround(y),
                     std::lround(area->width()), std::lround(area->height()));
        }
      }
      if (const InputArea* area = inst->trash.area; area != nullptr) {
        float x = 0.0F;
        float y = 0.0F;
        Node::absolutePosition(area, x, y);
        if (inst->slideRoot != nullptr) {
          x -= inst->slideRoot->x();
          y -= inst->slideRoot->y();
        }
        kLog.debug("dock item trash {} {} {} {}", std::lround(x), std::lround(y), std::lround(area->width()),
                   std::lround(area->height()));
      }
    }
  });
  instance->surface->setFrameTickCallback([this, inst](float deltaMs) {
    if (m_config == nullptr || m_renderContext == nullptr || !inst->config.magnification) {
      return;
    }
    if (shell::dock::updateHoverZoom(*inst, inst->snapshot, deltaMs) && inst->surface != nullptr) {
      inst->surface->requestFrameTick();
      inst->surface->requestRedraw();
    }
  });
  instance->surface->setAnimationManager(&instance->animations);

  if (!instance->surface->initialize(output.output)) {
    kLog.warn("failed to init dock surface for output {}", output.name);
    return;
  }

  m_surfaceMap[instance->surface->wlSurface()] = instance.get();
  instance->shelf = m_shelf;
  instance->visibilityChanged = m_visibilityChanged;
  attachDropTarget(*m_platform, *m_config, *instance, [this](const auto& paths, DropTarget::Done done) {
    if (m_fileOps == nullptr || !m_fileOps->trash(paths, done)) {
      done(false);
    }
  }, [this, held = instance.get()](const DragPoint* at) { dragOver(*held, at); });
  instance->transitionId = m_transition.add(output.name);
  auto* created = instance.get();
  m_instances.push_back(std::move(instance));
  beginArrival(*created);
}

ChromeTransition::Hooks Dock::transitionHooks() {
  return {
      .motionEnabled = [] { return MotionService::instance().enabled(); },
      .animateOut =
          [this](ChromeTransition::Id id, ChromeTransition::Finish finish) {
            return animateRetiringOut(id, std::move(finish));
          },
      .destroy = [this](ChromeTransition::Id id) { m_retiring.destroy(id); },
  };
}

bool Dock::retireInstance(std::unique_ptr<shell::dock::DockInstance> instance) {
  shell::dock::DockInstance& inst = *instance;
  const ChromeTransition::Id id = inst.transitionId;
  detachInstanceState(inst);
  inst.arrivalTimer.stop();
  inst.drag.holdTimer.stop();
  if (inst.surface != nullptr) {
    inst.surface->setConfigureCallback({});
    inst.surface->setPrepareFrameCallback({});
    inst.surface->setFrameTickCallback({});
    inst.surface->setPresenceChangedCallback({});
    inst.surface->setInputRegion({});
    inst.surface->setExclusiveZone(0);
    inst.surface->requestRedraw();
  }
  m_retiring.add(std::move(instance));
  m_transition.retire(id);
  if (m_rowsChangedCallback) {
    m_rowsChangedCallback();
  }
  return !m_transition.contains(id);
}

void Dock::retireAllInstances() {
  releaseInstanceState();
  auto leaving = std::move(m_instances);
  m_instances.clear();
  for (auto& instance : leaving) {
    (void)retireInstance(std::move(instance));
  }
  if (m_visibilityChanged) m_visibilityChanged();
}

bool Dock::animateRetiringOut(ChromeTransition::Id id, ChromeTransition::Finish finish) {
  shell::dock::DockInstance* leaving = m_retiring.find(id);
  // A surface that never got its first configure shows nothing to animate.
  if (leaving == nullptr || leaving->surface == nullptr || leaving->sceneRoot == nullptr) {
    return false;
  }
  shell::dock::DockInstance& inst = *leaving;
  DskSurfaceClient* dsk = inst.surface->dsk();
  const auto& motion = MotionService::instance();
  const ChromeRetirePlan plan = chromeRetirePlan(motion.enabled(), motion.reduced());
  if (dsk == nullptr || !plan.animate) {
    return false;
  }
  chromeAnimateExit(
      *dsk, inst.chromeOffset, plan.translate,
      [this, finish = std::move(finish)](ChromeTransition::EndReason reason) {
        DeferredCall::callLaterIfAlive(m_alive, [finish, reason] { finish(reason); });
      }
  );
  inst.surface->requestRedraw();
  return true;
}

void Dock::beginArrival(shell::dock::DockInstance& instance) {
  const ChromeTransition::Id id = instance.transitionId;
  if (m_transition.state(id) != ChromeTransition::State::Arriving) {
    return;
  }
  const auto& motion = MotionService::instance();
  const ChromeArrivalPlan plan = chromeArrivalPlan(ChromeRole::Dock, motion.enabled(), motion.reduced(), motion.speed());
  DskSurfaceClient* dsk = instance.surface != nullptr ? instance.surface->dsk() : nullptr;
  if (!instance.transitionArrival || dsk == nullptr) {
    instance.transitionArrival = false;
    m_transition.arrived(id);
    return;
  }
  chromeSetStartPose(*dsk, instance.chromeOffset, plan.translate);
  const auto start = [this, id, translate = plan.translate] {
    shell::dock::DockInstance* inst = shell::chromeFind(m_instances, id);
    DskSurfaceClient* client = inst != nullptr && inst->surface != nullptr ? inst->surface->dsk() : nullptr;
    // A surface that lost its dsk object lost the start pose with it: the dock is at rest.
    if (client == nullptr) {
      m_transition.arrived(id);
      return;
    }
    chromeAnimateArrival(*client, translate && !inst->compositorSlide, [this, id] {
      DeferredCall::callLaterIfAlive(m_alive, [this, id] { m_transition.arrived(id); });
    });
    inst->surface->requestRedraw();
  };
  if (plan.delayMs <= 0.0F) {
    start();
  } else {
    instance.arrivalTimer.start(std::chrono::milliseconds(std::lround(plan.delayMs)), start);
  }
}

// ── Private: scene building ───────────────────────────────────────────────────

bool Dock::syncInstanceModel(shell::dock::DockInstance& instance) {
  if (m_platform == nullptr || m_config == nullptr) {
    return false;
  }

  // Resolve the active app once: it feeds both the last-active-handle cache and the snapshot,
  // keeping buildDockSnapshot a pure query.
  const std::string activeIdLower = shell::dock::currentActiveEntryIdLower(*m_platform);
  if (!activeIdLower.empty()) {
    if (const auto active = m_platform->activeToplevel(); active.has_value()) {
      if (active->handle != nullptr) {
        m_lastActiveHandleByAppIdLower[activeIdLower] = active->handle;
      }
      if (!active->identifier.empty()) {
        m_lastActiveIdentifierByAppIdLower[activeIdLower] = active->identifier;
      }
    }
    // Also record the compositor-exact focused window id so preferred-identifier lookups
    // match ext-only toplevels (whose identifier is the exact window id, not appId+title).
    if (const auto focusedId = m_platform->focusedCompositorWindowId(); focusedId.has_value() && !focusedId->empty()) {
      m_lastActiveIdentifierByAppIdLower[activeIdLower] = *focusedId;
    }
  }

  (void)shell::dock::refreshPinnedAppsIfNeeded(
      instance.config, instance.lastPinnedConfig, instance.pinnedEntries, instance.modelSerial, instance.entriesVersion
  );

  auto next = shell::dock::buildDockSnapshot({
      .platform = *m_platform,
      .config = instance.config,
      .output = instance.output,
      .globalActiveIdLower = activeIdLower,
      .pinnedEntries = instance.pinnedEntries,
      .sourceSerial = instance.modelSerial,
      .notifications = m_notifications,
  });
  shell::dock::keepRunningItemOrder(instance.snapshot, next);
  if (m_shelf && instance.config.showStacks) {
    shell::dock::appendShelf(next, m_shelf->enabled(), m_shelf->files().entries().size());
  }

  bool appPressed = false;
  if (instance.shelfDirty && instance.inputDispatcher.pointerCaptured()) {
    for (std::size_t i = 0; i < instance.items.size() && i < instance.snapshot.items.size(); ++i) {
      const auto* area = instance.items[i].area;
      if (area != nullptr && area->pressed() && instance.snapshot.items[i].stack == shell::dock::Stack::None) {
        appPressed = true;
        break;
      }
    }
  }
  return shell::dock::applyDockSnapshot(instance.snapshot, std::move(next), instance.shelfDirty, appPressed);
}

// ── Private: item population ──────────────────────────────────────────────────

void Dock::rebuildItems(shell::dock::DockInstance& instance) {
  assertDockCoreInitialized(m_platform, m_config);
  if (m_renderContext == nullptr) {
    return;
  }

  shell::dock::rebuildItems(
      instance,
      {
          .model =
              {
                  .config = *m_config,
              },
          .renderContext = *m_renderContext,
          .iconResolver = m_iconResolver,
          .activities = m_activities,
      },
      instance.snapshot,
      {
          .activateOrLaunch = [this](
                                  shell::dock::DockInstance& inst, const shell::dock::DockItemAction& action
                              ) { activateOrLaunchItem(inst, action); },
          .togglePanel =
              [this](shell::dock::DockInstance& inst, Node* source, std::string_view context) {
                PanelOpenRequest request{.output = inst.output, .context = context};
                // The panel grows out of the dock button when the compositor supports the clip morph.
                if (source != nullptr && inst.surface != nullptr) {
                  float x = 0.0F;
                  float y = 0.0F;
                  Node::absolutePosition(source, x, y);
                  const float w = source->width();
                  const float h = source->height();
                  auto geometry = shell::dock::computeSurfaceGeometry(
                      inst.config, shadowSettings(m_config->config()),
                      inst.items.size() + shell::dock::dockLauncherButtonCount(inst.config) + inst.trashCells(),
                      inst.fractionalScale, inst.outputLogicalWidth, inst.outputLogicalHeight,
                      inst.separatorCount(), shell::dock::dockGlyphCells(inst.config, inst.trashCells())
                  );
                  const auto edge = inst.config.position;
                  shell::dock::standPastBars(geometry, inst.config, inst.barDepth);
                  const auto outW = static_cast<float>(inst.outputLogicalWidth);
                  const auto outH = static_cast<float>(inst.outputLogicalHeight);
                  const auto surfW = static_cast<float>(inst.surface->width());
                  const auto surfH = static_cast<float>(inst.surface->height());
                  float originX = 0.0F;
                  float originY = 0.0F;
                  if (shell::dock::isVerticalEdge(edge)) {
                    originY = (outH - surfH) * 0.5F;
                    originX = edge == DockEdge::Right ? outW - static_cast<float>(geometry.marginRight) - surfW
                                                      : static_cast<float>(geometry.marginLeft);
                  } else {
                    originX = (outW - surfW) * 0.5F;
                    originY = edge == DockEdge::Bottom ? outH - static_cast<float>(geometry.marginBottom) - surfH
                                                       : static_cast<float>(geometry.marginTop);
                  }
                  request.anchorX = originX + x + w * 0.5F;
                  request.anchorY = originY + y + h * 0.5F;
                  request.hasAnchorPosition = true;
                  request.sourceSurface = inst.surface->wlSurface();
                  request.sourceRect = std::array<float, 4>{x, y, w, h};
                  request.sourceOutputRect = std::array<float, 4>{originX + x, originY + y, w, h};
                }
                PanelManager::instance().togglePanel(context == "apps" ? "launcher" : "shelf", request);
              },
          .openTrash = [this](shell::dock::DockInstance& inst) { openTrash(inst.output); },
          .openDockMenu = [this](shell::dock::DockInstance& inst, bool onTrash) { openDockMenu(inst, onTrash); },
          .openItemMenu = [this](
                              shell::dock::DockInstance& inst, const shell::dock::DockItemAction& action
                          ) { openItemMenu(inst, action); },
          .beginDrag = [this](
                           shell::dock::DockInstance& inst, std::size_t index, float mainPos
                       ) { beginDrag(inst, index, mainPos); },
          .updateDrag = [this](shell::dock::DockInstance& inst, float mainPos) { updateDrag(inst, mainPos); },
          .endDrag = [this](shell::dock::DockInstance& inst, bool commit) { endDrag(inst, commit); },
      }
  );
}

// ── Private: visual update ────────────────────────────────────────────────────

void Dock::sendWindowRectangles(shell::dock::DockInstance& instance) {
  if (instance.dsk == nullptr || instance.sceneRoot == nullptr) {
    return;
  }
  std::unordered_map<std::string, std::array<int, 4>> sent;
  for (std::size_t i = 0; i < instance.items.size() && i < instance.snapshot.items.size(); ++i) {
    const InputArea* area = instance.items[i].area;
    if (area == nullptr) {
      continue;
    }
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(area, x, y);
    // Rest box: without the auto-hide slide.
    if (instance.slideRoot != nullptr) {
      x -= instance.slideRoot->x();
      y -= instance.slideRoot->y();
    }
    const std::array<int, 4> box{static_cast<int>(std::lround(x)), static_cast<int>(std::lround(y)),
                                 static_cast<int>(std::lround(area->width())),
                                 static_cast<int>(std::lround(area->height()))};
    for (const auto& window : shell::dock::windowsForDockItem(*m_platform, instance.snapshot.items[i], nullptr)) {
      if (window.identifier.empty()) {
        continue;
      }
      sent[window.identifier] = box;
      const auto it = m_sentRects.find(window.identifier);
      if (it != m_sentRects.end() && it->second == box) {
        continue;
      }
      (void)instance.dsk->windowIcon(window.identifier, box[0], box[1], box[2], box[3]);
      kLog.debug("window_icon {} {} {} {} {}", window.appId, box[0], box[1], box[2], box[3]);
    }
  }
  m_sentRects = std::move(sent);
}

void Dock::updateVisuals(shell::dock::DockInstance& instance) {
  assertDockInitialized(m_platform, m_config, m_renderContext);

  shell::dock::updateVisuals(
      instance,
      {
          .model =
              {
                  .config = *m_config,
              },
          .renderContext = *m_renderContext,
          .iconResolver = m_iconResolver,
          .activities = m_activities,
      },
      instance.snapshot
  );
}

void Dock::updateHoverZoomPointer(shell::dock::DockInstance& instance, float sceneX, float sceneY) {
  assertDockInitialized(m_platform, m_config, m_renderContext);
  if (!instance.config.magnification || instance.row == nullptr) {
    return;
  }

  if (!shell::dock::syncHoverPointerFromScene(instance, instance.config, sceneX, sceneY)) {
    shell::dock::clearHoverZoom(instance, instance.snapshot);
    return;
  }

  if (instance.surface == nullptr) {
    return;
  }
  instance.surface->requestFrameTick();
  instance.surface->requestRedraw();
}

void Dock::clearHoverZoomPointer(shell::dock::DockInstance& instance) {
  if (m_config == nullptr || m_renderContext == nullptr || !instance.config.magnification) {
    instance.hoverPointerValid = false;
    return;
  }

  shell::dock::clearHoverZoom(instance, instance.snapshot);
}

// ── Private: item context menu (right-click) ──────────────────────────────────

void Dock::beginDrag(shell::dock::DockInstance& instance, std::size_t index, float mainPos) {
  if (m_config == nullptr
      || !shell::dock::dragTransition(instance.drag.phase, shell::dock::DragEvent::Begin).has_value()) {
    return;
  }

  const auto& cfg = instance.config;
  if (index >= cfg.pinned.size()) {
    return;
  }

  instance.drag.apply(shell::dock::DragEvent::Begin);
  instance.drag.sourceIndex = index;
  instance.drag.currentMain = mainPos;
  instance.drag.targetIndex = shell::dock::computeDragTargetIndex(instance, cfg, mainPos);

  shell::dock::dismissDockTooltip();
  shell::dock::applyDragVisuals(instance, cfg);
  if (instance.surface != nullptr) {
    instance.surface->requestRedraw();
  }
}

void Dock::updateDrag(shell::dock::DockInstance& instance, float mainPos) {
  if (m_config == nullptr || !instance.drag.active()) {
    return;
  }

  const auto& cfg = instance.config;
  instance.drag.currentMain = mainPos;
  const std::size_t nextTarget = shell::dock::computeDragTargetIndex(instance, cfg, mainPos);
  if (nextTarget != instance.drag.targetIndex) {
    instance.drag.targetIndex = nextTarget;
  }

  shell::dock::applyDragVisuals(instance, cfg);
  if (instance.surface != nullptr) {
    instance.surface->requestRedraw();
  }
}

void Dock::endDrag(shell::dock::DockInstance& instance, bool commit) {
  if (!shell::dock::dragTransition(instance.drag.phase, shell::dock::DragEvent::End).has_value()) {
    return;
  }

  instance.drag.holdTimer.stop();
  const bool wasActive = instance.drag.phase == shell::dock::DragPhase::Active;
  const std::size_t sourceIndex = instance.drag.sourceIndex;
  const std::size_t targetIndex = instance.drag.targetIndex;
  instance.drag.apply(shell::dock::DragEvent::End);
  instance.drag.clearPayload();
  instance.suppressItemClick = true;

  if (m_config == nullptr) {
    return;
  }

  const auto& cfg = instance.config;
  if (!wasActive) {
    return;
  }
  std::size_t insertAt = std::min(targetIndex, cfg.pinned.size());
  if (insertAt > sourceIndex) {
    --insertAt;
  }
  const bool reordered = commit && sourceIndex < cfg.pinned.size() && insertAt != sourceIndex;
  const float pitch = static_cast<float>(cfg.iconSize + shell::dock::dockItemSpacing(cfg));
  const float landing =
      reordered ? (static_cast<float>(insertAt) - static_cast<float>(sourceIndex)) * pitch : 0.0F;
  shell::dock::releaseDragVisuals(instance, cfg, sourceIndex, landing, reordered);
  if (instance.surface != nullptr) {
    instance.surface->requestRedraw();
  }
  if (!reordered) {
    return;
  }

  std::vector<std::string> pinnedList = cfg.pinned;
  std::string moved = std::move(pinnedList[sourceIndex]);
  pinnedList.erase(pinnedList.begin() + static_cast<std::ptrdiff_t>(sourceIndex));
  pinnedList.insert(pinnedList.begin() + static_cast<std::ptrdiff_t>(insertAt), std::move(moved));
  auto path = dockPinnedOverridePath(instance);
  DeferredCall::callLaterIfAlive(
      m_alive,
      [this, dropped = &instance, sourceIndex, path = std::move(path), pinnedList = std::move(pinnedList)] mutable {
        if (m_config == nullptr || m_config->setOverride(path, std::move(pinnedList))) {
          return;
        }
        // The new order was not saved, so no rebuild follows: the icons go home.
        const auto it = std::ranges::find(m_instances, dropped, [](const auto& owned) { return owned.get(); });
        if (it != m_instances.end()) {
          shell::dock::releaseDragVisuals(**it, (*it)->config, sourceIndex, 0.0F, false);
        }
      }
  );
}

void Dock::finishPreviewHandoff() {
  if (!m_pendingPreviewHandoff) {
    return;
  }
  m_pendingPreviewHandoff = false;
  if (m_preview != nullptr) {
    m_preview->close();
  }
}

void Dock::closeItemMenu() {
  finishPreviewHandoff();
  shell::dock::DockInstance* owner = m_popupOwnerInstance;
  m_popupOwnerInstance = nullptr;
  m_itemMenu.reset();
  if (owner == nullptr) {
    return;
  }

  // Resync hover after grab dismiss — Leave is often missing while the menu is open.
  const wl_surface* ownerSurface = owner->surface != nullptr ? owner->surface->wlSurface() : nullptr;
  owner->pointerInside = m_platform != nullptr
      && ownerSurface != nullptr
      && m_platform->hasPointerPosition()
      && m_platform->lastPointerSurface() == ownerSurface;

  if (owner->pointerInside) {
    const auto sx = static_cast<float>(m_platform->lastPointerX());
    const auto sy = static_cast<float>(m_platform->lastPointerY());
    owner->inputDispatcher.pointerEnter(sx, sy, m_platform->lastInputSerial());
    m_hoveredInstance = owner;
    updateHoverZoomPointer(*owner, sx, sy);
  } else {
    clearHoverZoomPointer(*owner);
    owner->inputDispatcher.pointerLeave();
    if (m_hoveredInstance == owner) {
      m_hoveredInstance = nullptr;
    }
  }

  if (owner->surface != nullptr) {
    owner->surface->requestRedraw();
  }

  hideAfterPopup(*owner);
}

bool Dock::popupHolds(const shell::dock::DockInstance& instance) const {
  return m_popupOwnerInstance == &instance
      || (m_previewInstance == &instance && m_preview != nullptr && m_preview->isOpen());
}

void Dock::hideAfterPopup(shell::dock::DockInstance& instance) {
  if (instance.pointerInside
      || m_config == nullptr
      || m_platform == nullptr
      || instance.visibility.aside()
      || instance.hideOpacity <= 0.0F
      || shell::chromeReservesEdge(instance.config.hide)) {
    return;
  }
  const bool shown =
      shell::dock::dockShouldShow(instance, *m_platform, shadowSettings(m_config->config()), popupHolds(instance));
  instance.shown = shown;
  if (!shown) {
    shell::dock::startHideFadeOut(instance);
  }
}

bool Dock::launchOriginCurrent(const shell::dock::LaunchObservation& launch) const {
  if (!m_launchFocus.current({launch.attempt->id}) || m_overlayDisplaySuppressed) return false;
  const auto& outputs = m_platform->outputs();
  const auto it = std::ranges::find(outputs, launch.output, &WaylandOutput::name);
  return it != outputs.end() && it->output != nullptr
      && launch.originCurrent(m_platform->wayland().activationSerial(), activeWorkspaceId(*m_platform, it->output),
                              m_platform->focusedCompositorWindowId());
}

void Dock::scheduleLaunchDeadline() {
  if (m_launches.empty()) {
    m_launchTimer.stop();
    return;
  }
  // Insertion order is deadline order. Compositor changes drive normal completion;
  // one wake handles even a silent worker, bus, application or compositor.
  const auto delay = m_launches.front().attempt->deadline - std::chrono::steady_clock::now();
  m_launchTimer.start(std::chrono::ceil<std::chrono::milliseconds>(delay), [this] { tryFulfillPendingLaunchFocus(); });
}

void Dock::tryFulfillPendingLaunchFocus() {
  if (m_platform == nullptr || m_launches.empty()) return;
  using Result = shell::dock::LaunchObservation::Result;
  using Stage = desktop_entry_launch::Attempt::Stage;
  const auto now = std::chrono::steady_clock::now();
  const auto focused = m_platform->focusedCompositorWindowId();
  std::vector<std::pair<std::string, Result>> notices;
  std::vector<std::uint64_t> claims;
  std::optional<std::pair<std::shared_ptr<desktop_entry_launch::Attempt>, ToplevelInfo>> joined;
  std::erase_if(m_launches, [&](auto& launch) {
    const bool current = launchOriginCurrent(launch);
    if (!current) launch.attempt->retired = true;
    const auto windows = shell::dock::windowsForDockItem(*m_platform, launch.idLower, launch.wmClassLower, nullptr);
    if (launch.attempt->stage == Stage::Join && current && now < launch.attempt->deadline) {
      const auto& outputs = m_platform->outputs();
      const auto output = std::ranges::find(outputs, launch.output, &WaylandOutput::name);
      if (output != outputs.end()) {
        const auto candidates = shell::dock::windowsForDockItem(*m_platform, launch.idLower, launch.wmClassLower,
                                                               launch.localOnly ? output->output : nullptr);
        if (candidates.size() == 1 && launch.canResolveJoin(candidates.front(), current, now)) {
          launch.exactTarget = candidates.front().identifier;
          launch.attempt->stage = Stage::Focus;
          if (focused != launch.exactTarget) joined.emplace(launch.attempt, candidates.front());
        }
      }
    }
    const auto result = launch.observe(windows, focused, claims, now);
    if (result == Result::Waiting) return false;
    if (result != Result::Focused && result != Result::Presented) {
      const auto stage = launch.attempt->stage.load();
      // Background/tray entries need not open a window. Files always does.
      if ((launch.exact && launch.expectWindow) || stage == Stage::NotSent || stage == Stage::Unconfirmed) {
        kLog.warn("dock launch {} for '{}' did not confirm focus (stage {})", launch.attempt->id,
                  launch.idLower, static_cast<int>(stage));
        notices.emplace_back(launch.app, result);
      }
    }
    return true;
  });
  for (auto& launch : m_launches) {
    launch.previous.insert(launch.previous.end(), claims.begin(), claims.end());
  }
  scheduleLaunchDeadline();
  if (joined && !joined->first->retired
      && m_platform->activateToplevelInfo(joined->second) != compositors::WindowActionResult::Submitted) {
    joined->first->stage = Stage::Unconfirmed;
  }
  for (const auto& [app, result] : notices) {
    notify::info(
        "Andromeda", app, i18n::tr(result == Result::Unfocused ? "dock.launch-unfocused" : "dock.launch-unconfirmed"),
        NoticeTarget::Nothing{}
    );
  }
}

void Dock::activateOrLaunchItem(shell::dock::DockInstance& instance, const shell::dock::DockItemAction& action) {
  assertDockInitialized(m_platform, m_config, m_renderContext);
  pruneCachedToplevelHandles();
  using enum compositors::WindowActionResult;
  using Attempt = desktop_entry_launch::Attempt;
  for (const auto& outstanding : m_launches) outstanding.attempt->retired = true;
  const auto ticket = m_launchFocus.begin();
  const auto* origin = m_platform->findOutputByWl(instance.output);
  shell::dock::LaunchObservation launch{
      .attempt = std::make_shared<Attempt>(ticket.id, Attempt::Clock::now() + std::chrono::seconds(8)),
      .app = action.entry.name.empty() ? action.entry.id : action.entry.name,
      .idLower = action.windowLookupIdLower,
      .wmClassLower = action.windowLookupWmClassLower,
      .output = origin ? origin->name : 0,
      .serial = m_platform->wayland().activationSerial(),
      .workspace = activeWorkspaceId(*m_platform, instance.output),
      .initialFocus = m_platform->focusedCompositorWindowId(),
      .expectWindow = action.entry.id == "dev.andromeda.Files",
      .exact = m_platform->hasExactWindowIdentity(),
      .localOnly = shell::dock::dockFilterOutput(instance.config, instance.output) != nullptr,
  };
  const auto startObservation = [&] {
    m_launches.push_back(launch);
    if (!m_launchTimer.active()) scheduleLaunchDeadline();
  };
  const auto unconfirmed = [&] {
    notify::info("Andromeda", launch.app, i18n::tr("dock.launch-unconfirmed"), NoticeTarget::Nothing{});
  };
  const auto candidates = [&] {
    return shell::dock::windowsForDockItem(*m_platform, launch.idLower, launch.wmClassLower,
        shell::dock::dockFilterOutput(instance.config, instance.output));
  };
  auto windows = candidates();
  const auto active = m_platform->activeToplevel();
  std::string preferredIdentifier;
  if (const auto it = m_lastActiveIdentifierByAppIdLower.find(action.idLower);
      it != m_lastActiveIdentifierByAppIdLower.end()) {
    preferredIdentifier = it->second;
  }

  auto* preferredHandle = [&] -> zwlr_foreign_toplevel_handle_v1* {
    const auto it = m_lastActiveHandleByAppIdLower.find(action.idLower);
    return it != m_lastActiveHandleByAppIdLower.end() ? it->second : nullptr;
  }();

  const auto focusedCompositorWindowId = m_platform->focusedCompositorWindowId();
  const std::string_view focusedCompositorWindowIdView =
      focusedCompositorWindowId.has_value() ? std::string_view(*focusedCompositorWindowId) : std::string_view{};
  // Re-resolve once on a definitive "unknown window: <exact id>" reply. An IPC timeout, a
  // partial join or a rejected minimize is not permission to create another instance.
  auto& missing = launch.missing;
  while (!windows.empty()) {
    const auto* target = windows.size() == 1 ? &windows.front()
        : nextActivatableWindow(windows, active, focusedCompositorWindowIdView, preferredIdentifier, preferredHandle);
    if (target == nullptr) return unconfirmed();
    const auto result = windows.size() == 1 && missing.empty()
        ? m_platform->activateOrMinimizeToplevelInfo(*target) : m_platform->activateToplevelInfo(*target);
    if (result == Minimized) return;
    if (result == Submitted) {
      if (launch.expectWindow && target->exactIdentity && target->identifier != launch.initialFocus) {
        launch.exactTarget = target->identifier;
        launch.attempt->stage = Attempt::Stage::Focus;
        startObservation();
      }
      return;
    }
    if (result != Missing || !target->exactIdentity) return unconfirmed();
    missing.push_back(target->identifier);
    windows = candidates();
    std::erase_if(windows, [&](const auto& w) { return std::ranges::contains(missing, w.identifier); });
    if (!windows.empty() && missing.size() == 2) return unconfirmed();
  }

  if (launch.exact) {
    std::vector<std::string> ext, ipc;
    for (const auto& w : m_platform->wayland().extWindowsForApp(launch.idLower, launch.wmClassLower)) {
      ext.push_back(w.identifier);
    }
    for (const auto& w : m_platform->workspaceWindowAssignments()) {
      if (app_identity::matchesLower(StringUtils::toLower(w.appId), launch.idLower, launch.wmClassLower, {}))
        ipc.push_back(w.windowId);
    }
    launch.recordPartial(ext, ipc);
    if (!launch.partial.empty()) {
      // Recheck on compositor publication; never Exec or focus by app-id on a partial join.
      launch.attempt->stage = Attempt::Stage::Join;
      startObservation();
      return;
    }
  }
  // Existing windows on another output must not count as a new map.
  for (const auto& window : shell::dock::windowsForDockItem(*m_platform, launch.idLower, launch.wmClassLower, nullptr)) {
    launch.previous.push_back(window.order);
  }
  startObservation();
  m_platform->prepareAppLaunchOnOutput(instance.output);
  if (instance.clickedItem != nullptr && instance.dsk != nullptr) {
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(instance.clickedItem, x, y);
    (void)instance.dsk->launchFrom(
        static_cast<int>(std::lround(x)), static_cast<int>(std::lround(y)),
        static_cast<int>(std::lround(instance.clickedItem->width())),
        static_cast<int>(std::lround(instance.clickedItem->height()))
    );
  }
  launchWithDockToken(*m_platform, *m_config, action.entry,
      [this, alive = std::weak_ptr(m_alive), launch, entry = action.entry](auto options) {
        if (alive.expired()) return;
        if (launch.attempt->retired || !launchOriginCurrent(launch)) {
          launch.attempt->stage = Attempt::Stage::NotSent;
          return;
        }
        options.attempt = launch.attempt;
        if (!desktop_entry_launch::launchEntry(entry, options)) {
          launch.attempt->stage = Attempt::Stage::NotSent;
          tryFulfillPendingLaunchFocus();
        }
      });
}

void Dock::openItemMenu(shell::dock::DockInstance& instance, const shell::dock::DockItemAction& action) {
  assertDockInitialized(m_platform, m_config, m_renderContext);

  closeItemMenu();
  // Without xdg-shell no menu opens, so nothing may take the preview's input or timers for a hand-off.
  if (!m_platform->hasXdgShell()) {
    return;
  }
  // Wait for the incoming menu's first submitted frame before fading the preview out.
  m_previewOpenTimer.stop();
  m_previewCloseTimer.stop();
  const bool handoff = m_previewInstance == &instance && m_preview != nullptr && m_preview->isOpen();
  if (handoff) {
    m_preview->releaseInput();
  } else if (m_preview != nullptr) {
    m_preview->close();
  }

  m_popupOwnerInstance = &instance;
  m_pendingPreviewHandoff = handoff;

  auto windows = shell::dock::windowsForDockItem(
      *m_platform, action.windowLookupIdLower, action.windowLookupWmClassLower,
      shell::dock::dockFilterOutput(instance.config, instance.output)
  );
  const std::string entryId = action.entry.id;
  const std::string entryWorkingDir = action.entry.workingDir;
  const bool entryTerminal = action.entry.terminal;
  const DesktopEntry entryForPin = action.entry;
  const auto pinnedPath = dockPinnedOverridePath(instance);

  shell::dock::DockMenuCallbacks callbacks{
      .closeWindow =
          [this, windows](std::size_t windowIndex) {
            if (windowIndex < windows.size()) {
              m_platform->closeToplevelInfo(windows[windowIndex]);
            }
          },
      .launchAction =
          [this, entryId, entryWorkingDir, entryTerminal, entryForPin,
           output = instance.output](const DesktopAction& desktopAction) {
            m_platform->prepareAppLaunchOnOutput(output);
            launchWithDockToken(
                *m_platform, *m_config, entryForPin,
                [desktopAction, entryId, entryWorkingDir, entryTerminal](auto options) {
                  (void)desktop_entry_launch::launchAction(
                      desktopAction, entryId, entryWorkingDir, entryTerminal, options
                  );
                }
            );
          },
      .setEntryPinned =
          [this, entryForPin, pinnedPath](bool pinned) {
            if (m_config == nullptr) {
              return;
            }
            std::vector<std::string> pinnedList = dockPinnedAt(dockSettings(m_config->config()), pinnedPath);
            if (shell::dock::pinned_apps::setEntryPinned(pinnedList, entryForPin, pinned)) {
              (void)m_config->setOverride(pinnedPath, std::move(pinnedList));
            }
          },
      .alwaysFastGraphics = desktop_entry_launch::startsOnFastGraphics(action.entry),
      .openOnFastGraphics =
          [this, entryForPin, output = instance.output] {
            m_platform->prepareAppLaunchOnOutput(output);
            launchWithDockToken(*m_platform, *m_config, entryForPin, [entryForPin](auto options) {
              options.fastGraphics = true;
              (void)desktop_entry_launch::launchEntry(entryForPin, options);
            });
          },
      .setAlwaysFastGraphics =
          [entryForPin](bool fast) { desktop_entry_launch::setStartsOnFastGraphics(entryForPin, fast); },
      .closeMenu = [this] { closeItemMenu(); },
      .onFirstPresent = [this] { finishPreviewHandoff(); },
  };
  LinkService* link = m_link ? m_link() : nullptr;
  const LinkDevice* phone = link != nullptr ? phone::primary(*link) : nullptr;
  const std::string package{app_handoff::androidPackage(entryId)};
  if (phone != nullptr && phone->connected && !package.empty() && !windows.empty()) {
    callbacks.phone = phone->name;
    callbacks.continueOnPhone = [this, id = phone->id, package, name = action.entry.name] {
      if (LinkService* target = m_link(); target != nullptr) {
        target->continueOnPhone(id, package, name);
      }
    };
  }

  const auto& models = instance.snapshot.items;
  const auto model = std::ranges::find(models, action.idLower, &shell::dock::DockItemModel::idLower);
  const auto index = static_cast<std::size_t>(model - models.begin());
  const InputArea* area = index < instance.items.size() ? instance.items[index].area : nullptr;
  m_itemMenu = shell::dock::createItemMenu(
      *m_platform, *m_config, *m_renderContext, instance.surface.get(), instance.output, menuPlace(instance, area),
      instance.config, action.entry, windows, callbacks
  );
  if (m_itemMenu == nullptr) {
    closeItemMenu();
  }
}

namespace {
  std::filesystem::path trashFilesDir() { return std::filesystem::path(FileUtils::expandXdgBaseDir("$XDG_DATA_HOME")) / "Trash/files"; }

  bool trashHasFiles() {
    std::error_code ec;
    std::filesystem::directory_iterator it(trashFilesDir(), ec);
    return !ec && it != std::filesystem::directory_iterator{};
  }
} // namespace

void Dock::setFileOps(DesktopFileOps* ops, DirectoryWatcher* watcher) {
  m_fileOps = ops;
  m_trashAccess.open = nullptr;
  m_trashAccess.put = nullptr;
  if (ops != nullptr) {
    m_trashAccess.open = [this](wl_output* output) { openTrash(output); };
    m_trashAccess.put = [this](const auto& paths, DropTarget::Done done) {
      if (m_fileOps == nullptr || !m_fileOps->trash(paths, done)) {
        done(false);
      }
    };
  }
  if (ops != nullptr && watcher != nullptr) {
    // A watch needs the folder; the Trash spec lets any client create it, owner-only.
    const std::filesystem::path files = trashFilesDir();
    std::error_code ec;
    std::filesystem::create_directories(files, ec);
    std::filesystem::permissions(files.parent_path(), std::filesystem::perms::owner_all, ec);
    m_trashFull = m_trashAccess.full = trashHasFiles();
    watcher->watch(files, [this](DirectoryWatcher::Event, const std::string&, const std::string&) { onTrashChanged(); });
  }
  if (!m_instances.empty()) {
    reload();
  }
}

void Dock::onTrashChanged() {
  const bool full = trashHasFiles();
  if (full == m_trashFull) {
    return;
  }
  m_trashFull = m_trashAccess.full = full;
  if (m_trashAccess.changed) {
    m_trashAccess.changed();
  }
  for (auto& inst : m_instances) {
    inst->trashFull = full;
    shell::dock::applyTrashIcon(*inst);
  }
}

void Dock::openDockMenu(shell::dock::DockInstance& instance, bool onTrash) {
  assertDockInitialized(m_platform, m_config, m_renderContext);
  closeItemMenu();
  if (!m_platform->hasXdgShell()) {
    return;
  }
  m_popupOwnerInstance = &instance;
  // The rebuild after the write replaces the instance: capture what the callbacks need by value.
  std::vector<std::string> showTrashPath = instance.trashOverridden && !instance.monitorOverrideTable.empty()
      ? std::vector<std::string>{"dock", "monitor", instance.monitorOverrideTable, "show_trash"}
      : std::vector<std::string>{"dock", "show_trash"};
  shell::dock::DockOwnMenuCallbacks callbacks{
      .openSettings = [] { PanelManager::instance().openSettingsWindow("dock", true); },
      .closeMenu = [this] { closeItemMenu(); },
  };
  if (onTrash) {
    callbacks.openTrash = [this, output = instance.output] { openTrash(output); };
    callbacks.hideTrash = [this, path = std::move(showTrashPath)] { (void)m_config->setOverride(path, false); };
  }
  m_itemMenu = shell::dock::createDockMenu(
      *m_platform, *m_config, *m_renderContext, instance.surface.get(), instance.output,
      menuPlace(instance, onTrash ? instance.trash.area : instance.launcherArea), callbacks
  );
  if (m_itemMenu == nullptr) {
    m_popupOwnerInstance = nullptr;
  }
}

void Dock::openTrash(wl_output* output) {
  const auto& entries = desktopEntries();
  const auto entry = std::ranges::find(entries, std::string("dev.andromeda.Files"), &DesktopEntry::id);
  if (entry == entries.end()) {
    return;
  }
  const auto action = std::ranges::find(entry->actions, std::string_view("trash"), &DesktopAction::id);
  if (action == entry->actions.end()) {
    return;
  }
  m_platform->prepareAppLaunchOnOutput(output);
  launchWithDockToken(
      *m_platform, *m_config, *entry,
      [action = *action, id = entry->id, dir = entry->workingDir, terminal = entry->terminal](auto options) {
        (void)desktop_entry_launch::launchAction(action, id, dir, terminal, options);
      }
  );
}

void Dock::registerIpc(IpcService& ipc) {
  ipc.bind(noctalia::cli::msg::dockShow, [this](const std::string&) -> std::string {
    if (m_config)
      setDockEnabled(*m_config, true);
    return "ok\n";
  });

  ipc.bind(noctalia::cli::msg::dockHide, [this](const std::string&) -> std::string {
    if (m_config)
      setDockEnabled(*m_config, false);
    return "ok\n";
  });

  ipc.bind(noctalia::cli::msg::dockToggle, [this](const std::string&) -> std::string {
    if (m_config)
      setDockEnabled(*m_config, !dockSettings(m_config->config()).enabled);
    return "ok\n";
  });

  ipc.bind(noctalia::cli::msg::dockReload, [this](const std::string&) -> std::string {
    reload();
    return "ok\n";
  });

  ipc.bind(noctalia::cli::msg::dockState, [this](const std::string&) -> std::string {
    std::string out;
    for (const auto& inst : m_instances) {
      const auto workspaces = m_platform->workspaces(inst->output);
      const auto active = std::ranges::find_if(workspaces, [](const Workspace& w) { return w.active; });
      const auto unminimized = m_platform->hasUnminimizedToplevels(inst->output);
      const WaylandOutput* wlOut = m_platform->findOutputByWl(inst->output);
      const auto restRect = shell::dock::dockRestPanelRect(*inst, shadowSettings(m_config->config()));
      const bool covered = shell::chromeCovered(restRect, shell::chromeWindowRects(*m_platform, inst->output));
      const bool overview =
          m_platform->hasOverviewState() && m_platform->isOverviewOpen() && !m_platform->overviewStepsChromeAside();
      const bool wantsShown = shell::chromeShown(
          inst->config.hide,
          shell::ChromeHidingFacts{
              .covered = covered,
              .pointerInside = inst->pointerInside || inst->heldFromBar,
              .held = m_popupOwnerInstance == inst.get(),
              .overview = overview,
          }
      );
      out += std::format(
          "{} hide={} covered={} shown={} wantsShown={} pointerInside={} held={} overview={} hideOpacity={:.2f} "
          "mode={} aside={} overviewOpen={} unminimized={} active={}\n",
          wlOut != nullptr ? wlOut->connectorName : std::string("?"), enumToKey(kChromeHidings, inst->config.hide),
          covered, inst->shown, wantsShown, inst->pointerInside || inst->heldFromBar,
          m_popupOwnerInstance == inst.get(), overview,
          inst->hideOpacity, static_cast<int>(inst->visibility.mode()), inst->visibility.aside(),
          m_platform->hasOverviewState() && m_platform->isOverviewOpen(),
          unminimized.has_value() ? (*unminimized ? "yes" : "no") : "unknown",
          active == workspaces.end() ? std::string("none")
                                     : std::format("id={} name={} index={} occupied={}", active->id, active->name,
                                                   active->index, active->occupied)
      );
      for (const auto& w : workspaces) {
        out += std::format("  ws id={} name={} index={} active={} occupied={}\n", w.id, w.name, w.index, w.active,
                           w.occupied);
      }
      for (const auto& a : m_platform->workspaceWindowAssignments(inst->output)) {
        out += std::format("  win {} app={} ws={} minimized={}\n", a.windowId, a.appId, a.workspaceKey,
                           a.minimizeState.has_value() ? (a.minimizeState->minimized ? "yes" : "no") : "unknown");
      }
    }
    return out.empty() ? "no dock\n" : out;
  }, IpcService::HandlerOptions{.actionEditorVisibility = IpcService::ActionEditorVisibility::Hidden});
}

void Dock::onItemHover(shell::dock::DockInstance& instance, InputArea* area) {
  const auto item = std::ranges::find_if(instance.items, [&](const auto& view) { return area != nullptr && view.area == area; });
  const auto index = static_cast<std::size_t>(item - instance.items.begin());
  if (m_popupOwnerInstance != nullptr) {
    return; // Also covers the synchronous setup before m_itemMenu is assigned.
  }
  const bool known = item != instance.items.end() && index < instance.snapshot.items.size();
  launch_files::expect(known && !instance.snapshot.items[index].running ? instance.snapshot.items[index].entry.id : std::string{});
  if (known && instance.snapshot.items[index].running) {
    m_previewCloseTimer.stop();
    const std::string idLower = instance.snapshot.items[index].idLower;
    // An open popover follows the pointer to the next app at once; the first one waits 400 ms.
    if (m_preview != nullptr && m_preview->isOpen()) {
      openItemPreview(&instance, idLower);
      return;
    }
    m_previewOpenTimer.start(std::chrono::milliseconds(400), [this, inst = &instance, idLower] {
      openItemPreview(inst, idLower);
    });
    return;
  }
  m_previewOpenTimer.stop();
  if (m_preview != nullptr && m_preview->isOpen()) {
    closePreviewSoon(kPreviewCloseGrace);
  }
}

void Dock::closePreviewSoon(std::chrono::milliseconds grace) {
  m_previewCloseTimer.start(grace, [this] {
    if (m_preview != nullptr && !m_preview->pointerInside()) {
      m_preview->close();
    }
  });
}

void Dock::dragOver(shell::dock::DockInstance& instance, const DragPoint* at) {
  const auto index = at != nullptr ? shell::dock::itemAt(instance, at->x, at->y) : std::nullopt;
  const auto* item = index.has_value() && *index < instance.snapshot.items.size()
          && instance.snapshot.items[*index].stack == shell::dock::Stack::None
      ? &instance.snapshot.items[*index]
      : nullptr;
  if (m_preview != nullptr && m_preview->isOpen()) {
    if (item != nullptr && m_preview->key() == item->idLower) {
      m_previewCloseTimer.stop();
    } else if (!m_previewCloseTimer.active()) {
      closePreviewSoon(kDragCloseGrace);
    }
  }
  // An app that is not open starts for files only: a tab or a piece of text on its way past should not start one.
  if (item == nullptr || (!item->running && !std::ranges::contains(at->mimes, uri::kUriListMime))) {
    m_dragHold.end();
    return;
  }
  m_dragHold.over(
      item->idLower, item->running ? shell::kHoldRaise : shell::kHoldStart,
      [this, inst = &instance, idLower = item->idLower] { openHeldItem(inst, idLower); }
  );
}

void Dock::openHeldItem(shell::dock::DockInstance* instance, const std::string& idLower) {
  if (!std::ranges::any_of(m_instances, [&](const auto& owned) { return owned.get() == instance; })) {
    return;
  }
  const auto model = std::ranges::find(instance->snapshot.items, idLower, &shell::dock::DockItemModel::idLower);
  if (model == instance->snapshot.items.end()) {
    return;
  }
  const auto windows = shell::dock::windowsForDockItem(
      *m_platform, *model, shell::dock::dockFilterOutput(instance->config, instance->output)
  );
  kLog.debug("drag held on {}: {} windows", idLower, windows.size());
  if (windows.size() > 1) {
    updateItemPreview(*instance, idLower);
  } else if (!windows.empty()) {
    (void)m_platform->activateToplevelInfo(windows.front());
  } else if (!model->running) {
    m_platform->prepareAppLaunchOnOutput(instance->output);
    launchWithDockToken(*m_platform, *m_config, model->entry, [entry = model->entry](auto options) {
      (void)desktop_entry_launch::launchEntry(entry, options);
    });
  }
}

void Dock::openItemPreview(shell::dock::DockInstance* instance, const std::string& idLower) {
  const bool live = std::ranges::any_of(m_instances, [&](const auto& owned) { return owned.get() == instance; });
  if (!live || m_popupOwnerInstance != nullptr || !instance->pointerInside || instance->surface == nullptr || m_renderContext == nullptr
      || m_config == nullptr) {
    return;
  }
  const auto& models = instance->snapshot.items;
  const auto model = std::ranges::find(models, idLower, &shell::dock::DockItemModel::idLower);
  const auto index = static_cast<std::size_t>(model - models.begin());
  if (model != models.end() && index < instance->items.size() && instance->items[index].area != nullptr
      && instance->inputDispatcher.hoveredArea() != instance->items[index].area) {
    return; // An expired hover timer must not retarget a newer preview.
  }
  updateItemPreview(*instance, idLower);
}

// Shows, updates or closes the preview of `idLower` on `instance` from its current windows.
void Dock::updateItemPreview(shell::dock::DockInstance& dock, const std::string& idLower) {
  shell::dock::DockInstance* instance = &dock;
  if (instance->surface == nullptr || m_renderContext == nullptr || m_config == nullptr) {
    return;
  }
  const auto& models = instance->snapshot.items;
  const auto model = std::ranges::find(models, idLower, &shell::dock::DockItemModel::idLower);
  const auto index = static_cast<std::size_t>(model - models.begin());
  if (model == models.end() || index >= instance->items.size() || instance->items[index].area == nullptr) {
    if (m_preview != nullptr) {
      m_preview->close();
    }
    return;
  }
  auto* layerSurface = m_platform->layerSurfaceFor(instance->surface->wlSurface());
  auto windows = shell::dock::windowsForDockItem(
      *m_platform, *model, shell::dock::dockFilterOutput(instance->config, instance->output)
  );
  const bool previewOpen = m_preview != nullptr && m_preview->isOpen();
  switch (shell::dock::previewAction(
      layerSurface != nullptr, previewOpen && m_previewInstance == instance && m_preview->key() == idLower,
      previewOpen ? &m_preview->windows() : nullptr, windows
  )) {
  case shell::dock::PreviewAction::Close:
    if (m_preview != nullptr) {
      m_preview->close();
    }
    return;
  case shell::dock::PreviewAction::Keep:
    return;
  case shell::dock::PreviewAction::Show:
    break;
  }
  m_previewInstance = instance;
  if (m_preview == nullptr) {
    m_preview = std::make_unique<TaskbarPreview>(*m_platform, *m_config, *m_renderContext);
    m_preview->setOnClosed([this] {
      if (m_previewInstance != nullptr) {
        hideAfterPopup(*m_previewInstance);
      }
    });
    m_preview->setOnPointerLeave([this] {
      closePreviewSoon(kPreviewCloseGrace);
    });
  }
  TooltipManager::instance().onHoverChange(nullptr, nullptr, OutputId::None);
  constexpr int kIcon = 16;
  const auto describe = [this, models](const std::string& appId) {
    const std::string lower = StringUtils::toLower(appId);
    const auto owner = std::ranges::find_if(models, [&](const auto& m) {
      return m.idLower == lower || m.windowLookupIdLower == lower;
    });
    if (owner == models.end()) {
      return std::pair<ResolvedIcon, std::string>{{.path = m_iconResolver.resolve(appId, kIcon)}, appId};
    }
    return std::pair<ResolvedIcon, std::string>{
        {.path = m_iconResolver.resolve(owner->entry.icon, kIcon)}, owner->entry.name.empty() ? appId : owner->entry.name
    };
  };
  m_preview->open({
      .parent = layerSurface,
      .output = instance->output,
      .anchor = iconRect(*instance->items[index].area),
      .barPosition = std::string(shell::dock::dockEdgeKey(instance->config.position)),
      .key = idLower,
      .windows = std::move(windows),
      .icon = {.path = m_iconResolver.resolve(model->entry.icon, kIcon)},
      .describeApp = describe,
      .contentScale = std::max(0.1F, accessibilitySettings(m_config->config()).uiScale),
  });
}
