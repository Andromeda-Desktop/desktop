#include "shell/bar/bar.h"

#include "shell/bar/bar_internal.h"
#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "config/shadow_settings.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "core/process/process.h"
#include "core/scoped_timer.h"
#include "core/timer_manager.h"
#include "core/ui_phase.h"
#include "idle/idle_inhibitor.h"
#include "ipc/ipc_arg_parse.h"
#include "ipc/ipc_service.h"
#include "render/render_context.h"
#include "render/scene/input_area.h"
#include "bar/bar_corner_shape.h"
#include "bar/bar_reserved_zone.h"
#include "bar/hiding_bar_region.h"
#include "shell/bar/widget.h"
#include "shell/bar/widget_gesture_defaults.h"
#include "shell/chrome_edges.h"
#include "shell/chrome_motion.h"
#include "shell/bar/widgets/plugin_widget.h"
#include "shell/bar/widgets/dock_trash_widget.h"
#include "shell/bar/widgets/shelf_widget.h"
#include "shell/bar/widgets/taskbar_widget.h"
#include "net/uri.h"
#include "dock/dock_trash.h"
#include "app_catalog/desktop_entry.h"
#include "shelf/shelf_store.h"
#include "shell/bar/widgets/taskbar_widget.h"
#include "shell/bar/widgets/spacer_widget.h"
#include "shell/bar/widgets/tray_widget.h"
#include "shell/panel/panel_manager.h"
#include "render/animation/motion_service.h"
#include "wayland/dsk_surface_client.h"
#include "wayland/glass_surface.h"
#include "ui/surface_shadow.h"
#include "shell/tooltip/tooltip_manager.h"
#include "ui/builders.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/string_utils.h"
#include "wayland/wayland_connection.h"
#include "shell/bar/bar_frost.h"
#include "tokens/bar_scrim.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <linux/input-event-codes.h>
#include <functional>
#include <optional>
#include <ranges>
#include <unordered_set>
#include <wayland-client-core.h>
#include <wayland-client-protocol.h>

using namespace bar_detail;
using shell::chromeAnimateArrival;
using shell::chromeAnimateExit;
using shell::chromeArrivalPlan;
using shell::ChromeArrivalPlan;
using shell::ChromeEdge;
using shell::chromeEdgeOffset;
using shell::chromeRetirePlan;
using shell::chromeSetStartPose;
using shell::ChromeRetirePlan;
using shell::ChromeRole;
using shell::ChromeTransition;

namespace {

  constexpr Logger kLog("bar");

  // Half the space around a symbol counts as the symbol for a drop: files are held by the pointer, not aimed by it.
  const float kDropSlack = Tokens::spaceP8;

  bool holdsDrop(const Node* node, float x, float y) {
    if (node == nullptr || !node->visible()) {
      return false;
    }
    float left = 0.0F;
    float top = 0.0F;
    Node::absolutePosition(node, left, top);
    return x >= left - kDropSlack && x < left + node->width() + kDropSlack && y >= top - kDropSlack
        && y < top + node->height() + kDropSlack;
  }

  ShelfWidget* shelfAt(const BarInstance& instance, float x, float y) {
    for (const auto* lane : {&instance.startWidgets, &instance.centerWidgets, &instance.endWidgets}) {
      for (const auto& widget : *lane) {
        auto* shelfWidget = dynamic_cast<ShelfWidget*>(widget.get());
        if (shelfWidget != nullptr && holdsDrop(shelfWidget->root(), x, y)) {
          return shelfWidget;
        }
      }
    }
    return nullptr;
  }

  void showShelfHover(const BarInstance& instance, const ShelfWidget* over) {
    for (const auto* lane : {&instance.startWidgets, &instance.centerWidgets, &instance.endWidgets}) {
      for (const auto& widget : *lane) {
        if (auto* shelfWidget = dynamic_cast<ShelfWidget*>(widget.get()); shelfWidget != nullptr) {
          shelfWidget->setDropHover(shelfWidget == over);
        }
      }
    }
  }

  template <typename T> T* findIn(const BarInstance& instance, const std::function<bool(const T&)>& test) {
    for (const auto* lane : {&instance.startWidgets, &instance.centerWidgets, &instance.endWidgets}) {
      for (const auto& widget : *lane) {
        if (auto* found = dynamic_cast<T*>(widget.get()); found != nullptr && test(*found)) {
          return found;
        }
      }
    }
    return nullptr;
  }

  TaskbarWidget* dockPill(const BarInstance& instance) {
    return findIn<TaskbarWidget>(instance, [](const TaskbarWidget& apps) { return apps.isDock(); });
  }

  DockTrashWidget* trashAt(const BarInstance& instance, float x, float y) {
    return findIn<DockTrashWidget>(instance, [&](const DockTrashWidget& trash) {
      return static_cast<bool>(trash.trash().put) && holdsDrop(trash.root(), x, y);
    });
  }

  // Files dropped on the bar's Shelf widget are held, as on the dock's Shelf. A bar that holds the dock also takes them
  // on an app, which opens them, and on the Trash. The rest of the bar takes no drop. `over` hears of every drag.
  void attachDrops(
      CompositorPlatform& platform, BarInstance& instance, shelf::Store* store,
      std::function<void(const DragPoint*)> over
  ) {
    DragAndDrop* dnd = platform.wayland().dragAndDrop();
    if (dnd == nullptr || instance.surface == nullptr) {
      return;
    }
    BarInstance* inst = &instance;
    const auto onShelf = [inst, store](float x, float y) {
      return store != nullptr && store->canReceive() ? shelfAt(*inst, x, y) : nullptr;
    };
    const auto show = [inst](const ShelfWidget* shelf, const DockTrashWidget* trash) {
      showShelfHover(*inst, shelf);
      if (auto* symbol = findIn<DockTrashWidget>(*inst, [](const auto&) { return true; }); symbol != nullptr) {
        symbol->setDropHover(symbol == trash);
      }
    };
    const auto settle = [show] { show(nullptr, nullptr); };
    DragAndDrop::Receiver receiver;
    if (store != nullptr) {
      receiver = store->receiver([onShelf](float x, float y) { return onShelf(x, y) != nullptr; });
      receiver.released = settle;
    } else {
      receiver.contains = [](float, float) { return false; };
    }
    instance.shelfDrop = std::make_unique<BarDropTarget>(
        *dnd, instance.surface->wlSurface(),
        DropTarget{
            .enter = [](const std::vector<std::string>&) { return true; },
            .motion = [inst, onShelf, show](float x, float y) -> std::uint32_t {
              const ShelfWidget* shelf = onShelf(x, y);
              const DockTrashWidget* trash = shelf == nullptr ? trashAt(*inst, x, y) : nullptr;
              const auto* dock = dockPill(*inst);
              const bool app = dock != nullptr && dock->appTakingFilesAt(x, y).has_value();
              show(shelf, trash);
              if (trash != nullptr) {
                return DragAndDrop::Move;
              }
              return shelf != nullptr || app ? DragAndDrop::Copy : DragAndDrop::None;
            },
            .leave = settle,
            .drop =
                [inst, settle](float x, float y, std::uint32_t, const std::string&, std::string data, DropTarget::Done done) {
                  settle();
                  if (const DockTrashWidget* trash = trashAt(*inst, x, y); trash != nullptr) {
                    if (const auto paths = uri::localPaths(data); paths.empty()) {
                      done(false);
                    } else if (done.take()) {
                      trash->trash().put(paths, std::move(done));
                    }
                    return;
                  }
                  auto* dock = dockPill(*inst);
                  const auto entry = dock != nullptr ? dock->appTakingFilesAt(x, y) : std::nullopt;
                  done(entry.has_value() && dock->openWithFiles(*entry, data));
                },
            .over = std::move(over),
        },
        std::move(receiver)
    );
  }

} // namespace

namespace {

  std::uint32_t positionToAnchor(const std::string& position) {
    if (position == "bottom") {
      return LayerShellAnchor::Bottom | LayerShellAnchor::Left | LayerShellAnchor::Right;
    }
    if (position == "left") {
      return LayerShellAnchor::Top | LayerShellAnchor::Bottom | LayerShellAnchor::Left;
    }
    if (position == "right") {
      return LayerShellAnchor::Top | LayerShellAnchor::Bottom | LayerShellAnchor::Right;
    }
    // Default: top
    return LayerShellAnchor::Top | LayerShellAnchor::Left | LayerShellAnchor::Right;
  }


  [[nodiscard]] InputRect
  barContentInputRegion(const BarConfig& cfg, const ShadowStyle&shadow, int surfW, int surfH) {
    const float innerSurfaceExtension =
        barInnerSurfaceExtension(cfg, shadow, static_cast<float>(surfW), static_cast<float>(surfH));
    const auto barVisual = computeBarVisualGeometry(
        cfg, shadow, static_cast<float>(surfW), static_cast<float>(surfH), innerSurfaceExtension
    );
    return InputRect{
        static_cast<int>(barVisual.x), static_cast<int>(barVisual.y), static_cast<int>(barVisual.width),
        static_cast<int>(barVisual.height)
    };
  }

} // namespace

void Bar::dragOver(BarInstance& instance, const DragPoint* at) {
  // A bar that hides shows for a drag, as for the pointer.
  instance.dragAt = at != nullptr ? std::optional(std::pair(at->x, at->y)) : std::nullopt;
  updateHiding(instance);
  for (const auto* lane : {&instance.startWidgets, &instance.centerWidgets, &instance.endWidgets}) {
    for (const auto& widget : *lane) {
      if (auto* apps = dynamic_cast<TaskbarWidget*>(widget.get()); apps != nullptr) {
        apps->dragOver(at, instance.surface->wlSurface());
      }
    }
  }
}

void Bar::syncInstances() {
  const auto& outputs = m_platform->outputs();
  const auto& bars = ::bars(m_config->config());

  const auto geometryChanged = [](const BarInstance& instance, const WaylandOutput& output) {
    return instance.outputLogicalX != output.logicalX
        || instance.outputLogicalY != output.logicalY
        || instance.outputLogicalWidth != output.effectiveLogicalWidth()
        || instance.outputLogicalHeight != output.effectiveLogicalHeight();
  };

  std::erase_if(m_lastActiveWorkspaceByOutput, [&outputs](const auto& pair) {
    return std::ranges::find(outputs, pair.first, &WaylandOutput::name) == outputs.end();
  });

  for (const auto& output : outputs) {
    if (!output.done || !output.hasUsableGeometry()) {
      continue;
    }
    auto& last = m_lastActiveWorkspaceByOutput[output.name];
    if (last.empty()) {
      last = activeWorkspaceId(m_platform->workspaces(output.output));
    }
  }

  // Layer-shell surfaces are output-bound, but some compositors do not reposition an existing surface after that
  // output moves. Recreate every bar on an affected output to preserve their config-order stacking.
  std::unordered_set<std::uint32_t> outputsNeedingRecreate;
  for (const auto& instance : m_instances) {
    const auto output = std::ranges::find(outputs, instance->outputName, &WaylandOutput::name);
    if (output != outputs.end() && output->done && output->hasUsableGeometry() && geometryChanged(*instance, *output)) {
      outputsNeedingRecreate.insert(output->name);
    }
  }

  // A retiring bar on an output that is gone dies at once.
  m_transition.retiringOutputsGone([&outputs](std::uint32_t name) {
    const auto it = std::ranges::find(outputs, name, &WaylandOutput::name);
    return it != outputs.end() && it->done && it->hasUsableGeometry();
  });

  // Remove instances for outputs that no longer exist or whose output geometry changed.
  std::erase_if(m_instances, [&outputs, &outputsNeedingRecreate, this](const auto& inst) {
    const auto it = std::ranges::find(outputs, inst->outputName, &WaylandOutput::name);
    const bool found = it != outputs.end() && it->done && it->hasUsableGeometry();
    const bool recreate = found && outputsNeedingRecreate.contains(inst->outputName);
    if (!found || recreate) {
      kLog.info("removing instance for output {}", inst->outputName);
    }
    if (!found || recreate) {
      forgetTooltip();
      m_transition.forget(inst->transitionId);
      if (inst->surface != nullptr) {
        m_surfaceMap.erase(inst->surface.get());
      }
      if (m_hoveredInstance == inst.get()) {
        m_hoveredInstance = nullptr;
      }
    }
    return !found || recreate;
  });
  // Before any create: a new surface can reuse a destroyed one's address, and the inhibitors are keyed by it.
  syncIdleInhibitorAnchors();
  if (m_centerIslandSpaceCallback) {
    m_centerIslandSpaceCallback();
  }

  // Create instances for each bar definition × each output
  for (std::size_t barIdx = 0; barIdx < bars.size(); ++barIdx) {
    for (const auto& output : outputs) {
      if (!output.done || !output.hasUsableGeometry()) {
        continue;
      }

      bool exists = std::ranges::any_of(m_instances, [&output, barIdx](const auto& inst) {
        return inst->outputName == output.name && inst->barIndex == barIdx;
      });
      if (!exists) {
        auto resolved = resolveBar(bars[barIdx], output);
        if (!resolved.enabled) {
          continue;
        }
        createInstance(output, barIdx, resolved);
      }
    }
  }

  syncIdleInhibitorAnchors();
  updateHiding();
}

void Bar::createInstance(const WaylandOutput& output, std::size_t barIndex, const BarConfig& barConfig) {
  auto instance = std::make_unique<BarInstance>();
  instance->outputName = output.name;
  instance->output = output.output;
  instance->scale = output.scale;
  instance->outputLogicalX = output.logicalX;
  instance->outputLogicalY = output.logicalY;
  instance->outputLogicalWidth = output.effectiveLogicalWidth();
  instance->outputLogicalHeight = output.effectiveLogicalHeight();
  instance->barConfig = barConfig;
  instance->barIndex = barIndex;

  const auto anchor = positionToAnchor(barConfig.position);
  const auto surfaceSpec = barSurfaceSpecOn(barConfig, m_config->config(), output);

  kLog.info(
      "creating #{} \"{}\" on {} ({}), thickness={} position={} reserve_space={} exclusive_zone={}", barIndex,
      barConfig.name, output.connectorName, output.description, barConfig.thickness, barConfig.position,
      shell::chromeReservesEdge(barConfig.hide), surfaceSpec.exclusiveZone
  );

  auto surfaceConfig = LayerSurfaceConfig{
      .nameSpace = "andromeda-bar-" + barConfig.name,
      .layer = restingBarLayer(barConfig),
      .anchor = anchor,
      .width = surfaceSpec.surfaceWidth,
      .height = surfaceSpec.surfaceHeight,
      .exclusiveZone = surfaceSpec.exclusiveZone,
      .marginTop = surfaceSpec.marginTop,
      .marginRight = surfaceSpec.marginRight,
      .marginBottom = surfaceSpec.marginBottom,
      .marginLeft = surfaceSpec.marginLeft,
      .defaultHeight = surfaceSpec.surfaceHeight,
      .prewarmBlur = barConfig.compositorBlur,
  };

  instance->surface = std::make_unique<LayerSurface>(m_platform->wayland(), std::move(surfaceConfig));
  instance->surface->setRenderContext(m_renderContext);

  auto* inst = instance.get();
  instance->surface->setConfigureCallback([this, inst](std::uint32_t width, std::uint32_t height) {
    buildScene(*inst, width, height);
  });
  instance->surface->setPrepareFrameCallback([this, inst](bool needsUpdate, bool needsLayout) {
    prepareFrame(*inst, needsUpdate, needsLayout);
  });
  instance->surface->setFrameTickCallback([this, inst](float deltaMs) {
    tickWidgets(inst->startWidgets, deltaMs);
    tickWidgets(inst->centerWidgets, deltaMs);
    tickWidgets(inst->endWidgets, deltaMs);
    if (inst->autoLayer == BarInstance::AutoLayer::Settling) {
      // Frame work runs before this frame renders; the deferred call runs after it, so the final state is painted.
      DeferredCall::callLaterIfAlive(m_alive, [this, output = inst->output, barName = inst->barConfig.name] {
        BarInstance* instance = instanceForBar(output, barName);
        if (instance != nullptr && instance->surface != nullptr
            && instance->autoLayer == BarInstance::AutoLayer::Settling) {
          instance->autoLayer = BarInstance::AutoLayer::Resting;
          instance->surface->setLayer(effectiveBarLayer(*instance));
        }
      });
    }
  });

  instance->surface->setPresenceChangedCallback([inst](SurfacePresence presence) {
    for (const auto* widgets : {&inst->startWidgets, &inst->centerWidgets, &inst->endWidgets}) {
      for (const auto& widget : *widgets) {
        if (auto* plugin = dynamic_cast<PluginWidget*>(widget.get()); plugin != nullptr) {
          plugin->setShown(presence == SurfacePresence::Shown);
        }
      }
    }
  });
  instance->surface->setAnimationManager(&instance->animations);
  populateWidgets(*instance);

  if (!instance->surface->initialize(output.output)) {
    kLog.warn("failed to initialize surface for output {}", output.name);
    return;
  }

  {
    const std::string& position = barConfig.position;
    const ChromeEdge edge = position == "bottom" ? ChromeEdge::Bottom
        : position == "left"                     ? ChromeEdge::Left
        : position == "right"                    ? ChromeEdge::Right
                                                 : ChromeEdge::Top;
    const float edgeMargin = static_cast<float>(
        edge == ChromeEdge::Bottom ? surfaceSpec.marginBottom
            : edge == ChromeEdge::Left ? surfaceSpec.marginLeft
            : edge == ChromeEdge::Right ? surfaceSpec.marginRight
                                        : surfaceSpec.marginTop
    );
    instance->chromeOffset = chromeEdgeOffset(
        edge, static_cast<float>(surfaceSpec.surfaceWidth), static_cast<float>(surfaceSpec.surfaceHeight), edgeMargin
    );
  }

  attachDrops(*m_platform, *instance, m_widgetFactory->shelf(), [this, inst = instance.get()](const DragPoint* at) {
    dragOver(*inst, at);
  });

  m_surfaceMap[instance->surface.get()] = instance.get();
  instance->transitionId = m_transition.add(output.name);
  auto* created = instance.get();
  m_instances.push_back(std::move(instance));
  beginArrival(*created);
  if (m_centerIslandSpaceCallback) {
    m_centerIslandSpaceCallback();
  }
}

ChromeTransition::Hooks Bar::transitionHooks() {
  return {
      .motionEnabled = [] { return MotionService::instance().enabled(); },
      .animateOut =
          [this](ChromeTransition::Id id, ChromeTransition::Finish finish) {
            return animateRetiringOut(id, std::move(finish));
          },
      .destroy = [this](ChromeTransition::Id id) { m_retiring.destroy(id); },
  };
}

bool Bar::retireInstance(std::unique_ptr<BarInstance> instance) {
  BarInstance& inst = *instance;
  const ChromeTransition::Id id = inst.transitionId;
  forgetTooltip();
  if (inst.surface != nullptr) {
    m_surfaceMap.erase(inst.surface.get());
  }
  if (m_hoveredInstance == &inst) {
    m_hoveredInstance = nullptr;
  }
  inst.arrivalTimer.stop();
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

void Bar::retireAllInstances() {
  auto leaving = std::move(m_instances);
  m_instances.clear();
  for (auto& instance : leaving) {
    (void)retireInstance(std::move(instance));
  }
}

bool Bar::animateRetiringOut(ChromeTransition::Id id, ChromeTransition::Finish finish) {
  BarInstance* leaving = m_retiring.find(id);
  // A surface that never got its first configure shows nothing to animate.
  if (leaving == nullptr || leaving->surface == nullptr || leaving->sceneRoot == nullptr) {
    return false;
  }
  BarInstance& inst = *leaving;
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

void Bar::beginArrival(BarInstance& instance) {
  const ChromeTransition::Id id = instance.transitionId;
  if (m_transition.state(id) != ChromeTransition::State::Arriving) {
    return;
  }
  const auto& motion = MotionService::instance();
  const ChromeArrivalPlan plan = chromeArrivalPlan(ChromeRole::Bar, motion.enabled(), motion.reduced(), motion.speed());
  DskSurfaceClient* dsk = instance.surface != nullptr ? instance.surface->dsk() : nullptr;
  // A bar that starts hidden has no resting pose to arrive at; a smart auto-hide bar over an empty workspace rests shown.
  const bool restsHidden = instance.hideOpacity < 0.5F;
  if (!m_arrivalsEnabled || !plan.animate || dsk == nullptr || restsHidden) {
    m_transition.arrived(id);
    return;
  }
  chromeSetStartPose(*dsk, instance.chromeOffset, plan.translate);
  const auto start = [this, id, translate = plan.translate] {
    BarInstance* inst = shell::chromeFind(m_instances, id);
    DskSurfaceClient* client = inst != nullptr && inst->surface != nullptr ? inst->surface->dsk() : nullptr;
    // A surface that lost its dsk object lost the start pose with it: the bar is at rest.
    if (client == nullptr) {
      m_transition.arrived(id);
      return;
    }
    // A hide or reveal that began during the delay owns Translate; the arrival only fades the bar in.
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

namespace {

  void sendBarIslandMaterial(BarInstance& instance, std::size_t i) {
    auto& shape = *instance.islandShapes[i];
    // An island_break island sits islandGap from its neighbour, inside merge reach; it stays its own pill.
    if (i >= instance.islands.size() && instance.dsk->hasSoloProperty()) {
      shape.set(DskSurfaceClient::Property::Solo, {1.0, 0.0, 0.0, 0.0});
    }
    if (instance.roleGlass) {
      shape.set(DskSurfaceClient::Property::Group, {static_cast<double>(kBarInkGroup), 0.0, 0.0, 0.0});
      shape.set(DskSurfaceClient::Property::Role, DskSurfaceClient::roleValue(glass::Role::Bar));
      return;
    }
    sendPlainGlass(shape, *instance.dsk, Style::islandGlass(), true, instance.compositorTint, instance.sceneRoot.get());
  }

} // namespace

void Bar::syncBackdropProbe(BarInstance& instance) {
  DskSurfaceClient* dsk = instance.surface != nullptr ? instance.surface->dsk() : nullptr;
  if (dsk == nullptr) {
    return;
  }
  const bool probe = barInkFollowsBackdrop(instance.barConfig);
  if (probe && !instance.inkBound) {
    instance.inkBound = true;
    dsk->setOnLuminance([this, inst = &instance](float luminance) {
      if (!barInkFollowsBackdrop(inst->barConfig)) {
        return;
      }
      const BarInk ink = barInkOver(luminance, Tokens::componentBarScrimInkFlip);
      if (ink != inst->ink) {
        inst->ink = ink;
        applyBackgroundPalette(*inst);
        syncFrost(*inst);
        inst->surface->requestRedraw();
      }
    });
    dsk->setOnBackdropRange([this, inst = &instance](float darkest, float brightest) {
      inst->backdropRange = {darkest, brightest};
      if (inst->ink.has_value()) { // the first range comes before the brightness that picks the ink
        syncFrost(*inst);
      }
    });
  }
  if (probe) {
    // The visible scrim can extend over a workspace. Only the backdrop directly under
    // the menu text should choose its contrast, not a window below the bar.
    dsk->setBackdropProbeRect(barContentInputRegion(
        instance.barConfig, shadowSettings(m_config->config()), static_cast<int>(instance.surface->width()),
        static_cast<int>(instance.surface->height())
    ));
  } else {
    instance.ink.reset();
    instance.backdropRange.reset();
  }
  dsk->setBackdropProbe(probe);
  syncFrost(instance);
}

void Bar::showVeil(BarInstance& instance, float veil) {
  instance.veil = veil;
  const float end = veil > 0.0F ? 1.0F : 0.0F;
  instance.frost->setVisible(veil != 0.0F);
  instance.frost->setFill(rgba(end, end, end, std::abs(veil)));
  applyBarCompositorBlur(instance);
}

void Bar::syncFrost(BarInstance& instance) {
  if (instance.frost == nullptr) {
    return;
  }
  float goal = 0.0F;
  const bool measured = instance.ink.has_value() && instance.backdropRange.has_value();
  if (measured && barIsBare(instance.barConfig)) {
    const BarInk ink = *instance.ink;
    const bool row = instance.barConfig.position == "top" || instance.barConfig.position == "bottom";
    const float middle = (row ? instance.frost->height() : instance.frost->width()) * 0.5F;
    const float shade = ink == BarInk::Light ? bar_scrim::alphaAt(middle) : 0.0F;
    const auto [darkest, brightest] = *instance.backdropRange;
    goal = bar_frost::signedVeil(
        ink,
        bar_frost::strength(
            ink, colorForRole(ColorRole::Label1, barInkTone(ink, true)), darkest, brightest, shade,
            Tokens::componentBarScrimInkFlip
        )
    );
  }
  if (goal == instance.veilGoal) {
    return;
  }
  instance.veilGoal = goal;
  instance.veilId = instance.animations.drive(
      instance.veilId, instance.veil, goal,
      Style::spring(std::abs(goal) >= std::abs(instance.veil) ? Tokens::springFade : Tokens::springFadeOut),
      [this, inst = &instance](float veil) {
        showVeil(*inst, veil);
        inst->surface->requestRedraw();
      },
      [inst = &instance] { inst->veilId = 0; }, instance.frost
  );
  instance.surface->requestRedraw(); // a resting bar draws no frame that would move it
}

bool Bar::syncIslandLiquid(BarInstance& instance) {
  dsk_surface_manager_v1* manager = m_platform != nullptr ? m_platform->wayland().dskSurfaceManager() : nullptr;
  const bool want = instance.barConfig.islands && !Style::reduceTransparency();
  if (instance.dsk == nullptr && (instance.barConfig.islands || barIsBare(instance.barConfig)) && manager != nullptr
      && instance.surface != nullptr && instance.surface->wlSurface() != nullptr) {
    instance.dsk = instance.surface->dsk();
  }
  const bool roles = instance.dsk != nullptr && instance.dsk->hasGlassRoles() && instance.barConfig.islands
      && instance.barConfig.compositorBlur;
  if (instance.roleGlass && !roles && instance.sceneRoot != nullptr) {
    instance.sceneRoot->setInkLift(std::nullopt);
    applyIslandTone(*instance.sceneRoot);
    applyBackdropInk(instance);
  }
  instance.roleGlass = roles;
  instance.compositorTint = false;
  if (instance.dsk == nullptr || !instance.dsk->hasLiquidProperty()) {
    return false;
  }
  if (roles) {
    if (instance.sceneRoot != nullptr) {
      instance.glassInk.show(*instance.sceneRoot, glass::Role::Bar);
    }
    instance.compositorTint = true;
    syncIslandShapes(instance, true);
    return true;
  }
  instance.compositorTint = want && instance.dsk->hasTintProperty() && instance.barConfig.compositorBlur
      && Style::compositorDrawsTint();
  sendPlainGlass(
      *instance.dsk, *instance.dsk, Style::islandGlass(), want, instance.compositorTint, instance.sceneRoot.get()
  );
  syncIslandShapes(instance, true);
  return want;
}

// An island bar draws only inside its islands: a declared content region lets glass near the bar (Control Center
// pieces) sample the cached backdrop instead of blurring live in every frame. The pad keeps strokes and badges inside.
void Bar::syncContentRegion(BarInstance& instance) const {
  if (instance.dsk == nullptr || m_platform == nullptr) {
    return;
  }
  std::optional<std::vector<DskSurfaceClient::Value>> rects;
  if (instance.barConfig.islands && !instance.islandShapes.empty()) {
    constexpr double kPad = 8.0;
    rects.emplace();
    for (const auto& clip : instance.islandShapeClips) {
      if (clip[2] > 0.0 && clip[3] > 0.0) {
        rects->push_back({
            static_cast<double>(static_cast<int>(clip[0] - kPad)),
            static_cast<double>(static_cast<int>(clip[1] - kPad)),
            static_cast<double>(static_cast<int>(clip[2] + 2 * kPad)),
            static_cast<double>(static_cast<int>(clip[3] + 2 * kPad)),
        });
      }
    }
  }
  if (rects == instance.contentRects) {
    return;
  }
  wl_region* region = nullptr;
  if (rects.has_value()) {
    region = wl_compositor_create_region(m_platform->wayland().compositor());
    for (const auto& r : *rects) {
      wl_region_add(region, static_cast<int>(r[0]), static_cast<int>(r[1]), static_cast<int>(r[2]), static_cast<int>(r[3]));
    }
  }
  if (instance.dsk->setContentRegion(region)) {
    instance.contentRects = std::move(rects);
  }
  if (region != nullptr) {
    wl_region_destroy(region);
  }
}

namespace {

  // The glass of an island fades with the island and the bar.
  float islandOpacity(const BarInstance& instance, const Box& island) {
    return instance.slideRoot->opacity() * island.opacity();
  }

} // namespace

bool Bar::syncIslandShapes(BarInstance& instance, bool material) const {
  if (instance.dsk == nullptr || !instance.dsk->hasShapes() || !instance.barConfig.compositorBlur
      || !instance.barConfig.islands) {
    // A bar that changes its style keeps its surface, and a shape draws its glass for as long as it exists.
    instance.islandShapes.clear();
    instance.islandShapeClips.clear();
    instance.islandShapeRadii.clear();
    syncContentRegion(instance);
    return false;
  }
  if (instance.surface != nullptr) {
    instance.surface->clearGlassCard();
  }
  const bool shown = barContentVisuallyShown(instance);
  while (instance.islandShapes.size() < instance.islandCount()) {
    auto shape = std::make_unique<DskShapeClient>(*instance.dsk);
    shape->setOnInk([inst = &instance](glass::Ink ink, bool animate) {
      inst->glassInk.take(ink);
      kLog.debug("bar ink {} {}", ink == glass::Ink::Black ? "black" : "white", animate ? "glides" : "at once");
      if (inst->roleGlass && inst->sceneRoot != nullptr) {
        inst->glassInk.show(*inst->sceneRoot, glass::Role::Bar, animate);
        inst->surface->requestRedraw();
      }
    });
    instance.islandShapes.push_back(std::move(shape));
    instance.islandShapeClips.push_back({});
    instance.islandShapeRadii.push_back(0.0F);
    instance.islandShapeOpacities.push_back(1.0F);
    material = true;
  }
  for (std::size_t i = 0; i < instance.islandShapes.size(); ++i) {
    DskShapeClient& shape = *instance.islandShapes[i];
    const Box* island = i < instance.islandCount() ? instance.islandBox(i) : nullptr;
    DskSurfaceClient::Value clip{};
    const float opacity = island != nullptr ? islandOpacity(instance, *island) : 1.0F;
    // One island can be gone while the others are shown: it waits past the screen's edge, where its glass has no backdrop.
    const std::size_t lane = i < instance.islandCount() ? instance.islandLane(i) : instance.pieces.size();
    const bool gone = barHidesByIsland(instance.barConfig) && lane < instance.pieces.size()
        && !instance.pieces[lane].wanted && instance.pieces[lane].shown < 0.02F;
    if (shown && !gone && opacity > 0.0F && island != nullptr && island->visible() && island->width() >= 1.0F
        && island->height() >= 1.0F) {
      float x = 0.0F;
      float y = 0.0F;
      Node::absolutePosition(island, x, y);
      // Unrounded: layout and slide motion may place the glass edge at sub-pixel coordinates.
      clip = {x, y, island->width(), island->height()};
    }
    // A moved island resends only its own material: the others did not change.
    bool shapeMaterial = material;
    const float radius = Style::pillRadius(static_cast<float>(clip[2]), static_cast<float>(clip[3]));
    if (clip != instance.islandShapeClips[i] || radius != instance.islandShapeRadii[i]) {
      shapeMaterial = true;
      shape.set(DskSurfaceClient::Property::Clip, clip);
      shape.set(DskSurfaceClient::Property::Radius, {radius, 0.0, 0.0, 0.0});
      instance.islandShapeClips[i] = clip;
      instance.islandShapeRadii[i] = radius;
    }
    if (opacity != instance.islandShapeOpacities[i] && instance.dsk->hasPopupGlassMotion()) {
      shape.set(DskSurfaceClient::Property::Opacity, {opacity, 0.0, 0.0, 0.0});
      instance.islandShapeOpacities[i] = opacity;
    }
    if (shapeMaterial) {
      // Level 1 = the float plane (tokens elevation.e2), the island shadow of the rulebook.
      shape.set(
          DskSurfaceClient::Property::Elevation,
          {instance.islandShadowStyle.has_value() ? 1.0 : 0.0, 0.0, 0.0, 0.0}
      );
      sendBarIslandMaterial(instance, i);
    }
  }
  syncContentRegion(instance);
  return true;
}

void Bar::applyBackgroundPalette(BarInstance& instance) {
  if (instance.bg == nullptr) {
    return;
  }
  const Node* tone = instance.sceneRoot.get();
  if (instance.sceneRoot != nullptr && !instance.roleGlass) {
    applyIslandTone(*instance.sceneRoot);
    applyBackdropInk(instance);
  }
  syncBackdropProbe(instance);
  const Color material = colorForRole(materialRole(), barBodyTint(instance.barConfig), tone);
  // Islands are small shapes: liquid glass with the launcher pill's clear tint.
  const bool liquid = syncIslandLiquid(instance);
  const Color islandMaterial = instance.compositorTint ? rgba(0.0F, 0.0F, 0.0F, 0.0F)
      : liquid                                        ? colorForRole(materialRole(), Style::islandGlass().tint, tone)
                                                      : material;
  const auto applyMaterial = [&](Box* box, bool painted) {
    auto style = box->style();
    style.fill = painted ? (box == instance.bg ? material : islandMaterial) : rgba(0.0F, 0.0F, 0.0F, 0.0F);
    style.border = resolveColorSpec(colorSpecFromRole(ColorRole::Stroke), tone);
    style.borderWidth = painted ? instance.barConfig.borderWidth : 0.0F;
    if (painted && instance.barConfig.islands) {
      style.borderWidth = islandStrokeWidth(style.borderWidth);
    }
    box->setStyle(style);
  };
  applyMaterial(instance.bg, !instance.barConfig.islands);
  for (std::size_t i = 0; i < instance.islandCount(); ++i) {
    if (Box* island = instance.islandBox(i); island != nullptr) {
      applyMaterial(island, true);
    }
  }
}

void Bar::syncBarAutoHideInputRegion(BarInstance& instance) const {
  if (instance.surface == nullptr) {
    return;
  }
  const int surfW = static_cast<int>(instance.surface->width());
  const int surfH = static_cast<int>(instance.surface->height());
  if (!instanceAcceptsPointerInput(instance)) {
    instance.surface->setInputRegion({});
    return;
  }
  if (barConfigUsesSlideSurface(instance.barConfig)) {
    instance.surface->setInputRegion(hidingInputRegion(instance, surfW, surfH));
    return;
  }
  auto barRect = barContentInputRegion(instance.barConfig, shadowSettings(m_config->config()), surfW, surfH);
  const auto* output = m_platform->findOutputByWl(instance.output);
  if (output != nullptr && shell::dockHidesOn(m_config->config(), *output, shell::edgeOf(instance.barConfig))) {
    // A pointer pushed against the screen's edge is past the bar and still means the dock.
    const shell::ChromeRect rest{
        static_cast<float>(barRect.x), static_cast<float>(barRect.y), static_cast<float>(barRect.width),
        static_cast<float>(barRect.height)
    };
    const bool vertical = instance.barConfig.position == "left" || instance.barConfig.position == "right";
    barRect = hidingBarPieceRegion(
        instance.barConfig.position, rest, true, vertical ? barRect.y : barRect.x,
        vertical ? barRect.height : barRect.width, surfW, surfH
    );
  }
  instance.surface->setInputRegion({barRect});
}

void Bar::revealAutoHideBar(BarInstance& instance) {
  if (!barSupportsSlideBehavior(instance.barConfig) || instance.surface == nullptr || instance.slideRoot == nullptr) {
    return;
  }

  instance.ipcLayoutReleased = false;
  autoLayerMotionStarted(instance);
  wl_output* output = instance.output;
  const std::string barName = instance.barConfig.name;
  const auto notifyAttachedPanel = [this, inst = &instance, output, barName] {
    finishAutoLayerTransition(*inst);
    PanelManager::instance().onAttachedBarRevealSettled(output, barName);
  };

  // hideOpacity stays 1 while a compositor hide slides the bar out: that bar is not shown, and the reveal must retarget
  // the slide, or the hide finishes with the pointer inside and the attached panel never hears the bar settle.
  if (barSettledShown(instance)) {
    syncBarAutoHideInputRegion(instance);
    syncBarSurfaceChrome(instance);
    instance.surface->requestRedraw();
    notifyAttachedPanel();
    return;
  }

  revealBar(instance, true, notifyAttachedPanel);
  syncBarAutoHideInputRegion(instance);
  syncBarSurfaceChrome(instance);
  instance.surface->requestRedraw();
}

void Bar::revealBar(BarInstance& instance, bool visible, std::function<void()> onSettled) {
  if (slideOnCompositor(instance, visible, onSettled)) {
    return;
  }
  instance.slideAnimId = instance.animations.driveReveal(
      instance.slideAnimId, instance.hideOpacity, visible,
      Style::spring(visible ? Tokens::springMove : Tokens::springClose),
      static_cast<float>(instance.barConfig.thickness),
      [this, inst = &instance](float v) {
        inst->hideOpacity = v;
        syncBarSlideLayerTransform(*inst);
        syncBarSurfaceChrome(*inst);
      },
      std::move(onSettled), instance.slideRoot
  );
}

bool Bar::slideOnCompositor(BarInstance& instance, bool visible, std::function<void()> onSettled) {
  using Property = DskSurfaceClient::Property;
  // With reduced motion the shell fades the bar: the center island follows the same fade.
  const auto& motion = MotionService::instance();
  const bool can = instance.dsk != nullptr && instance.surface != nullptr && motion.enabled() && !motion.reduced();
  if (!can) {
    if (instance.compositorSlide) {
      // Hand the slide back to the shell where the compositor left it.
      instance.compositorSlide = false;
      instance.compositorSliding = false;
      if (instance.dsk != nullptr) {
        instance.dsk->set(Property::Translate, {});
      }
      syncBarSlideLayerTransform(instance);
    }
    return false;
  }
  instance.animations.cancel(instance.slideAnimId);
  instance.slideAnimId = 0;
  if (!instance.compositorSlide) {
    // Take over from the shell slide: the compositor starts where the shell left the content.
    const double t = 1.0 - instance.hideOpacity;
    instance.dsk->set(Property::Translate, {instance.slideHiddenDx * t, instance.slideHiddenDy * t, 0.0, 0.0});
    instance.compositorSlide = true;
    syncBarSlideLayerTransform(instance);
  }
  instance.compositorSliding = true;
  const double t = visible ? 0.0 : 1.0;
  instance.dsk->animate(
      Property::Translate, visible ? DskSurfaceClient::Curve::SpringStandard : DskSurfaceClient::Curve::SpringClose,
      {instance.slideHiddenDx * t, instance.slideHiddenDy * t, 0.0, 0.0},
      [this, inst = &instance, visible, onSettled = std::move(onSettled)](DskSurfaceClient::EndReason reason) {
        if (reason != DskSurfaceClient::EndReason::Finished) {
          return;
        }
        inst->compositorSliding = false;
        inst->hideOpacity = visible ? 1.0F : 0.0F;
        syncBarSurfaceChrome(*inst);
        if (inst->surface != nullptr) {
          inst->surface->requestRedraw();
        }
        if (onSettled) {
          onSettled();
        }
      }
  );
  syncBarSurfaceChrome(instance);
  instance.surface->requestRedraw();
  return true;
}

void Bar::syncBarSlideLayerTransform(BarInstance& instance) const {
  if (instance.slideRoot == nullptr) {
    return;
  }
  MotionService::Reveal pose;
  if (!instance.compositorSlide && !barHidesByIsland(instance.barConfig)
      && (barSupportsSlideBehavior(instance.barConfig)
          || instance.ipcLayoutReleased
          || instance.hideOpacity < 0.999F)) {
    pose = MotionService::instance().reveal(instance.hideOpacity);
  }
  instance.slideRoot->setPosition(instance.slideHiddenDx * pose.away, instance.slideHiddenDy * pose.away);
  instance.slideRoot->setOpacity(pose.opacity);
}

void Bar::applyBarCompositorBlur(BarInstance& instance) const {
  if (instance.surface == nullptr) {
    return;
  }
  const bool frosted = instance.veil != 0.0F && barIsBare(instance.barConfig);
  if ((!instance.barConfig.compositorBlur && !frosted) || !barContentVisuallyShown(instance)) {
    instance.surface->clearGlassCard();
    syncIslandShapes(instance, false); // a hidden bar keeps no island glass
    return;
  }

  if (instance.bg == nullptr) {
    return;
  }
  if (instance.barConfig.islands && syncIslandShapes(instance, false)) {
    return;
  }
  // The bar paints its own fill: the glass takes no tint. A full-width bar is plain blur; its rim and lens would cost a
  // backdrop copy every frame under video.
  const glass::Material material = instance.barConfig.islands ? Style::islandGlassUntinted() : glass::kBlurOnly;
  const auto card = [&](GlassRect rect, GlassRadius radius, float opacity) {
    return GlassCard{
        .rect = rect, .radius = radius, .material = material, .opacity = opacity, .node = instance.sceneRoot.get()
    };
  };
  std::vector<GlassCard> cards;
  if (instance.barConfig.islands) {
    for (std::size_t i = 0; i < instance.islandCount(); ++i) {
      const Box* island = instance.islandBox(i);
      // A side island that stepped aside for the overview shrinks to nothing.
      if (island == nullptr || !island->visible() || island->width() < 1.0F || island->height() < 1.0F) {
        continue;
      }
      float x = 0.0F;
      float y = 0.0F;
      Node::absolutePosition(island, x, y);
      cards.push_back(
          card(
              {x, y, island->width(), island->height()}, Style::pillRadius(island->width(), island->height()),
              islandOpacity(instance, *island)
          )
      );
    }
  } else {
    float absX = 0.0F;
    float absY = 0.0F;
    Node::absolutePosition(instance.bg, absX, absY);
    const auto concave = barConcaveShape(instance.barConfig);
    // The bg node holds the flares; the card rect is the body inside them.
    const RectInsets& inset = concave.logicalInset;
    const GlassRect body{
        absX + inset.left, absY + inset.top,
        std::max(0.0F, instance.bg->width() - inset.left - inset.right),
        std::max(0.0F, instance.bg->height() - inset.top - inset.bottom),
    };
    cards.push_back(card(
        body,
        glassCorners(concave.corners, concave.radii, std::min(body.width, body.height) * 0.5F, concave.flareAcross),
        instance.slideRoot->opacity() * (instance.barConfig.compositorBlur ? 1.0F : bar_frost::blurUnder(instance.veil))
    ));
  }
  instance.surface->setGlassCards(cards);
}

void Bar::startHideFadeOut(BarInstance& instance) {
  autoLayerMotionStarted(instance);
  const auto settled = [inst = &instance, this] {
    if (inst->surface == nullptr) {
      return;
    }
    syncBarAutoHideInputRegion(*inst);
    syncBarSurfaceChrome(*inst);
    inst->surface->requestRedraw();
    finishAutoLayerTransition(*inst);
  };
  revealBar(instance, false, settled);
  syncBarSurfaceChrome(instance);
  if (instance.surface != nullptr) {
    instance.surface->requestRedraw();
  }
}

BarInstance* Bar::instanceForSurface(Surface* surface) const noexcept {
  if (surface == nullptr) {
    return nullptr;
  }
  const auto it = m_surfaceMap.find(surface);
  return it != m_surfaceMap.end() ? it->second : nullptr;
}

BarInstance* Bar::instanceForOutput(wl_output* output) const noexcept { return instanceForBar(output, {}); }

BarInstance* Bar::instanceForBar(wl_output* output, std::string_view barName) const noexcept {
  if (output == nullptr) {
    return nullptr;
  }

  for (const auto& instance : m_instances) {
    if (instance == nullptr || instance->output != output || instance->surface == nullptr) {
      continue;
    }
    if (barName.empty() || instance->barConfig.name == barName) {
      return instance.get();
    }
  }
  return nullptr;
}

