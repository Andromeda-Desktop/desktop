#include "bar/bar_widget_config.h"
#include "scripting/plugins_config.h"
#include "shell/bar/bar.h"
#include "widgets/plugin_setting_specs.h"

#include "shell/bar/bar_internal.h"
#include "compositors/compositor_platform.h"
#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "config/locale_settings.h"
#include "config/shadow_settings.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "core/process/process.h"
#include "core/scoped_timer.h"
#include "core/timer_manager.h"
#include "core/ui_phase.h"
#include "dock/dock_in_panel.h"
#include "idle/idle_inhibitor.h"
#include "ipc/ipc_arg_parse.h"
#include "ipc/ipc_service.h"
#include "render/render_context.h"
#include "render/scene/input_area.h"
#include "bar/bar_corner_shape.h"
#include "bar/bar_reserved_zone.h"
#include "shell/bar/widget.h"
#include "shell/bar/widget_gesture_defaults.h"
#include "shell/bar/widgets/show_desktop_widget.h"
#include "shell/bar/widgets/stats_widget.h"
#include "shell/bar/widgets/launcher_widget.h"
#include "shell/bar/widgets/clock_widget.h"
#include "shell/bar/widgets/live_pill_widget.h"
#include "shell/bar/widgets/live_places_widget.h"
#include "shell/bar/widgets/plugin_widget.h"
#include "shell/bar/widgets/taskbar_widget.h"
#include "shell/bar/widgets/spacer_widget.h"
#include "shell/bar/widgets/tray_widget.h"
#include "shell/panel/panel_manager.h"
#include "wayland/dsk_surface_client.h"
#include "ui/surface_shadow.h"
#include "shell/tooltip/tooltip_manager.h"
#include "ui/builders.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/string_utils.h"
#include "wayland/wayland_connection.h"
#include "tokens/island_center.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <linux/input-event-codes.h>
#include <optional>
#include <ranges>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <wayland-client-core.h>
#include <wayland-client-protocol.h>

using namespace bar_detail;

namespace {

  constexpr Logger kLog("bar");

} // namespace

namespace {

  constexpr std::chrono::milliseconds kWorkspaceRevealDebounce{80};
  constexpr std::chrono::milliseconds kWorkspacePeekHold{450};

} // namespace

namespace bar_detail {

  [[nodiscard]] std::string activeWorkspaceId(const std::vector<Workspace>& workspaces) {
    for (const auto& workspace : workspaces) {
      if (workspace.active) {
        if (!workspace.id.empty()) {
          return workspace.id;
        }
        if (!workspace.name.empty()) {
          return workspace.name;
        }
        return std::to_string(workspace.index);
      }
    }
    return {};
  }


} // namespace

namespace {

  [[nodiscard]] bool workspaceKeyMatchesAssignment(std::string_view assignmentKey, const Workspace& workspace) {
    if (assignmentKey.empty()) {
      return false;
    }
    if (!workspace.id.empty() && assignmentKey == workspace.id) {
      return true;
    }
    if (!workspace.name.empty() && assignmentKey == workspace.name) {
      return true;
    }
    if (workspace.index > 0 && assignmentKey == std::to_string(workspace.index)) {
      return true;
    }
    return false;
  }


} // namespace

namespace bar_detail {


} // namespace

namespace {

  // Returns true when two bar configs would produce an identical layer-shell
  // surface (same anchor, size, exclusive zone, namespace). When true, an
  // existing BarInstance can be retained on reload and only its widget tree
  // rebuilt — avoiding the screen-shift caused by destroying and recreating
  // the exclusive zone.
  bool barConfigSurfaceFieldsEqual(
      const BarConfig& a, const BarConfig& b, const ShadowStyle&previousShadow,
      const ShadowStyle&nextShadow
  ) {
    const bool sameShadowSurface =
        (!a.shadow && !b.shadow) || ui::surface_shadow::sameSurfaceMetrics(previousShadow, nextShadow);
    return a.name == b.name
        && a.position == b.position
        && a.enabled == b.enabled
        && a.hide == b.hide
        && a.layer == b.layer
        && a.thickness == b.thickness
        && a.scale == b.scale
        // Corner radii feed the concave-corner bulge, which changes the surface size.
        && a.radiusTopLeft == b.radiusTopLeft
        && a.radiusTopRight == b.radiusTopRight
        && a.radiusBottomLeft == b.radiusBottomLeft
        && a.radiusBottomRight == b.radiusBottomRight
        && a.marginEnds == b.marginEnds
        && a.marginEdge == b.marginEdge
        && a.shadow == b.shadow
        && sameShadowSurface
        && a.monitorOverrides == b.monitorOverrides;
  }

  bool barSurfaceOrderRequiresRecreate(const std::vector<BarConfig>& previous, const std::vector<BarConfig>& next) {
    std::vector<std::string> preserved;
    preserved.reserve(previous.size());
    for (const auto& oldBar : previous) {
      const auto it = std::ranges::find(next, oldBar.name, &BarConfig::name);
      if (it != next.end()) {
        preserved.push_back(oldBar.name);
      }
    }

    if (preserved.size() > next.size()) {
      return true;
    }
    for (std::size_t i = 0; i < preserved.size(); ++i) {
      if (next[i].name != preserved[i]) {
        return true;
      }
    }
    return false;
  }


} // namespace


Bar::Bar() : m_transition(transitionHooks()) {}

bool Bar::initialize(const BarServices& services) {
  m_platform = &services.platform;
  m_config = &services.config;
  m_notifications = services.notifications;
  m_tray = services.tray;
  m_audio = services.audio;
  m_easyEffects = services.easyEffects;
  m_upower = services.upower;
  m_sysmon = services.sysmon;
  m_powerProfiles = services.powerProfiles;
  m_network = services.network;
  m_modem = services.modem;
  m_idleInhibitor = services.idleInhibitor;
  m_mpris = services.mpris;
  m_audioSpectrum = services.audioSpectrum;
  m_httpClient = services.httpClient;
  m_weatherService = services.weather;
  m_renderContext = services.renderContext;
  m_nightLight = services.nightLight;
  m_themeService = services.theme;
  m_bluetooth = services.bluetooth;
  m_link = services.link;
  m_brightness = services.brightness;
  m_lockKeys = services.lockKeys;
  m_clipboard = services.clipboard;
  m_fileWatcher = services.fileWatcher;
  m_screenshots = services.screenshots;
  m_scriptApi = services.scriptApi;

  m_services.emplace(services);
  m_widgetFactory = std::make_unique<WidgetFactory>(*m_services);

  m_lastBars = bars(m_config->config());
  m_lastShadow = shadowSettings(m_config->config());
  m_config->addReloadCallback(
      [](const ConfigChangeSet& change) {
        // The time and date format are for clocks without their own; a plugin turned on or off changes which widget
        // types resolve.
        return change.changed<BarSettings>()
            || change.changed<BarWidgets>()
            || change.changed<DockSettings>()
            || change.changed<PluginsConfig>()
            || change.changed<settings::PluginSettings>()
            || change.changed([](const Config& config) {
                 return std::tie(
                     shadowSettings(config), localeSettings(config).timeFormat, localeSettings(config).dateFormat,
                     accessibilitySettings(config).uiScale
                 );
               });
      },
      [this] { reload(); }, "bar"
  );

  return true;
}

void Bar::onSecondTick() {
  // Without a widget that renders seconds, a full bar update once a minute is
  // enough, so skip the other 59 ticks instead of re-laying out every surface.
  const auto minute = std::chrono::floor<std::chrono::minutes>(std::chrono::system_clock::now());
  const bool minuteChanged = minute != m_lastTickMinute;
  m_lastTickMinute = minute;
  for (auto& inst : m_instances) {
    if (inst->surface == nullptr) {
      continue;
    }
    if (!minuteChanged && !instanceWantsSecondTicks(*inst)) {
      continue;
    }
    if (minuteChanged) {
      inst->allWidgetsDirty = true;
    } else {
      for (const auto* list : {&inst->startWidgets, &inst->centerWidgets, &inst->endWidgets}) {
        for (const auto& w : *list) {
          if (w->wantsSecondTicks()) {
            w->markBarUpdateDirty();
          }
        }
      }
    }
    inst->surface->requestUpdateOnly();
  }
}

BarConfig Bar::resolveBar(const BarConfig& base, const WaylandOutput& output) const {
  const Config& config = m_config->config();
  BarConfig resolved = barForOutput(base, output, accessibilitySettings(config).uiScale);
  if (shell::dock::panelHolding(config, output, m_focusBars) == base.name) {
    dock_panel::apply(resolved, dockForOutput(dockSettings(config), output, accessibilitySettings(config).uiScale));
  }
  if (m_focusBars.has_value() && !std::ranges::contains(*m_focusBars, base.name)) {
    resolved.enabled = false;
  }
  return resolved;
}

void Bar::setFocusBars(std::optional<std::vector<std::string>> names) {
  if (names == m_focusBars) {
    return;
  }
  m_focusBars = std::move(names);
  reload();
}

void Bar::reload() {
  noctalia::profiling::ScopedTimer t(kLog, "bar: reload (all instances)");
  kLog.info("reloading config");
  const auto previousBars = m_lastBars;
  const auto previousShadow = m_lastShadow;
  const bool recreateForOrder = barSurfaceOrderRequiresRecreate(previousBars, bars(m_config->config()));
  m_lastBars = bars(m_config->config());
  m_lastShadow = shadowSettings(m_config->config());
  m_widgetFactory = std::make_unique<WidgetFactory>(*m_services);

  if (recreateForOrder) {
    kLog.info("bar order changed; recreating layer-shell surfaces");
    retireAllInstances();
    if (wl_display_roundtrip(m_platform->display()) < 0) {
      const int roundtripErrno = errno;
      kLog.error(
          "Wayland roundtrip failed after destroying bar surfaces for order change: {}",
          m_platform->wayland().describeDisplayError(roundtripErrno)
      );
    }
    m_arrivalsEnabled = true;
    syncInstances();
    m_arrivalsEnabled = false;
    return;
  }

  // Look up new bar configs by name.
  std::unordered_map<std::string, std::pair<const BarConfig*, std::size_t>> newBarsByName;
  newBarsByName.reserve(m_lastBars.size());
  for (std::size_t i = 0; i < m_lastBars.size(); ++i) {
    newBarsByName[m_lastBars[i].name] = {&m_lastBars[i], i};
  }

  // Exclusive-zone geometry on an output depends on the order its bar surfaces are
  // created: bars on the same edge stack in creation order, and bars on adjacent
  // edges (e.g. top + left) compete for the shared corner the same way. Rebuilding
  // one bar's surface in place while recreating another would commit them out of
  // config order and reshuffle that geometry. So if any bar on an output needs a
  // surface recreate, recreate every bar on that output — syncInstances rebuilds
  // them in config order. Scoped per output so other monitors are untouched.
  const auto needsSurfaceRecreate = [&](const BarInstance& inst) -> bool {
    auto it = newBarsByName.find(inst.barConfig.name);
    if (it == newBarsByName.end()) {
      return true;
    }
    const auto& outputs = m_platform->outputs();
    auto outIt = std::ranges::find(outputs, inst.outputName, &WaylandOutput::name);
    if (outIt == outputs.end()) {
      return true;
    }
    auto resolved = resolveBar(*it->second.first, *outIt);
    if (!resolved.enabled) {
      return true;
    }
    return !barConfigSurfaceFieldsEqual(inst.barConfig, resolved, previousShadow, m_lastShadow);
  };
  std::unordered_set<std::uint32_t> outputsNeedingRecreate;
  for (const auto& instUp : m_instances) {
    if (needsSurfaceRecreate(*instUp)) {
      outputsNeedingRecreate.insert(instUp->outputName);
    }
  }

  // For each existing instance, decide whether to rebuild contents in place
  // (surface preserved → no exclusive-zone churn) or destroy (will be recreated
  // by syncInstances below). Any bar on an output flagged above is destroyed so the
  // whole output is rebuilt in config order.
  enum class Fate : std::uint8_t { Keep, Retire, DestroyNow };
  std::vector<Fate> fates(m_instances.size(), Fate::Keep);
  for (std::size_t index = 0; index < m_instances.size(); ++index) {
    auto& inst = *m_instances[index];
    const auto& outputs = m_platform->outputs();
    const auto outIt = std::ranges::find(outputs, inst.outputName, &WaylandOutput::name);
    if (outIt == outputs.end()) {
      fates[index] = Fate::DestroyNow;
      continue;
    }
    const auto it = newBarsByName.find(inst.barConfig.name);
    if (outputsNeedingRecreate.contains(inst.outputName) || it == newBarsByName.end()) {
      fates[index] = Fate::Retire;
      continue;
    }
    auto resolved = resolveBar(*it->second.first, *outIt);
    if (!resolved.enabled) {
      fates[index] = Fate::Retire;
      continue;
    }
    inst.barIndex = it->second.second;
    rebuildInstanceContents(inst, resolved);
  }

  std::vector<std::unique_ptr<BarInstance>> kept;
  std::vector<std::unique_ptr<BarInstance>> retiring;
  std::vector<std::unique_ptr<BarInstance>> destroyed;
  kept.reserve(m_instances.size());
  for (std::size_t index = 0; index < m_instances.size(); ++index) {
    auto& target = fates[index] == Fate::Keep ? kept : fates[index] == Fate::Retire ? retiring : destroyed;
    target.push_back(std::move(m_instances[index]));
  }
  m_instances = std::move(kept);

  bool destroyedAny = !destroyed.empty();
  if (destroyedAny) {
    forgetTooltip();
  }
  for (auto& inst : destroyed) {
    m_transition.forget(inst->transitionId);
    m_transition.outputGone(inst->outputName);
    if (inst->surface != nullptr) {
      m_surfaceMap.erase(inst->surface.get());
    }
    if (m_hoveredInstance == inst.get()) {
      m_hoveredInstance = nullptr;
    }
  }
  destroyed.clear();
  for (auto& inst : retiring) {
    destroyedAny = retireInstance(std::move(inst)) || destroyedAny;
  }

  // Drain pending Wayland events for the just-destroyed surfaces before
  // creating new ones. Without this, the roundtrip inside LayerSurface::initialize
  // reads stale closures for dead proxies, which libwayland drops without freeing.
  if (destroyedAny && wl_display_roundtrip(m_platform->display()) < 0) {
    const int roundtripErrno = errno;
    kLog.error(
        "Wayland roundtrip failed after destroying stale bar surfaces: {}",
        m_platform->wayland().describeDisplayError(roundtripErrno)
    );
  }

  m_arrivalsEnabled = true;
  syncInstances();
  m_arrivalsEnabled = false;
}

// The dispatcher of a bar dies before its scene, so nothing tells a tooltip that waits for one of its items; one that shows
// must die before the surface it belongs to.
void Bar::forgetTooltip() { TooltipManager::instance().forceDestroy(); }

void Bar::closeAllInstances() {
  forgetTooltip();
  for (const auto& inst : m_instances) {
    m_transition.forget(inst->transitionId);
  }
  m_transition.flushRetiring();
  m_surfaceMap.clear();
  m_hoveredInstance = nullptr;
  m_instances.clear();
  syncIdleInhibitorAnchors();
  if (m_centerIslandSpaceCallback) {
    m_centerIslandSpaceCallback();
  }
}

void Bar::onOutputChange() { syncInstances(); }

void Bar::onWorkspaceChanged() {
  if (m_platform == nullptr) {
    return;
  }

  bool anyChanged = false;
  for (const auto& output : m_platform->outputs()) {
    const std::string activeId = activeWorkspaceId(m_platform->workspaces(output.output));
    if (activeId.empty()) {
      continue;
    }

    auto& last = m_lastActiveWorkspaceByOutput[output.name];
    if (!last.empty() && last != activeId) {
      for (const auto& instance : m_instances) {
        if (instance->outputName == output.name && instance->barConfig.enabled
            && barSupportsSlideBehavior(instance->barConfig)) {
          instance->look.due();
        }
      }
      anyChanged = true;
    }
    last = activeId;
  }

  if (anyChanged) {
    m_workspaceRevealDebounce.start(kWorkspaceRevealDebounce, [this] { applyPendingWorkspaceReveal(); });
  }
  scheduleHidingUpdate();
}

void Bar::scheduleHidingUpdate() {
  if (m_hidingUpdateQueued) {
    return;
  }
  m_hidingUpdateQueued = true;
  DeferredCall::callLaterIfAlive(m_alive, [this] {
    m_hidingUpdateQueued = false;
    updateHiding();
  });
}

void Bar::applyPendingWorkspaceReveal() {
  if (m_platform == nullptr) {
    return;
  }

  bool peeked = false;
  for (const auto& instance : m_instances) {
    if (instance->look.begin()) {
      updateHiding(*instance);
      peeked = true;
    }
  }
  if (peeked) {
    startPeekEnd();
  }
}

void Bar::startPeekEnd() {
  m_workspacePeekHideTimer.start(kWorkspacePeekHold, [this] {
    for (const auto& instance : m_instances) {
      if (instance->look.end()) {
        updateHiding(*instance);
      }
    }
  });
}

void Bar::refresh() {
  for (auto& inst : m_instances) {
    if (inst->surface != nullptr) {
      inst->allWidgetsDirty = true;
      inst->surface->requestUpdate();
      if (inst->animations.hasActive() || instanceNeedsFrameTick(*inst)) {
        inst->surface->requestRedraw();
      }
    }
  }
}

void Bar::requestRedraw() {
  for (auto& inst : m_instances) {
    if (inst->surface != nullptr) {
      inst->surface->requestRedraw();
    }
  }
}

void Bar::requestLayout() {
  for (auto& inst : m_instances) {
    if (inst->surface != nullptr) {
      inst->surface->requestLayout();
    }
  }
}

void Bar::setCenterCovered(wl_output* output, bool covered) {
  for (auto& inst : m_instances) {
    if (inst->output != output) {
      continue;
    }
    for (const auto& widget : inst->centerWidgets) {
      if (auto* pill = dynamic_cast<LivePillWidget*>(widget.get()); pill != nullptr) {
        pill->setCovered(covered);
      } else if (auto* stats = dynamic_cast<StatsWidget*>(widget.get()); stats != nullptr) {
        stats->setCovered(covered);
      }
    }
  }
}

void Bar::setClockWidth(wl_output* output, float rest, float drawn) {
  for (auto& inst : m_instances) {
    if (inst->output != output || inst->surface == nullptr) {
      continue;
    }
    const bool rests = std::exchange(inst->clockWidth, rest) != rest;
    const bool moves = std::exchange(inst->clockDrawn, drawn) != drawn;
    if (rests) {
      inst->surface->requestLayout();
    } else if (moves) {
      inst->surface->requestPlacement();
    }
  }
}

void Bar::setCenterIslandHidden(wl_output* output, bool hidden) {
  if (hidden ? !m_centerIslandHiddenOutputs.insert(output).second : m_centerIslandHiddenOutputs.erase(output) == 0) {
    return;
  }
  for (auto& inst : m_instances) {
    // Widgets the user put in the center lane stay visible: the island gives up its rest pill for them.
    if (inst->output == output && inst->centerSection != nullptr && inst->barConfig.islands
        && inst->barConfig.centerWidgets.empty()) {
      inst->centerSection->setVisible(!hidden);
    }
  }
  requestLayout();
}

void Bar::setFullscreenOutputs(const std::vector<wl_output*>& outputs) {
  m_fullscreenOutputs = outputs;
  for (auto& inst : m_instances) {
    pauseStats(*inst);
  }
}

void Bar::setUnseen(bool unseen) {
  if (std::exchange(m_unseen, unseen) != unseen) {
    for (auto& inst : m_instances) {
      pauseStats(*inst);
    }
  }
}

// Nobody sees the numbers and the eye of a bar under a fullscreen window, and a game needs the time they take.
void Bar::pauseStats(BarInstance& instance) const {
  const bool hidden = m_unseen || std::ranges::contains(m_fullscreenOutputs, instance.output);
  for (const auto* lane : {&instance.startWidgets, &instance.centerWidgets, &instance.endWidgets}) {
    for (const auto& widget : *lane) {
      if (auto* stats = dynamic_cast<StatsWidget*>(widget.get()); stats != nullptr) {
        stats->setPaused(hidden);
      } else if (auto* eye = dynamic_cast<ShowDesktopWidget*>(widget.get()); eye != nullptr) {
        eye->setPaused(hidden);
      }
    }
  }
}

std::string Bar::describeStats() const {
  for (const auto& instance : m_instances) {
    for (const auto* lane : {&instance->startWidgets, &instance->centerWidgets, &instance->endWidgets}) {
      for (const auto& widget : *lane) {
        if (const auto* stats = dynamic_cast<const StatsWidget*>(widget.get()); stats != nullptr) {
          return stats->describe();
        }
      }
    }
  }
  return "none";
}

bool Bar::isTransitioning(wl_output* output) const {
  const auto onOutput = [output](const auto& instance) { return instance->output == output; };
  return std::ranges::any_of(m_retiring.items(), onOutput)
      || std::ranges::any_of(m_instances, [&](const auto& instance) {
           return onOutput(instance) && m_transition.state(instance->transitionId) == shell::ChromeTransition::State::Arriving;
         });
}

namespace {

  // The bar's live places, while it has room for any.
  const LivePlacesWidget* livePlacesOf(const BarInstance& instance) {
    for (const auto* lane : {&instance.startWidgets, &instance.endWidgets}) {
      for (const auto& widget : *lane) {
        if (const auto* live = dynamic_cast<const LivePlacesWidget*>(widget.get()); live != nullptr && live->places() > 0) {
          return live;
        }
      }
    }
    return nullptr;
  }

  // The center belongs to the clock island: the bar has no widget there, or only the pills beside it.
  bool centerHasClock(const BarInstance& instance) {
    return instance.centerWidgets.empty() || std::ranges::contains(instance.barConfig.centerWidgets, "clock_room");
  }

  bool hasPillsBesideClock(const BarInstance& instance) {
    return std::ranges::any_of(instance.centerWidgets, [](const auto& widget) {
      return dynamic_cast<const SpacerWidget*>(widget.get()) == nullptr && widget->root() != nullptr && widget->root()->visible();
    });
  }

  // The wider side of what stands beside the clock. A live pill counts at its widest, so its words change nothing here.
  float widestBesideClock(const BarInstance& instance) {
    std::array<float, 2> width{};
    std::size_t side = 0;
    for (const auto& widget : instance.centerWidgets) {
      if (const auto* spacer = dynamic_cast<const SpacerWidget*>(widget.get()); spacer != nullptr) {
        side = spacer->keepsClockRoom() ? 1 : side;
      } else if (widget->root() != nullptr && widget->root()->visible()) {
        const bool live = dynamic_cast<const LivePillWidget*>(widget.get()) != nullptr;
        width[side] += live ? Tokens::componentIslandCenterRestWidth * instance.barConfig.scale
                            : widget->layoutBoundsNode()->width()
                + 2.0F * (widget->isWholeIsland() ? 0.0F : barMainPadding(instance.barConfig));
      }
    }
    return std::max(width[0], width[1]);
  }

  // The live pills beside the clock, while the bar is wide enough for them.
  bool hasLivePills(const BarInstance& instance) {
    return std::ranges::any_of(instance.centerWidgets, [](const auto& widget) {
      return dynamic_cast<const LivePillWidget*>(widget.get()) != nullptr && widget->root() != nullptr
          && widget->root()->visible();
    });
  }

} // namespace

std::string Bar::describeLivePlaces() const {
  for (const auto& instance : m_instances) {
    if (const LivePlacesWidget* live = livePlacesOf(*instance); live != nullptr) {
      return live->describe();
    }
    std::string pills;
    for (const auto& widget : instance->centerWidgets) {
      if (const auto* pill = dynamic_cast<const LivePillWidget*>(widget.get()); pill != nullptr) {
        pills += (pills.empty() ? "" : "\n") + pill->describe();
      }
    }
    if (!pills.empty() && hasLivePills(*instance)) {
      return pills;
    }
  }
  return "none";
}

std::optional<CenterIslandSpace> Bar::centerIslandSpace(wl_output* output) const {
  constexpr float kGap = 12.0F;
  // On each side: the longest app pill with its margin and gap, then the stats with theirs.
  constexpr float kBesideClock = 356.0F + 8.0F + 164.0F + 8.0F;
  for (const auto& instance : m_instances) {
    const BarConfig& cfg = instance->barConfig;
    const bool horizontal = cfg.position == "top" || cfg.position == "bottom";
    if (instance->output != output || !cfg.islands) {
      continue;
    }
    // Center-lane widgets take the island's resting place: the island then shows only for a banner or a live
    // activity, as on a bar without islands.
    const bool restless = !centerHasClock(*instance);
    if (!horizontal) {
      if (instance->bg == nullptr || m_platform == nullptr || instance->bg->width() <= 0.0F) {
        return instance->centerSpace;
      }
      const auto& outputs = m_platform->wayland().outputs();
      const auto it = std::ranges::find_if(outputs, [output](const auto& o) { return o.output == output; });
      if (it == outputs.end()) {
        continue;
      }
      instance->centerSpace = CenterIslandSpace{
          .edgeMargin = cfg.marginEdge,
          .height = instance->bg->width(),
          .width = std::max(0.0F, static_cast<float>(it->logicalWidth) - 4.0F * (instance->bg->width() + 2.0F * kGap)),
          .restless = restless,
          .lane = cfg.position == "right" ? IslandLane::Right : IslandLane::Left,
          .scale = cfg.scale,
          .opacity = barHidesByIsland(cfg) ? instance->pieces[1].shown : instance->hideOpacity,
          .border = colorSpecFromRole(ColorRole::Stroke),
          .borderWidth = cfg.borderWidth,
      };
      return instance->centerSpace;
    }
    if (instance->bg == nullptr || instance->surface == nullptr || instance->bg->height() <= 0.0F) {
      return instance->centerSpace;
    }
    const auto surfaceWidth = static_cast<float>(instance->surface->width());
    float centerX = surfaceWidth * 0.5F + static_cast<float>(instance->clockOffset);
    float freeStart = 0.0F;
    float freeEnd = surfaceWidth;
    const auto limit = [&](const Box* island, bool isStart) {
      if (island == nullptr || !island->visible()) {
        return;
      }
      float x = 0.0F;
      float y = 0.0F;
      Node::absolutePosition(island, x, y);
      if (isStart) {
        freeStart = std::max(freeStart, x + island->width());
      } else {
        freeEnd = std::min(freeEnd, x);
      }
    };
    limit(instance->islands[0], true);
    limit(instance->islands[2], false);
    for (const auto& extra : instance->extraIslands) {
      if (extra.lane == 0 || extra.lane == 2) {
        limit(extra.island, extra.lane == 0);
      }
    }
    const float beside = widestBesideClock(*instance);
    const bool pillsBeside = !restless && hasPillsBesideClock(*instance);
    const float least = pillsBeside ? 0.0F : kCenterIslandLeastWidth * centerIslandScale(cfg.scale);
    std::int32_t clockOffset = restless ? 0 : instance->clockOffset;
    if (!restless && !pillsBeside) {
      const float reach = least * 0.5F + kGap;
      const float aside = freeEnd - freeStart >= 2.0F * reach ? std::clamp(centerX, freeStart + reach, freeEnd - reach)
                                                              : (freeStart + freeEnd) * 0.5F;
      const float shift = std::round(aside - centerX);
      clockOffset += static_cast<std::int32_t>(shift);
      centerX += shift;
    }
    const float halfFree = std::min(centerX - freeStart, freeEnd - centerX);
    instance->centerSpace = CenterIslandSpace{
        .edgeMargin = cfg.marginEdge,
        .height = instance->bg->height(),
        .width = std::clamp((halfFree - kGap) * 2.0F, least, kCenterIslandRestMaxWidth * centerIslandScale(cfg.scale)),
        .bottom = cfg.position == "bottom",
        .restless = restless,
        .livePlaces = !restless && hasLivePills(*instance),
        .besidePills = pillsBeside,
        .clockRoom = std::max(Tokens::componentIslandCenterRestWidth * cfg.scale,
                              static_cast<float>(instance->surface->width()) - 2.0F * kBesideClock * cfg.scale),
        .glideRoom = std::clamp(2.0F * (halfFree - beside - 2.0F * Tokens::componentIslandGap * cfg.scale), 0.0F,
                                Tokens::componentIslandCenterExpandedWidth * cfg.scale),
        .clockOffset = clockOffset,
        .scale = cfg.scale,
        .opacity = barHidesByIsland(cfg) ? instance->pieces[1].shown : instance->hideOpacity,
        .border = colorSpecFromRole(ColorRole::Stroke),
        .borderWidth = cfg.borderWidth,
    };
    return instance->centerSpace;
  }
  // No island bar on this output: the island stays hidden at the top edge and shows only for a banner or a live
  // activity, so notifications still appear.
  if (m_platform == nullptr) {
    return std::nullopt;
  }
  const auto& outputs = m_platform->wayland().outputs();
  const auto it = std::ranges::find_if(outputs, [output](const auto& o) { return o.output == output; });
  if (it == outputs.end() || it->logicalWidth <= 0) {
    return std::nullopt;
  }
  // A full-width bar (macOS top bar, Windows taskbar): banners sit beside it at the trailing edge, clear of the bar.
  for (const auto& instance : m_instances) {
    const BarConfig& cfg = instance->barConfig;
    if (instance->output != output || cfg.islands || (cfg.position != "top" && cfg.position != "bottom")) {
      continue;
    }
    return CenterIslandSpace{
        .edgeMargin = cfg.marginEdge + cfg.thickness + static_cast<std::int32_t>(Tokens::spaceChromeGap),
        .height = Tokens::spaceP32,
        .width = std::max(0.0F, static_cast<float>(it->logicalWidth) - kGap - kGap),
        .bottom = cfg.position == "bottom",
        .end = true,
        .restless = true,
        .livePlaces = livePlacesOf(*instance) != nullptr,
        .scale = cfg.scale,
        .border = colorSpecFromRole(ColorRole::Stroke),
        .borderWidth = cfg.borderWidth,
    };
  }
  const BarConfig defaults{};
  return CenterIslandSpace{
      .edgeMargin = static_cast<std::int32_t>(Tokens::spaceChromeGap),
      .height = Tokens::spaceP32,
      .width = std::max(0.0F, static_cast<float>(it->logicalWidth) - kGap - kGap),
      .restless = true,
      .scale = defaults.scale
          * (m_config != nullptr ? std::max(0.1F, accessibilitySettings(m_config->config()).uiScale) : 1.0F),
      .border = colorSpecFromRole(ColorRole::Stroke),
      .borderWidth = defaults.borderWidth,
  };
}

std::optional<CenterIslandSpace> Bar::bannerSpace(wl_output* output) const {
  const std::optional<CenterIslandSpace> island = centerIslandSpace(output);
  if (!island.has_value() || island->end) {
    return std::nullopt;
  }
  // A bar that hides counts too: the place is the same whether it is there or not, and a bar that comes back covers
  // nothing.
  float edge = 0.0F;
  float end = 0.0F;
  for (const auto& instance : m_instances) {
    const BarConfig& cfg = instance->barConfig;
    if (instance->output != output) {
      continue;
    }
    const bool row = cfg.position == "top" || cfg.position == "bottom";
    const float islands = instance->bg == nullptr ? 0.0F : row ? instance->bg->height() : instance->bg->width();
    const float depth = static_cast<float>(cfg.marginEdge) + (cfg.islands ? islands : static_cast<float>(cfg.thickness));
    if (cfg.position == (island->bottom ? "bottom" : "top")) {
      edge = std::max(edge, depth);
    } else if (cfg.position == "right") {
      end = std::max(end, depth);
    }
  }
  return CenterIslandSpace{
      .edgeMargin = static_cast<std::int32_t>(std::ceil(edge) + Tokens::spaceChromeGap),
      .height = island->height > 0.0F ? Tokens::spaceP32 : 0.0F, // 0: the bar is not laid out yet
      .width = Tokens::componentIslandCenterExpandedWidth * island->scale,
      .bottom = island->bottom,
      .end = true,
      .endMargin = static_cast<std::int32_t>(std::ceil(end)),
      .restless = true,
      .scale = island->scale,
      .border = island->border,
      .borderWidth = island->borderWidth,
  };
}

void Bar::notifyCenterIslandSpace(BarInstance& instance) {
  const auto space = centerIslandSpace(instance.output);
  std::array<float, 10> key{-1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F};
  if (space.has_value()) {
    key = {space->width,       space->height,      static_cast<float>(space->edgeMargin),
           space->opacity,     space->borderWidth, space->restless ? 1.0F : 0.0F,
           space->livePlaces ? 1.0F : 0.0F, space->besidePills ? 1.0F : 0.0F,
           static_cast<float>(space->clockOffset), space->glideRoom};
  }
  if (key == instance.lastCenterSpaceKey) {
    return;
  }
  instance.lastCenterSpaceKey = key;
  if (m_centerIslandSpaceCallback) {
    m_centerIslandSpaceCallback();
  }
}

void Bar::setAutoHideSuppressionCallback(std::function<bool(const BarInstance&)> callback) {
  m_autoHideSuppressionCallback = std::move(callback);
}

void Bar::rearmTooltipForHoveredWidget() {
  if (m_hoveredInstance == nullptr || !m_hoveredInstance->pointerInside) {
    return;
  }
  auto* hovered = m_hoveredInstance->inputDispatcher.hoveredArea();
  if (hovered == nullptr || m_hoveredInstance->surface == nullptr) {
    return;
  }
  // Same path a real hover takes, so the usual show delay still applies — the
  // tooltip must not blink into existence the instant the panel disappears.
  TooltipManager::instance().onBarHoverChange(
      tooltipAreaForHover(*m_hoveredInstance, hovered), m_hoveredInstance->surface.get(),
      m_platform->wayland().outputId(m_hoveredInstance->output)
  );
}

void Bar::reevaluateAutoHideAfterPopup() {
  for (const auto& instance : m_instances) {
    if (instance == nullptr || instance->surface == nullptr) {
      continue;
    }
    wl_surface* const surface = instance->surface->wlSurface();
    instance->pointerInside = m_platform != nullptr
        && surface != nullptr
        && m_platform->hasPointerPosition()
        && m_platform->lastPointerSurface() == surface;
    if (instance->pointerInside) {
      instance->lastPointerSx = static_cast<float>(m_platform->lastPointerX());
      instance->lastPointerSy = static_cast<float>(m_platform->lastPointerY());
      instance->inputDispatcher.pointerEnter(
          instance->lastPointerSx, instance->lastPointerSy, m_platform->lastInputSerial()
      );
      m_hoveredInstance = instance.get();
    } else {
      instance->inputDispatcher.pointerLeave();
      if (m_hoveredInstance == instance.get()) {
        m_hoveredInstance = nullptr;
      }
    }
    instance->surface->requestRedraw();
  }
  updateHiding();
}

bool Bar::isRunning() const noexcept {
  return std::ranges::any_of(m_instances, [](const auto& inst) { return inst->surface && inst->surface->isRunning(); });
}

bool Bar::instanceEffectivelyVisible(const BarInstance& instance) const noexcept {
  if (barSupportsSlideBehavior(instance.barConfig)) {
    return instance.hideOpacity > 0.5F;
  }
  return instance.slideRoot == nullptr || instance.hideOpacity > 0.5F;
}

float Bar::reservedAt(wl_output* output, std::string_view position) const {
  std::int32_t reserved = 0;
  for (const auto& instance : m_instances) {
    if (instance->output == output && instance->barConfig.position == position && shouldReserveExclusiveZone(*instance)
        && instanceEffectivelyVisible(*instance)) {
      reserved += reservedBarEdgeDistance(instance->barConfig, shadowSettings(m_config->config()));
    }
  }
  return static_cast<float>(reserved);
}

bool Bar::instanceAcceptsPointerInput(const BarInstance& instance) const noexcept {
  return barSupportsSlideBehavior(instance.barConfig) || !instance.ipcLayoutReleased;
}

bool Bar::isVisible() const noexcept {
  return std::ranges::any_of(m_instances, [this](const auto& inst) { return instanceEffectivelyVisible(*inst); });
}

void Bar::clearInstancePointerState(BarInstance& instance) {
  instance.pointerInside = false;
  instance.inputDispatcher.pointerLeave();
  if (m_hoveredInstance == &instance) {
    m_hoveredInstance = nullptr;
  }
}

void Bar::setInstanceIpcVisible(BarInstance& instance, bool visible) {
  if (instance.surface == nullptr) {
    return;
  }
  if (barSupportsSlideBehavior(instance.barConfig)) {
    instance.forcedHidden = !visible;
    if (visible) {
      instance.look.start();
    } else {
      instance.look.end();
    }
    updateHiding(instance);
    if (visible) {
      startPeekEnd();
    }
    return;
  }
  if (instance.slideRoot == nullptr) {
    return;
  }
  if (!visible) {
    clearInstancePointerState(instance);
  }
  autoLayerMotionStarted(instance);
  const auto settled = [inst = &instance, this] {
    syncBarSlideLayerTransform(*inst);
    syncBarAutoHideInputRegion(*inst);
    syncBarSurfaceChrome(*inst);
    if (inst->surface != nullptr) {
      inst->surface->requestRedraw();
    }
    finishAutoLayerTransition(*inst);
  };
  revealBar(instance, visible, settled);
  syncBarAutoHideInputRegion(instance);
  syncBarSurfaceChrome(instance);
  instance.surface->requestRedraw();
}

void Bar::applyIpcVisibility(bool visible) {
  for (const auto& instance : m_instances) {
    if (instance == nullptr) {
      continue;
    }
    setInstanceIpcVisible(*instance, visible);
    syncBarSurfaceChrome(*instance);
  }
  syncIdleInhibitorAnchors();
}

void Bar::syncIdleInhibitorAnchors() {
  if (m_idleInhibitor != nullptr) {
    m_idleInhibitor->resyncAnchorSurfaces();
  }
}

bool Bar::barContentVisuallyShown(const BarInstance& instance) const noexcept {
  constexpr float kShownThreshold = 0.02F;
  if (instance.compositorSliding) {
    return true;
  }
  if (barSupportsSlideBehavior(instance.barConfig)) {
    return instance.hideOpacity > kShownThreshold;
  }
  return instance.slideRoot == nullptr || instance.hideOpacity > kShownThreshold;
}

bool Bar::shouldReserveExclusiveZone(const BarInstance& instance) const noexcept {
  if (instance.ipcLayoutReleased) {
    return false;
  }
  return shell::chromeReservesEdge(instance.barConfig.hide);
}

void Bar::syncBarExclusiveZone(BarInstance& instance) {
  if (instance.surface == nullptr || m_config == nullptr) {
    return;
  }
  const std::int32_t zone = shouldReserveExclusiveZone(instance)
      ? reservedBarExclusiveZone(instance.barConfig, shadowSettings(m_config->config()))
      : shell::chromeReservesEdge(instance.barConfig.hide) ? 0
                                                           : kBarPlacedFromScreenEdge;
  instance.surface->setExclusiveZone(zone);
}

void Bar::syncBarSurfaceChrome(BarInstance& instance) {
  syncBarExclusiveZone(instance);
  applyBarCompositorBlur(instance);
  notifyCenterIslandSpace(instance);
}

std::optional<LayerPopupParentContext> Bar::popupParentContextForSurface(Surface* surface) const noexcept {
  auto* instance = instanceForSurface(surface);
  if (instance == nullptr || instance->surface == nullptr) {
    return std::nullopt;
  }

  const auto width = instance->surface->width();
  const auto height = instance->surface->height();
  if (instance->surface->layerSurface() == nullptr || width == 0 || height == 0) {
    return std::nullopt;
  }

  return LayerPopupParentContext{
      .surface = instance->surface.get(),
      .output = m_platform->wayland().outputId(instance->output),
      .width = width,
      .height = height,
  };
}

std::optional<LayerPopupParentContext> Bar::preferredPopupParentContext(wl_output* output) const noexcept {
  BarInstance* instance = instanceForOutput(output);
  if (instance == nullptr && !m_instances.empty()) {
    instance = m_instances.front().get();
  }
  return instance != nullptr && instance->surface != nullptr
      ? popupParentContextForSurface(instance->surface.get())
      : std::nullopt;
}

std::vector<InputRect> Bar::surfaceRectsForOutput(wl_output* output) const {
  std::vector<InputRect> rects;
  if (m_platform == nullptr || output == nullptr) {
    return rects;
  }

  const WaylandOutput* wlOutput = m_platform->findOutputByWl(output);
  if (wlOutput == nullptr) {
    return rects;
  }
  if (!wlOutput->hasUsableGeometry()) {
    return rects;
  }
  const std::int32_t outputW = wlOutput->effectiveLogicalWidth();
  const std::int32_t outputH = wlOutput->effectiveLogicalHeight();

  for (const auto& instance : m_instances) {
    if (instance == nullptr || instance->output != output || instance->surface == nullptr) {
      continue;
    }
    if (!instanceAcceptsPointerInput(*instance)) {
      continue;
    }
    const auto* surface = instance->surface.get();
    const std::uint32_t anchor = surface->anchor();
    const bool aTop = (anchor & LayerShellAnchor::Top) != 0;
    const bool aBottom = (anchor & LayerShellAnchor::Bottom) != 0;
    const bool aLeft = (anchor & LayerShellAnchor::Left) != 0;
    const bool aRight = (anchor & LayerShellAnchor::Right) != 0;
    const std::int32_t mTop = surface->marginTop();
    const std::int32_t mRight = surface->marginRight();
    const std::int32_t mBottom = surface->marginBottom();
    const std::int32_t mLeft = surface->marginLeft();
    // surface->width()/height() may be 0 before configure; fall back to BarConfig
    // thickness so we still publish a sensible exclusion for fresh surfaces.
    const auto surfW = static_cast<std::int32_t>(surface->width());
    const auto surfH = static_cast<std::int32_t>(surface->height());

    std::int32_t rectW = surfW;
    std::int32_t rectH = surfH;
    std::int32_t rectX = 0;
    std::int32_t rectY = 0;

    if (aLeft && aRight) {
      rectW = std::max(0, outputW - mLeft - mRight);
      rectX = mLeft;
    } else if (aRight) {
      rectX = std::max(0, outputW - mRight - rectW);
    } else {
      rectX = mLeft;
    }

    if (aTop && aBottom) {
      rectH = std::max(0, outputH - mTop - mBottom);
      rectY = mTop;
    } else if (aBottom) {
      rectY = std::max(0, outputH - mBottom - rectH);
    } else {
      rectY = mTop;
    }

    if (rectW > 0 && rectH > 0) {
      rects.push_back(InputRect{rectX, rectY, rectW, rectH});
    }
  }

  return rects;
}

std::vector<wl_surface*> Bar::allBarSurfaces() const {
  std::vector<wl_surface*> surfaces;
  surfaces.reserve(m_instances.size());
  for (const auto& instance : m_instances) {
    if (instance != nullptr && instance->surface != nullptr && instanceAcceptsPointerInput(*instance)) {
      if (wl_surface* s = instance->surface->wlSurface(); s != nullptr) {
        surfaces.push_back(s);
      }
    }
  }
  return surfaces;
}

std::vector<wl_surface*> Bar::caffeineAnchorSurfaces() const {
  std::vector<wl_surface*> surfaces;
  surfaces.reserve(m_instances.size());
  for (const auto& instance : m_instances) {
    if (instance == nullptr || instance->surface == nullptr || !instanceAcceptsPointerInput(*instance)) {
      continue;
    }
    if (!barContentVisuallyShown(*instance)) {
      continue;
    }
    if (wl_surface* s = instance->surface->wlSurface(); s != nullptr) {
      surfaces.push_back(s);
    }
  }
  return surfaces;
}

bool Bar::canAttachPanelToBar(wl_output* output, std::string_view barName) const noexcept {
  const BarInstance* instance = instanceForBar(output, barName);
  if (instance == nullptr || instance->surface == nullptr || !instance->barConfig.enabled) {
    return false;
  }
  return barSupportsSlideBehavior(instance->barConfig) || instanceEffectivelyVisible(*instance);
}

std::optional<BarConfig> Bar::configForBar(wl_output* output, std::string_view barName) const {
  const BarInstance* instance = instanceForBar(output, barName);
  if (instance == nullptr || !instance->barConfig.enabled) {
    return std::nullopt;
  }
  return instance->barConfig;
}

namespace {

  std::optional<std::array<float, 4>> trayIslandRect(const BarInstance& instance) {
    for (const auto& owned : instance.endWidgets) {
      const Widget* widget = owned.get();
      if (dynamic_cast<const TrayWidget*>(widget) == nullptr) {
        continue;
      }
      const Node* node = widget->barHoverBox();
      if (node == nullptr || node->width() <= 0.0F || node->height() <= 0.0F) {
        node = widget->outerNode();
      }
      if (node == nullptr || node->width() <= 0.0F || node->height() <= 0.0F) {
        return std::nullopt;
      }
      float x = 0.0F;
      float y = 0.0F;
      Node::absolutePosition(node, x, y);
      return islandRectAt(instance, x + node->width() * 0.5F, y + node->height() * 0.5F);
    }
    return std::nullopt;
  }

  // The shown widget whose tap opens panelId: the one that names the same page first, then the last one in bar order
  // (the control center's own button follows the status cell, whose members open its detail pages).
  const Widget* widgetOpeningPanel(const BarInstance& instance, std::string_view panelId, std::string_view context) {
    const std::string_view page = panelId == "control-center" && context.empty() ? "quick" : context;
    const Widget* match = nullptr;
    for (const auto* lane : {&instance.startWidgets, &instance.centerWidgets, &instance.endWidgets}) {
      for (const auto& owned : *lane) {
        if (!widgetSourceRect(instance, *owned)) {
          continue;
        }
        if (panelId == "tray-drawer") {
          if (dynamic_cast<const TrayWidget*>(owned.get()) != nullptr) {
            return owned.get();
          }
          continue;
        }
        const auto* action = owned->gestureBindings().find(noctalia::bar::Gesture::Left);
        if (action == nullptr || action->kind != noctalia::bar::WidgetAction::Kind::Ipc
            || !noctalia::bar::isAnchoredPanelVerb(action->verb)) {
          continue;
        }
        const auto args = noctalia::bar::parsePanelVerbArgs(action->args);
        if (args.panelId != panelId) {
          continue;
        }
        if (args.panelContext == page) {
          return owned.get();
        }
        match = owned.get();
      }
    }
    return match;
  }

  void fillWidgetSource(
      PanelOpenRequest& request, const BarInstance& instance, const CompositorPlatform* platform,
      const std::array<float, 4>& rect, bool centerLane
  ) {
    float surfaceX = 0.0F;
    float surfaceY = 0.0F;
    if (platform != nullptr) {
      if (const auto* out = platform->findOutputByWl(instance.output); out != nullptr && out->hasUsableGeometry()) {
        std::tie(surfaceX, surfaceY) = surfaceOriginForOutputLocal(instance, *out);
        request.sourceOutputRect = std::array<float, 4>{rect[0] + surfaceX, rect[1] + surfaceY, rect[2], rect[3]};
      }
    }
    request.anchorX = rect[0] + rect[2] * 0.5F + surfaceX;
    request.anchorY = rect[1] + rect[3] * 0.5F + surfaceY;
    request.hasAnchorPosition = true;
    request.sourceBarName = instance.barConfig.name;
    request.sourceSurface = instance.surface->wlSurface();
    request.sourceRect = rect;
    request.fromCenterLane = centerLane;
  }

} // namespace

namespace bar_detail {

  std::optional<std::array<float, 4>> widgetSourceRect(const BarInstance& instance, const Widget& widget) {
    if (widget.root() == nullptr || !widget.root()->visible()) {
      return std::nullopt;
    }
    const Node* node = widget.barHoverBox();
    for (const auto* runs : {&instance.startCapsuleRuns, &instance.centerCapsuleRuns, &instance.endCapsuleRuns}) {
      for (const BarCapsuleRun& run : *runs) {
        if (run.widgets.size() > 1 && std::ranges::contains(run.widgets, &widget)) {
          node = run.shell;
        }
      }
    }
    if (node == nullptr || node->width() <= 0.0F || node->height() <= 0.0F) {
      node = widget.root();
    }
    if (node->width() <= 0.0F || node->height() <= 0.0F) {
      return std::nullopt;
    }
    return Widget::unpressedRect(*node);
  }

  bool inCenterLane(const BarInstance& instance, const Widget& widget) {
    return std::ranges::contains(instance.centerWidgets, &widget, [](const auto& owned) { return owned.get(); });
  }

} // namespace bar_detail

void Bar::fillIslandSource(PanelOpenRequest& request, std::string_view panelId) const {
  // The tray drawer hangs under the tray's island and the notification center under the status island, each ending at
  // the island's trailing edge, as when they are opened by a click on it.
  const bool endSheet = panelId == "tray-drawer" || panelId == "notification-center";
  if (panelId == "launcher") {
    fillLauncherSource(request);
    return;
  }
  if (fillPartSource(request, panelId)) {
    return;
  }
  if (panelId == "live") {
    fillLiveSource(request);
    return;
  }
  if (panelId != "control-center" && panelId != "calendar" && !endSheet) {
    return;
  }
  for (const auto& instance : m_instances) {
    if (instance->output != request.output || instance->surface == nullptr) {
      continue;
    }
    if (panelId == "control-center" && !request.sourceBarName.empty()
        && instance->barConfig.name != request.sourceBarName) {
      continue;
    }
    if (!instance->barConfig.islands) {
      if (const Widget* widget = widgetOpeningPanel(*instance, panelId, request.context)) {
        // The drawer hangs from its arrow, as after a click on it.
        const auto* tray = panelId == "tray-drawer" ? dynamic_cast<const TrayWidget*>(widget) : nullptr;
        const Node* arrow = tray != nullptr ? tray->drawerButton() : nullptr;
        fillWidgetSource(
            request, *instance, m_platform,
            arrow != nullptr ? Widget::unpressedRect(*arrow) : *widgetSourceRect(*instance, *widget),
            inCenterLane(*instance, *widget)
        );
        return;
      }
      continue;
    }
    if (panelId == "calendar") {
      continue;
    }
    const Box* statusIsland = instance->islands[2];
    const bool vertical = instance->barConfig.position == "left" || instance->barConfig.position == "right";
    if (statusIsland == nullptr || !statusIsland->visible() || (endSheet && vertical)) {
      continue;
    }
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(statusIsland, x, y);
    std::array<float, 4> r{x, y, statusIsland->width(), statusIsland->height()};
    if (panelId == "tray-drawer") {
      if (const auto trayIsland = trayIslandRect(*instance)) {
        r = *trayIsland;
      }
    }
    float anchorX = endSheet ? r[0] + r[2] : r[0] + r[2] * 0.5F;
    float anchorY = r[1] + r[3] * 0.5F;
    if (m_platform != nullptr) {
      if (const auto* out = m_platform->findOutputByWl(instance->output); out != nullptr && out->hasUsableGeometry()) {
        const auto [surfaceX, surfaceY] = surfaceOriginForOutputLocal(*instance, *out);
        anchorX += surfaceX;
        anchorY += surfaceY;
        request.sourceOutputRect = std::array<float, 4>{r[0] + surfaceX, r[1] + surfaceY, r[2], r[3]};
      }
    }
    if (endSheet) {
      request.anchorAlign = PanelAnchorAlign::End;
    }
    request.anchorX = anchorX;
    request.anchorY = anchorY;
    request.hasAnchorPosition = true;
    request.sourceBarName = instance->barConfig.name;
    request.sourceSurface = instance->surface->wlSurface();
    request.sourceRect = r;
    return;
  }
}

// The pill or place that stands for this panel while something runs (the timers).
bool Bar::fillPartSource(PanelOpenRequest& request, std::string_view panelId) const {
  for (const auto& instance : m_instances) {
    if (instance->output != request.output || instance->surface == nullptr) {
      continue;
    }
    for (const auto* lane : {&instance->startWidgets, &instance->centerWidgets, &instance->endWidgets}) {
      for (const auto& owned : *lane) {
        if (const Node* part = owned->panelSource(panelId); part != nullptr && part->visible()) {
          fillWidgetSource(request, *instance, m_platform, Widget::unpressedRect(*part), inCenterLane(*instance, *owned));
          return true;
        }
      }
    }
  }
  return false;
}

// A key opens the card where the live things are: at the clock between its two pills, or at the places of a full bar.
void Bar::fillLiveSource(PanelOpenRequest& request) const {
  for (const auto& instance : m_instances) {
    if (instance->output != request.output || instance->surface == nullptr) {
      continue;
    }
    const Widget* source = nullptr;
    for (const auto* lane : {&instance->startWidgets, &instance->centerWidgets, &instance->endWidgets}) {
      for (const auto& owned : *lane) {
        const auto* places = dynamic_cast<const LivePlacesWidget*>(owned.get());
        const bool center = lane == &instance->centerWidgets && dynamic_cast<const ClockWidget*>(owned.get()) != nullptr;
        if (source == nullptr && ((places != nullptr && places->places() > 0) || center) && widgetSourceRect(*instance, *owned)) {
          source = owned.get();
        }
      }
    }
    if (source != nullptr) {
      fillWidgetSource(request, *instance, m_platform, *widgetSourceRect(*instance, *source), inCenterLane(*instance, *source));
      return;
    }
  }
}

// proto surfaces.js: a key opens the launcher from the bar's launcher button, so it grows from the same source as a click.
void Bar::fillLauncherSource(PanelOpenRequest& request) const {
  for (const auto& instance : m_instances) {
    if (instance->output != request.output || instance->surface == nullptr) {
      continue;
    }
    // Bar order (start, centre, end lane): the first launcher widget is the launcher button, ahead of a search
    // pill or task view, which are launcher widgets too.
    for (const auto* lane : {&instance->startWidgets, &instance->centerWidgets, &instance->endWidgets})
    for (const auto& owned : *lane) {
      const Widget* widget = owned.get();
      if (dynamic_cast<const LauncherWidget*>(widget) == nullptr) {
        continue;
      }
      const auto own = widgetSourceRect(*instance, *widget);
      if (!own) {
        continue;
      }
      const auto& [x, y, width, height] = *own;
      const auto island = islandRectAt(*instance, x + width * 0.5F, y + height * 0.5F);
      fillWidgetSource(request, *instance, m_platform, island.value_or(*own), inCenterLane(*instance, *widget));
      return;
    }
  }
}

LayerShellLayer Bar::highestLayerForOutput(wl_output* output) const noexcept {
  LayerShellLayer highest = LayerShellLayer::Top;
  for (const auto& instance : m_instances) {
    if (instance->output != output || !instance->barConfig.enabled) {
      continue;
    }
    const LayerShellLayer layer = restingBarLayer(instance->barConfig);
    if (static_cast<std::uint32_t>(layer) > static_cast<std::uint32_t>(highest)) {
      highest = layer;
    }
  }
  return highest;
}

bool Bar::isAttachedPanelBarSettled(wl_output* output, std::string_view barName) const noexcept {
  const BarInstance* instance = instanceForBar(output, barName);
  if (instance == nullptr || !barSupportsSlideBehavior(instance->barConfig)) {
    return true;
  }
  return barSettledShown(*instance);
}

LayerShellLayer Bar::restingBarLayer(const BarConfig& config) {
  return config.layer == "auto" ? LayerShellLayer::Top : layerShellLayerFromConfig(config.layer);
}

LayerShellLayer Bar::effectiveBarLayer(const BarInstance& instance) {
  if (instance.keyboardHeld
      || (instance.barConfig.layer == "auto" && instance.autoLayer != BarInstance::AutoLayer::Resting)) {
    return LayerShellLayer::Overlay;
  }
  return restingBarLayer(instance.barConfig);
}

void Bar::autoLayerMotionStarted(BarInstance& instance) {
  if (instance.autoLayer == BarInstance::AutoLayer::Settling) {
    instance.autoLayer = BarInstance::AutoLayer::Demoting;
  }
}

void Bar::setAttachedPanelOpen(wl_output* output, std::string_view barName, bool open) {
  using AutoLayer = BarInstance::AutoLayer;
  BarInstance* instance = instanceForBar(output, barName);
  if (instance == nullptr || instance->surface == nullptr) {
    return;
  }
  if (open) {
    instance->autoLayer = AutoLayer::Promoted;
    instance->surface->setLayer(effectiveBarLayer(*instance));
    return;
  }
  if (instance->autoLayer != AutoLayer::Promoted) {
    return;
  }
  instance->autoLayer = AutoLayer::Resting;
  if (instance->barConfig.layer == "auto" && barSupportsSlideBehavior(instance->barConfig)
      && instance->hideOpacity > 0.0F) {
    updateHiding(*instance);
    // It stays above fullscreen windows until its hide or reveal settles.
    if (!barSettledShown(*instance)) {
      instance->autoLayer = AutoLayer::Demoting;
      return;
    }
  }
  instance->surface->setLayer(effectiveBarLayer(*instance));
}

void Bar::finishAutoLayerTransition(BarInstance& instance) {
  if (instance.autoLayer != BarInstance::AutoLayer::Demoting || instance.surface == nullptr) {
    return;
  }
  instance.autoLayer = BarInstance::AutoLayer::Settling;
  instance.surface->requestRedraw();
  instance.surface->requestFrameTick();
}

void Bar::setAttachedPanelGeometry(
    wl_output* output, std::string_view barName, std::optional<AttachedPanelGeometry> geometry
) {
  BarInstance* instance = instanceForBar(output, barName);
  if (instance == nullptr) {
    return;
  }

  instance->attachedPanelGeometry = geometry;
  if (instance->surface != nullptr && instance->surface->width() > 0 && instance->surface->height() > 0) {
    applyBarShadowStyle(
        *instance, shadowSettings(m_config->config()), static_cast<float>(instance->surface->width()),
        static_cast<float>(instance->surface->height())
    );
    instance->surface->requestRedraw();
  }
}

void Bar::beginAttachedPopup(Surface* surface) {
  auto* instance = instanceForSurface(surface);
  if (instance == nullptr) {
    return;
  }
  ++instance->attachedPopupCount;
}

void Bar::endAttachedPopup(Surface* surface) {
  auto* instance = instanceForSurface(surface);
  if (instance == nullptr) {
    return;
  }
  if (instance->attachedPopupCount > 0) {
    --instance->attachedPopupCount;
  }
  if (instance->attachedPopupCount > 0) {
    return;
  }
  instance->pointerInside =
      m_platform != nullptr && m_platform->hasPointerPosition() && m_platform->wayland().pointerSurface() == surface;
  if (instance->pointerInside) {
    instance->lastPointerSx = static_cast<float>(m_platform->lastPointerX());
    instance->lastPointerSy = static_cast<float>(m_platform->lastPointerY());
    instance->inputDispatcher.pointerEnter(
        instance->lastPointerSx, instance->lastPointerSy, m_platform->lastInputSerial()
    );
  } else {
    instance->inputDispatcher.pointerLeave();
  }
  if (instance->surface != nullptr) {
    instance->surface->requestRedraw();
  }
  if (!instance->pointerInside && m_hoveredInstance == instance) {
    m_hoveredInstance = nullptr;
  } else if (instance->pointerInside) {
    m_hoveredInstance = instance;
  }
  updateHiding(*instance);
}

void Bar::show() {
  for (const auto& instance : m_instances) {
    if (instance != nullptr) {
      instance->ipcLayoutReleased = false;
    }
  }
  applyIpcVisibility(true);
}

void Bar::hide() {
  for (const auto& instance : m_instances) {
    if (instance != nullptr && !barSupportsSlideBehavior(instance->barConfig)) {
      // bar-hide IPC always frees layout on non-autohide bars (v4 isVisible=false), regardless of reserve_space.
      instance->ipcLayoutReleased = true;
    }
  }
  applyIpcVisibility(false);
}

void Bar::toggle() {
  const bool anyEffectivelyVisible = std::ranges::any_of(m_instances, [this](const auto& inst) {
    return inst != nullptr && instanceEffectivelyVisible(*inst);
  });

  if (anyEffectivelyVisible) {
    for (const auto& instance : m_instances) {
      if (instance != nullptr && !barSupportsSlideBehavior(instance->barConfig)) {
        instance->ipcLayoutReleased = true;
      }
    }
    applyIpcVisibility(false);
    return;
  }

  for (const auto& instance : m_instances) {
    if (instance != nullptr) {
      instance->ipcLayoutReleased = false;
    }
  }
  applyIpcVisibility(true);
}

