#include "config/change.h"
#include "config/config.h"
#include "config/config_watcher.h"
#include "config/resolve.h"
#include "config/store.h"
#include "core/log.h"
#include "core/screen_activity_recorder.h"
#include "desktop-unstable-v1-protocol.h"
#include "input/cursor.h"
#include "input/eis.h"
#include "input/gestures.h"
#include "input/input_capture.h"
#include "input/keyboard.h"
#include "input/keyboard_leds.h"
#include "input/orientation_watch.h"
#include "input/seat.h"
#include "input/system_keymap.h"
#include "input/text_input.h"
#include "layer/layer_surface.h"
#include "layout/scrolling.h"
#include "lock/session_lock.h"
#include "output/auto_rotate.h"
#include "output/display_layouts.h"
#include "output/display_store.h"
#include "output/identity.h"
#include "output/lid_hold.h"
#include "output/magnifier.h"
#include "output/mirror.h"
#include "output/output.h"
#include "overview/overview.h"
#include "scene/effect_registry.h"
#include "scene/hint_rect.h"
#include "scene/popup_motion.h"
#include "scene/quit_confirm.h"
#include "server/allocator.h"
#include "server/backend_manager.h"
#include "server/desktop_output_manager.h"
#include "server/desktop_settings_manager.h"
#include "server/desktop_shell.h"
#include "server/ipc.h"
#include "server/output_manager_apply.h"
#include "server/server.h"
#include "server/still_capture.h"
#include "server/server_events_internal.h"
#include "view/close_snapshots.h"
#include "view/popup.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "xwayland/xwayland.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace andromeda {

  namespace {
    constexpr Logger kLog("server");
    // A keyboard that folds away or comes off reports its switch and its devices one after the other, and devices
    // appear one by one at startup and after a session switch.
    constexpr int kTabletUseSettleMs = 500;

    bool outputStateMatchesCurrentBackend(const wlr_output_state& state, const wlr_output& output) {
      if ((state.committed & WLR_OUTPUT_STATE_MODE) != 0) {
        if (state.mode_type == WLR_OUTPUT_STATE_MODE_FIXED) {
          if (state.mode != output.current_mode) {
            return false;
          }
        } else if (
            output.current_mode != nullptr
            || state.custom_mode.width != output.width
            || state.custom_mode.height != output.height
            || state.custom_mode.refresh != output.refresh
        ) {
          return false;
        }
      }
      if ((state.committed & WLR_OUTPUT_STATE_SCALE) != 0
          && wl_fixed_from_double(state.scale) != wl_fixed_from_double(output.scale)) {
        return false;
      }
      if ((state.committed & WLR_OUTPUT_STATE_TRANSFORM) != 0 && state.transform != output.transform) {
        return false;
      }
      const bool adaptiveSyncEnabled = output.adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED;
      return (state.committed & WLR_OUTPUT_STATE_ADAPTIVE_SYNC_ENABLED) == 0
          || state.adaptive_sync_enabled == adaptiveSyncEnabled;
    }

    // `output` as output management reports it now, in the shape an apply saves: without a panel's turn, which moves
    // the displays beside it too.
    SavedOutput liveSavedOutput(const Output& output, bool mirror) {
      const wlr_output& wlr = *output.wlr();
      const wlr_box box = output.layoutBox();
      const std::array<int, 2> shift = output.turnShift();
      return {
          .name = savedOutputName(output.identity()),
          .enabled = output.desktopEnabled() || mirror,
          .mode = wlr.current_mode != nullptr
              ? SavedMode{wlr.current_mode->width, wlr.current_mode->height, wlr.current_mode->refresh}
              : SavedMode{wlr.width, wlr.height, wlr.refresh},
          .position = mirror ? std::nullopt : std::optional(std::array{box.x - shift[0], box.y - shift[1]}),
          .scale = wlr.scale,
          .transform = static_cast<int>(output.chosenTransform()),
          .adaptiveSync = wlr.adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED,
      };
    }

    wlr_output_mode* listedMode(wlr_output& output, const SavedMode& saved) {
      wlr_output_mode* mode = nullptr;
      wl_list_for_each(mode, &output.modes, link) {
        if (mode->width == saved.width && mode->height == saved.height && mode->refresh == saved.refreshMHz) {
          return mode;
        }
      }
      return nullptr;
    }

    // Sets the keys `saved` holds on a head built from live state. A mode the output does not list is kept as it is,
    // except on an output with no mode list (headless, virtual), which takes it as a custom mode.
    void applySavedHead(wlr_output_head_v1_state& state, wlr_output& output, const SavedOutput& saved) {
      if (saved.enabled) {
        state.enabled = *saved.enabled;
      }
      if (saved.mode) {
        if (wlr_output_mode* match = listedMode(output, *saved.mode); match != nullptr) {
          state.mode = match;
        } else if (wl_list_empty(&output.modes)) {
          state.mode = nullptr;
          state.custom_mode.width = saved.mode->width;
          state.custom_mode.height = saved.mode->height;
          state.custom_mode.refresh = saved.mode->refreshMHz;
        }
      }
      if (saved.position) {
        state.x = (*saved.position)[0];
        state.y = (*saved.position)[1];
      }
      if (saved.scale) {
        state.scale = static_cast<float>(*saved.scale);
      }
      if (saved.transform) {
        state.transform = static_cast<wl_output_transform>(*saved.transform);
      }
      if (saved.adaptiveSync) {
        state.adaptive_sync_enabled = *saved.adaptiveSync;
      }
    }

    // A client reads and requests what the display shows. While a panel is turned with the computer, a transform it
    // leaves alone is the one its user chose, and a place includes the shift the turn caused.
    SavedOutput requestedSavedOutput(const OutputManagerApply::RequestedHead& entry) {
      const wlr_output_head_v1_state& state = entry.head->state;
      const std::string& name = entry.live.name;
      const bool mirror = entry.wasMirror;
      const std::array<int, 2> shift = entry.output->turnShift();
      // wlroots zero-fills a disable_head request: it asks for nothing but the head off.
      if (!state.enabled) {
        return {
            .name = name,
            .enabled = false,
            .mode = std::nullopt,
            .position = std::nullopt,
            .scale = std::nullopt,
            .transform = std::nullopt,
            .adaptiveSync = std::nullopt,
        };
      }
      return {
          .name = name,
          .enabled = state.enabled,
          .mode = state.mode != nullptr ? SavedMode{state.mode->width, state.mode->height, state.mode->refresh}
                                        : SavedMode{
                                              state.custom_mode.width, state.custom_mode.height,
                                              state.custom_mode.refresh
                                          },
          .position = mirror ? std::nullopt
                             : std::optional(std::array{state.x - shift[0], state.y - shift[1]}),
          .scale = state.scale,
          .transform =
              state.transform == entry.shownTransform ? entry.live.transform : std::optional<int>(state.transform),
          .adaptiveSync = state.adaptive_sync_enabled,
      };
    }
  } // namespace

  void Server::onNewOutput(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newOutput);
    self->addOutput(static_cast<wlr_output*>(data));
  }

  void Server::onSetGamma(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_setGamma);
    auto* event = static_cast<wlr_gamma_control_manager_v1_set_gamma_event*>(data);
    if (Output* out = self->outputFromWlr(event->output)) {
      out->onGammaChanged(event->control);
    }
  }

  void Server::addOutput(wlr_output* output) {
    // The kernel marks a VR headset as not for desktops: as a screen it would hold windows and the pointer out of sight.
    if (output->non_desktop) {
      kLog.info("output {} is a headset, not a screen: left alone", output->name);
      return;
    }
    if (!m_pendingOutputName.empty()) {
      // Before the Output exists: adding it to the layout advertises the name to clients, and it cannot change after.
      wlr_output_set_name(output, m_pendingOutputName.c_str());
    }
    m_outputs.push_back(std::make_unique<Output>(*this, output));
    applyConfiguredMirrors();
    scheduleDisplacedViewRestore();
    markDirty(Dirty::Backdrop | Dirty::Banner | Dirty::QuitConfirm);
    m_magnifier->outputsChanged();
    if (sessionLocked()) {
      updateLockBlank();
      raiseLockTree();
    }
    if (m_sessionLock != nullptr) {
      m_sessionLock->outputsChanged();
    }
    updateOutputManagerConfig();
    refreshSurfaceScales();
    scheduleDisplayLayoutRestore();
    scheduleLidHoldReconcile();
    // Startup shows every output's diagnostics once the banner exists; a later hotplug may bring a shadowed table.
    if (m_configBanner != nullptr
        && !shadowedRootOutputTables(config(), configRootOutputTables(), m_outputs.back()->identity()).empty()) {
      showConfigDiagnostics();
    }
  }

  void Server::removeOutput(Output* output) {
    abortOutputManagerApply();
    dismissSnapChrome();
    // Before this output's layer surfaces close: a still's overlay is one of them.
    if (m_stillCapture != nullptr) {
      m_stillCapture->outputRemoved(*output);
    }
    for (const auto& entry : m_outputs) {
      if (entry->mirrorSource() == output) {
        entry->setMirrorSource(nullptr);
      }
    }
    const bool hadRuntimeEffect = output->screenEffectSlot().runtimeSelector.has_value();
    m_overview->onOutputRemoved(output);
    output->invalidateRefs();
    m_gestures->cancelForOutput(output);
    if (!m_cursor->isPassthrough()) {
      m_cursor->resetMode();
    }
    m_effects.removeOutput(output);
    if (m_insertHint != nullptr && m_insertHint->output() == output) {
      m_insertHint->hideImmediate();
    }
    std::erase_if(m_popupReturns, [output](const auto& picture) { return picture->animatesOn(output); });
    m_closeSnapshots->removeFor(*output);
    // wlroots 0.20 does not track output lifetime for layer surfaces, so their wlr_output pointer would dangle once the
    // output is freed. Destroy them now while the wlr_output is still valid.
    closeLayerSurfaces(output->wlr());

    Output* fallback = nullptr;
    for (const auto& entry : m_outputs) {
      // Prefer a live monitor: rehoming windows onto a disabled one would
      // strand them off-screen.
      if (entry.get() != output && entry->onDesktop()) {
        fallback = entry.get();
        break;
      }
    }

    reassignOutputViews(output, fallback);
    if (m_scratchpadManager != nullptr) {
      m_scratchpadManager->releaseOutput(output);
    }

    if (m_sessionLock != nullptr) {
      m_sessionLock->forgetOutput(output->wlr());
    }
    std::erase_if(m_outputs, [output](const std::unique_ptr<Output>& entry) { return entry.get() == output; });
    if (!m_stopping) {
      m_magnifier->outputsChanged();
      // A still may have waited for the removed screen's theme fade alone.
      if (m_stillCapture != nullptr) {
        m_stillCapture->screenIdle();
      }
    }
    if (m_ipc != nullptr) {
      m_ipc->notifyConfiguredWork();
    }
    updatePresenting();
    if (hadRuntimeEffect && !m_stopping) {
      m_effects.prepare(m_renderer);
    }
    markDirty(Dirty::Banner | Dirty::QuitConfirm);
    if (sessionLocked()) {
      updateLockBlank();
    }
    if (m_sessionLock != nullptr) {
      m_sessionLock->outputsChanged();
    }
    updateOutputManagerConfig();
    if (!m_stopping) {
      m_focus.refocusAfterUnplug();
    }
    // Scratchpad and pinned views rehome without going through setWorkspace.
    refreshSurfaceScales();
    scheduleDisplayLayoutRestore();
    scheduleLidHoldReconcile();
  }

  void Server::reassignOutputViews(Output* source, Output* destination, bool joinActive) {
    if (source == nullptr || source == destination) {
      return;
    }
    WorkspaceGroup* sourceGroup = source->workspaceGroup();
    Workspace* targetWorkspace = destination != nullptr && destination->workspaceGroup() != nullptr
        ? destination->workspaceGroup()->active()
        : nullptr;
    if (sourceGroup != nullptr) {
      for (size_t index = 0; index < sourceGroup->workspaceCount(); ++index) {
        sourceGroup->workspaceAt(index)->invalidateLaunchReservations();
      }
    }
    const wlr_box sourceBox = source->layoutBox();
    const char* sourceName = source->wlr()->name;
    if (sourceGroup != nullptr
        && sourceGroup->active() != nullptr
        && !sourceGroup->active()->displacedWorkspace()
        && sourceName != nullptr) {
      const auto existing = std::ranges::find_if(m_displacedWorkspaceSelections, [sourceName](const auto& selection) {
        return selection.outputName == sourceName;
      });
      if (existing == m_displacedWorkspaceSelections.end()) {
        m_displacedWorkspaceSelections.push_back({
            .outputName = sourceName,
            .workspaceName = sourceGroup->active()->name(),
            .workspaceIndex = sourceGroup->active()->index(),
            .workspaceNamed = sourceGroup->active()->named(),
        });
      }
    }
    const auto rememberWorkspace = [this](Workspace* workspace, Output* output, bool tiledOnly) {
      std::shared_ptr<const DisplacedWorkspace> origin = workspace->displacedWorkspace();
      if (!origin) {
        const OutputIdentity identity = output->identity();
        origin = std::make_shared<const DisplacedWorkspace>(DisplacedWorkspace{
            .outputName = std::string(identity.connector),
            .outputMake = std::string(identity.make),
            .outputModel = std::string(identity.model),
            .outputSerial = std::string(identity.serial),
            .workspaceName = workspace->name(),
            .workspaceIndex = workspace->index(),
            .workspaceNamed = workspace->named(),
            .configGeneration = configStore().generation(),
            .layoutModeOverride = workspace->layoutModeOverride(),
        });
      }
      const wlr_box outputBox = output->layoutBox();
      const LayoutCapture capture = workspace->scrollingLayout() != nullptr
          ? workspace->scrollingLayout()->captureStateForViewport(workspace->scrollViewportExtent())
          : workspace->layout().captureState();
      for (const auto& view : m_registry.placementRoots()) {
        if (view->workspace() != workspace || view->displacedHome()) {
          continue;
        }
        const auto member = std::ranges::find_if(capture.members, [view = view.get()](const LayoutMember& entry) {
          return entry.view == view;
        });
        if (tiledOnly && member == capture.members.end()) {
          continue;
        }
        if (view->floating()) {
          view->rememberFloatingPosition();
        }
        View::DisplacedHome home{
            .outputName = origin->outputName,
            .workspaceName = origin->workspaceName,
            .workspaceIndex = origin->workspaceIndex,
            .workspaceNamed = origin->workspaceNamed,
            .layoutSnapshot = nullptr,
            .layoutMember = 0,
            .ownsNamedScrollingColumnExtent = view->m_ownsNamedScrollingColumnExtent,
            .pendingNamedScrollingColumnExtentPx = std::nullopt,
            .pendingNamedScrollingColumnExtent = std::nullopt,
            .layoutModeOverride = workspace->layoutModeOverride(),
            .floatingOutputPosition = std::nullopt,
            .configGeneration = configStore().generation(),
            .layoutProtectionOnly = tiledOnly,
            .workspaceOrigin = origin,
        };
        if (view->floating() && outputBox.width > 0 && outputBox.height > 0) {
          home.floatingOutputPosition = {{
              static_cast<double>(view->layoutTargetX() - outputBox.x) / outputBox.width,
              static_cast<double>(view->layoutTargetY() - outputBox.y) / outputBox.height,
          }};
        }
        if (member != capture.members.end()) {
          home.layoutSnapshot = capture.snapshot;
          home.layoutMember = member->id;
        }
        view->markDisplaced(std::move(home));
      }
      return origin;
    };

    if (sourceGroup != nullptr) {
      std::vector<View*> leaving;
      for (const auto& view : m_registry.placementRoots()) {
        Workspace* workspace = view->workspace();
        if (workspace == nullptr || workspace->group() != sourceGroup) {
          continue;
        }
        leaving.push_back(view.get());
      }

      struct EvacuatedWorkspace {
        std::shared_ptr<WorkspaceLaunchAnchor> source;
        std::shared_ptr<const DisplacedWorkspace> origin;
        ResolvedLayoutConfig layout;
        std::optional<LayoutMode> layoutOverride;
        LayoutCapture capture;
        std::vector<View*> views;
        View* focused = nullptr;
      };
      std::vector<EvacuatedWorkspace> workspaces;
      // Capture every source before moving a view. Reservation anchors keep
      // dynamic reconciliation from deleting the batches still being moved.
      for (size_t index = 0; index < sourceGroup->workspaceCount(); ++index) {
        Workspace* workspace = sourceGroup->workspaceAt(index);
        refreshDisplacedWorkspace(*workspace);
        EvacuatedWorkspace batch{
            .source = workspace->reserveForLaunch(),
            .origin = rememberWorkspace(workspace, source, false),
            .layout = workspace->layoutConfig(),
            .layoutOverride = workspace->layoutModeOverride(),
            .capture = workspace->scrollingLayout() != nullptr
                ? workspace->scrollingLayout()->captureStateForViewport(workspace->scrollViewportExtent())
                : workspace->layout().captureState(),
            .views = {},
            .focused = workspace->focusedView(),
        };
        for (View* view : leaving) {
          if (view->workspace() == workspace) {
            batch.views.push_back(view);
          }
        }
        if (!batch.views.empty()) {
          workspaces.push_back(std::move(batch));
        }
      }

      bool protectedFallback = false;
      for (const EvacuatedWorkspace& batch : workspaces) {
        const bool hasOrdinaryViews =
            std::ranges::any_of(batch.views, [](const View* view) { return !view->pinned(); });
        const bool join = joinActive && targetWorkspace != nullptr;
        Workspace* refuge = hasOrdinaryViews && !join
            ? displacedWorkspaceDestination(batch.origin, destination, source)
            : targetWorkspace;
        // A joined active workspace keeps its own layout, even when it is itself a refuge.
        const bool separate = !join && refuge != nullptr && refuge->displacedWorkspace() != nullptr;
        const auto hold = refuge != nullptr ? refuge->reserveForLaunch() : nullptr;
        bool capturedLayout = false;
        if (separate) {
          refuge->applyLayoutConfig(batch.layout);
          if (batch.layoutOverride) {
            refuge->overrideLayoutMode(*batch.layoutOverride);
          }
          capturedLayout = batch.capture.snapshot != nullptr
              && refuge->layout().restoreState(*batch.capture.snapshot, batch.capture.members);
        } else if (refuge != nullptr && !protectedFallback) {
          // Only exhausted inventories need to mix with a native workspace.
          // Keep its clean layout available for the existing restore path.
          rememberWorkspace(refuge, refuge->group()->output(), true);
          protectedFallback = true;
        }
        for (View* view : batch.views) {
          if (view->displacedHome() && view->displacedHome()->layoutProtectionOnly) {
            View::DisplacedHome home = *view->displacedHome();
            home.layoutProtectionOnly = false;
            view->markDisplaced(std::move(home));
          }
          const bool floating = view->floating();
          Workspace* target = view->pinned() ? targetWorkspace : refuge;
          if (target != nullptr && target->group() != nullptr && target->group()->output() != nullptr) {
            view->remapRestoreBoxes(sourceBox, target->group()->output()->layoutBox());
          }
          view->setWorkspace(target, !capturedLayout || target != refuge);
          if (floating && target != nullptr) {
            view->restoreFloatingPosition(false);
          }
        }
        if (separate) {
          refuge->setFocusedView(batch.focused);
          if (capturedLayout && refuge->scrollingLayout() != nullptr) {
            refuge->scrollingLayout()->restoreSnapshotViewport(
                *batch.capture.snapshot, refuge->scrollViewportExtent(), false
            );
          }
          refuge->markArrange(false);
        }
      }
    }
    if (m_scratchpadManager != nullptr) {
      m_scratchpadManager->moveOutput(source, destination);
    }
    if (sourceGroup != nullptr) {
      // A disabled output draws no frame to finish its now-empty layouts.
      sourceGroup->reconcileDynamic();
      sourceGroup->flushArrange();
    }
  }

  void Server::refreshDisplacedWorkspace(Workspace& workspace) {
    const auto& origin = workspace.displacedWorkspace();
    if (!origin) {
      return;
    }
    const auto belongsToOrigin = [&origin](const View::DisplacedHome& home) {
      return home.outputName == origin->outputName
          && home.workspaceName == origin->workspaceName
          && home.workspaceIndex == origin->workspaceIndex
          && home.workspaceNamed == origin->workspaceNamed;
    };
    // An unmapped peer still needs its slot in the original complete snapshot.
    // Otherwise the live temporary layout is authoritative, including edits
    // and new members made while the original output was absent.
    if (std::ranges::any_of(m_registry.all(), [&belongsToOrigin](const auto& view) {
          return !view->mapped()
              && view->displacedHome()
              && view->displacedHome()->layoutSnapshot
              && belongsToOrigin(*view->displacedHome());
        })) {
      return;
    }
    const LayoutCapture capture = workspace.scrollingLayout() != nullptr
        ? workspace.scrollingLayout()->captureStateForViewport(workspace.scrollViewportExtent())
        : workspace.layout().captureState();
    for (const LayoutMember& member : capture.members) {
      View* view = member.view;
      if (view == nullptr || !view->mapped() || !view->displacedHome() || !belongsToOrigin(*view->displacedHome())) {
        continue;
      }
      View::DisplacedHome home = *view->displacedHome();
      home.layoutSnapshot = capture.snapshot;
      home.layoutMember = member.id;
      home.layoutModeOverride = workspace.layoutModeOverride();
      home.configGeneration = configStore().generation();
      home.ownsNamedScrollingColumnExtent = view->m_ownsNamedScrollingColumnExtent;
      view->markDisplaced(std::move(home));
    }
  }

  Workspace* Server::displacedWorkspaceDestination(
      const std::shared_ptr<const DisplacedWorkspace>& home, Output* preferred, Output* excluded
  ) {
    const auto onOutput = [&](Output* output) -> Workspace* {
      if (output == nullptr
          || output == excluded
          || !output->desktopEnabled()
          || !output->wlr()->enabled
          || output->workspaceGroup() == nullptr) {
        return nullptr;
      }
      return output->workspaceGroup()->displacedDestination(home);
    };
    if (Workspace* workspace = onOutput(preferred)) {
      return workspace;
    }
    for (const auto& output : m_outputs) {
      if (output.get() != preferred) {
        if (Workspace* workspace = onOutput(output.get())) {
          return workspace;
        }
      }
    }
    if (preferred != nullptr
        && preferred != excluded
        && preferred->wlr()->enabled
        && preferred->workspaceGroup() != nullptr) {
      kLog.warn(
          "all enabled outputs reached the workspace limit; merging displaced workspace {} from {}",
          Private{home->workspaceName}, home->outputName
      );
      WorkspaceGroup* group = preferred->workspaceGroup();
      if (!group->active()->displacedWorkspace()) {
        return group->active();
      }
      for (size_t index = 0; index < group->workspaceCount(); ++index) {
        if (!group->workspaceAt(index)->displacedWorkspace()) {
          return group->workspaceAt(index);
        }
      }
    }
    return nullptr;
  }

  std::optional<std::vector<SavedOutput>> Server::liveDisplayLayout(std::span<const Output* const> heldOff) {
    std::vector<SavedOutput> outputs;
    std::vector<std::string> names;
    for (const auto& output : m_outputs) {
      outputs.push_back(liveSavedOutput(*output, output->mirrorSource() != nullptr));
      if (lidHoldsOff(*output) || std::ranges::contains(heldOff, output.get())) {
        outputs.back().enabled = policyOutputEnabled(*output);
      }
      names.push_back(outputs.back().name);
    }
    if (outputs.empty() || !distinctOutputNames(names)) {
      return std::nullopt;
    }
    return outputs;
  }

  // Outputs of one hotplug arrive one by one in a single dispatch: the idle sees the whole set.
  void Server::scheduleDisplayLayoutRestore() {
    if (m_displayLayoutRestoreIdle != nullptr) {
      return;
    }
    m_displayLayoutRestoreIdle =
        wl_event_loop_add_idle(wl_display_get_event_loop(m_display), onDisplayLayoutRestoreIdle, this);
  }

  void Server::onDisplayLayoutRestoreIdle(void* data) {
    auto* server = static_cast<Server*>(data);
    server->m_displayLayoutRestoreIdle = nullptr;
    server->restoreDisplayLayout();
  }

  void Server::restoreDisplayLayout() {
    const std::optional<std::vector<SavedOutput>> live = liveDisplayLayout();
    // A DPMS-off output refuses mode, scale and transform changes: the wake schedules the restore again. A panel
    // under a closed lid keeps those keys until the lid opens, which restores again.
    if (!live || m_displayLayouts == nullptr
        || std::ranges::any_of(m_outputs, [](const auto& output) { return output->dpmsOff() && !output->lidDark(); })) {
      return;
    }
    std::vector<std::string> names;
    for (const SavedOutput& output : *live) {
      names.push_back(output.name);
    }
    const std::vector<SavedOutput>* saved = m_displayLayouts->find(names);
    if (saved == nullptr) {
      return;
    }
    std::vector<SavedOutput> wanted = *saved;
    std::vector<HeldOutputEnable> heldEnables;
    bool differs = false;
    for (SavedOutput& output : wanted) {
      const auto target = std::ranges::find_if(m_outputs, [&output](const auto& candidate) {
        return savedOutputName(candidate->identity()) == output.name;
      });
      // config.toml wins over every saved display state.
      for (const std::string& key : configOwnedOutput(config(), configRootOutputTables(), (*target)->identity()).keys) {
        dropSavedKey(output, key);
      }
      // Keys an apply cannot set compare as unchanged: a mirror keeps its place, a display keeps a mode it no longer
      // lists.
      if ((*target)->mirrorSource() != nullptr) {
        output.position.reset();
      }
      // A held panel's saved enable is this set's choice for when the lid opens: the apply leaves the panel off and
      // records the choice when it commits. liveDisplayLayout reports the panel as its policy, so the two compare like
      // with like.
      if (lidHoldsOff(**target)) {
        if (output.enabled && *output.enabled != policyOutputEnabled(**target)) {
          heldEnables.push_back({.name = output.name, .enabled = *output.enabled});
        }
        output.enabled.reset();
      }
      if ((*target)->lidDark()) {
        output.mode.reset();
        output.scale.reset();
        output.transform.reset();
        output.adaptiveSync.reset();
      }
      if (wlr_output& wlr = *(*target)->wlr();
          output.mode && !wl_list_empty(&wlr.modes) && listedMode(wlr, *output.mode) == nullptr) {
        output.mode.reset();
      }
      const auto now = std::ranges::find(*live, output.name, &SavedOutput::name);
      SavedOutput unchanged;
      unchanged.name = output.name;
      differs = differs || changedOutputKeys(*now, output) != unchanged;
    }
    if (!differs) {
      // No apply runs: the set is connected now, so its held choices hold now.
      for (const HeldOutputEnable& held : heldEnables) {
        rememberHeldOutputEnable(held);
      }
      return;
    }
    kLog.info("outputs {}: restoring their saved layout", names);
    std::ranges::sort(names);
    applyOutputManagerConfig(
        QueuedOutputLayout{
            .names = std::move(names), .outputs = std::move(wanted), .heldEnables = std::move(heldEnables)
        },
        false
    );
  }

  // Deferred to idle: outputs come back one at a time, and a returning one has no workspace group until addOutput is
  // done with it.
  void Server::scheduleDisplacedViewRestore() {
    if (m_displacedRestoreIdle != nullptr) {
      return;
    }
    m_displacedRestoreIdle = wl_event_loop_add_idle(wl_display_get_event_loop(m_display), onDisplacedRestoreIdle, this);
    if (m_displacedRestoreIdle == nullptr) {
      kLog.error("failed to register displaced window restore idle source");
    }
  }

  void Server::onDisplacedRestoreIdle(void* data) {
    auto* server = static_cast<Server*>(data);
    server->m_displacedRestoreIdle = nullptr;
    server->restoreDisplacedViews();
  }

  void Server::restoreDisplacedViews() {
    Output* fallback = outputFromWlr(preferredOutput());
    if (fallback == nullptr) {
      return;
    }
    // A returning output's new mode sets its usable area only at its next frame; scroll anchors restore against it.
    for (const auto& output : m_outputs) {
      output->flushLayerArrange();
    }
    const auto nativeFallback = [](WorkspaceGroup* group) -> Workspace* {
      if (group->active() != nullptr && !group->active()->displacedWorkspace()) {
        return group->active();
      }
      for (size_t index = 0; index < group->workspaceCount(); ++index) {
        Workspace* workspace = group->workspaceAt(index);
        if (!workspace->displacedWorkspace()) {
          return workspace;
        }
      }
      return nullptr;
    };
    for (const auto& output : m_outputs) {
      if (WorkspaceGroup* group = output->workspaceGroup()) {
        for (size_t index = 0; index < group->workspaceCount(); ++index) {
          refreshDisplacedWorkspace(*group->workspaceAt(index));
        }
      }
    }
    std::vector<View*> displaced;
    for (const auto& entry : m_registry.all()) {
      if (entry->displacedHome()) {
        displaced.push_back(entry.get());
      }
    }
    const auto homeIsAvailable = [this](const View* view) {
      const View::DisplacedHome& home = *view->displacedHome();
      Output* output = outputFromName(home.outputName);
      return output != nullptr && output->workspaceGroup() != nullptr;
    };
    // Available homes go first, before refugees can occupy their layouts.
    // Within an output, resolving and populating numbered workspaces in order
    // lets a dynamic group create workspace N+1 before it is requested.
    std::ranges::sort(displaced, [homeIsAvailable](const View* lhs, const View* rhs) {
      const View::DisplacedHome& left = *lhs->displacedHome();
      const View::DisplacedHome& right = *rhs->displacedHome();
      const bool leftAvailable = homeIsAvailable(lhs);
      const bool rightAvailable = homeIsAvailable(rhs);
      if (leftAvailable != rightAvailable) {
        return leftAvailable;
      }
      if (leftAvailable && left.layoutProtectionOnly != right.layoutProtectionOnly) {
        return !left.layoutProtectionOnly;
      }
      if (left.outputName != right.outputName) {
        return left.outputName < right.outputName;
      }
      return left.workspaceIndex != right.workspaceIndex ? left.workspaceIndex < right.workspaceIndex
                                                         : left.workspaceName < right.workspaceName;
    });

    struct RestoredViewport {
      std::shared_ptr<const LayoutSnapshot> snapshot;
      Workspace* workspace = nullptr;
      bool geometryUnchanged = false;
    };
    std::vector<RestoredViewport> restoredViewports;
    size_t restored = 0;

    for (size_t first = 0; first < displaced.size();) {
      const View::DisplacedHome groupHome = *displaced[first]->displacedHome();
      size_t last = first + 1;
      while (last < displaced.size()) {
        const View::DisplacedHome& candidate = *displaced[last]->displacedHome();
        if (candidate.outputName != groupHome.outputName
            || candidate.workspaceName != groupHome.workspaceName
            || candidate.workspaceIndex != groupHome.workspaceIndex
            || candidate.workspaceNamed != groupHome.workspaceNamed
            || candidate.layoutProtectionOnly != groupHome.layoutProtectionOnly) {
          break;
        }
        ++last;
      }

      Output* target = outputFromName(groupHome.outputName);
      WorkspaceGroup* targetGroup = target != nullptr ? target->workspaceGroup() : nullptr;
      const bool homeAvailable = targetGroup != nullptr;
      Workspace* workspace = nullptr;
      std::shared_ptr<WorkspaceLaunchAnchor> refugeHold;
      if (!homeAvailable) {
        for (size_t index = first; index < last; ++index) {
          View* view = displaced[index];
          if (view->pinned() && view->workspace() == nullptr) {
            view->setWorkspace(fallback->workspaceGroup()->active());
            view->restoreFloatingPosition(false);
            ++restored;
          }
        }
        const bool needsRefuge = std::ranges::any_of(
            displaced.begin() + static_cast<std::ptrdiff_t>(first),
            displaced.begin() + static_cast<std::ptrdiff_t>(last),
            [](const View* view) { return !view->pinned() && view->workspace() == nullptr; }
        );
        if (!needsRefuge) {
          first = last;
          continue;
        }
        workspace = groupHome.workspaceOrigin ? displacedWorkspaceDestination(groupHome.workspaceOrigin, fallback)
                                              : fallback->workspaceGroup()->active();
        if (workspace == nullptr || !workspace->displacedWorkspace()) {
          if (workspace != nullptr) {
            for (size_t index = first; index < last; ++index) {
              View* view = displaced[index];
              if (view->workspace() == nullptr) {
                const bool floating = view->floating();
                view->setWorkspace(workspace);
                if (floating) {
                  view->restoreFloatingPosition(false);
                }
                ++restored;
              }
            }
          }
          first = last;
          continue;
        }
        refugeHold = workspace->reserveForLaunch();
        targetGroup = workspace->group();
        target = targetGroup->output();
      } else if (groupHome.workspaceNamed) {
        workspace = targetGroup->workspaceNamed(groupHome.workspaceName);
      } else {
        if (targetGroup->dynamic()) {
          // A recreated dynamic group starts with its configured names and
          // sentinel. Materialize the saved anonymous position before
          // restoring its surviving windows.
          while (targetGroup->workspaceCount() <= groupHome.workspaceIndex) {
            if (targetGroup->insertDynamicWorkspace(targetGroup->workspaceCount()) == nullptr) {
              break;
            }
          }
        }
        workspace = targetGroup->workspaceAt(groupHome.workspaceIndex);
        if (targetGroup->dynamic() && workspace != nullptr && (workspace->named() || workspace->displacedWorkspace())) {
          workspace = targetGroup->insertDynamicWorkspace(groupHome.workspaceIndex);
        }
      }
      if (workspace != nullptr && workspace->displacedWorkspace() && homeAvailable) {
        workspace = nullptr;
      }
      const bool selectorMatched = workspace != nullptr;
      if (workspace == nullptr) {
        workspace = nativeFallback(targetGroup);
      }
      if (workspace == nullptr) {
        first = last;
        continue;
      }
      const auto applyPendingNamedScrollingColumnExtent = [workspace](View* view, const View::DisplacedHome& home) {
        if ((!home.pendingNamedScrollingColumnExtentPx && !home.pendingNamedScrollingColumnExtent)
            || !view->namedScrollingColumnName()) {
          return;
        }
        ScrollingLayout* scrolling = workspace->scrollingLayout();
        const int column = scrolling != nullptr ? scrolling->columnOf(view) : -1;
        if (column >= 0) {
          if (home.pendingNamedScrollingColumnExtentPx) {
            scrolling->setWidthFromPixels(
                column, workspace->scrollViewportExtent(), *home.pendingNamedScrollingColumnExtentPx
            );
          } else if (home.pendingNamedScrollingColumnExtent) {
            scrolling->setWidthFraction(column, *home.pendingNamedScrollingColumnExtent);
          }
          workspace->markArrange(false);
        }
      };

      struct SnapshotCandidate {
        std::shared_ptr<const LayoutSnapshot> snapshot;
        std::vector<View*> views;
        View::DisplacedHome representative;
      };
      std::vector<SnapshotCandidate> candidates;
      if (selectorMatched) {
        for (size_t index = first; index < last; ++index) {
          View* view = displaced[index];
          const View::DisplacedHome& home = *view->displacedHome();
          if (!view->tiled() || home.layoutSnapshot == nullptr) {
            continue;
          }
          auto candidate = std::ranges::find_if(candidates, [&home](const SnapshotCandidate& entry) {
            return entry.snapshot.get() == home.layoutSnapshot.get();
          });
          if (candidate == candidates.end()) {
            candidates.push_back({
                .snapshot = home.layoutSnapshot,
                .views = {},
                .representative = home,
            });
            candidate = std::prev(candidates.end());
          }
          candidate->views.push_back(view);
        }
      }

      SnapshotCandidate* exact = nullptr;
      for (SnapshotCandidate& candidate : candidates) {
        if (exact == nullptr
            || candidate.views.size() > exact->views.size()
            || (candidate.views.size() == exact->views.size()
                && candidate.snapshot->memberCount() > exact->snapshot->memberCount())) {
          exact = &candidate;
        }
      }
      if (exact != nullptr
          && workspace->layoutMode() != exact->snapshot->mode()
          && exact->representative.layoutModeOverride.has_value()
          && *exact->representative.layoutModeOverride == exact->snapshot->mode()
          && exact->representative.configGeneration == configStore().generation()) {
        workspace->overrideLayoutMode(*exact->representative.layoutModeOverride);
      }
      if (exact != nullptr && workspace->layoutMode() != exact->snapshot->mode()) {
        exact = nullptr;
      }
      const bool snapshotMemberIsUnmapped = exact != nullptr
          && std::ranges::any_of(displaced.begin() + static_cast<std::ptrdiff_t>(first),
                                 displaced.begin() + static_cast<std::ptrdiff_t>(last), [exact](const View* view) {
                                   const auto& home = view->displacedHome();
                                   return !view->mapped()
                                       && home.has_value()
                                       && home->layoutSnapshot.get() == exact->snapshot.get();
                                 });

      std::vector<View*> exactViews;
      if (exact != nullptr) {
        for (View* view : exact->views) {
          const bool ownsNamedScrollingColumnExtent = view->displacedHome()->ownsNamedScrollingColumnExtent;
          view->setWorkspace(workspace, false);
          view->m_ownsNamedScrollingColumnExtent = ownsNamedScrollingColumnExtent;
          if (view->workspace() == workspace && view->mapped() && view->tiled()) {
            exactViews.push_back(view);
          }
        }
      }

      if (exact != nullptr && !exactViews.empty()) {
        std::vector<View*> previousOrder;
        for (const Column& column : workspace->layout().columns()) {
          for (View* view : column.views) {
            if (view != nullptr && std::ranges::find(previousOrder, view) == previousOrder.end()) {
              previousOrder.push_back(view);
            }
          }
        }
        for (View* view : previousOrder) {
          if (view->workspace() == workspace && workspace->layout().columnOf(view) >= 0) {
            workspace->layoutDetach(view, false);
          }
        }

        std::vector<LayoutMember> members;
        members.reserve(exactViews.size());
        for (View* view : exactViews) {
          const View::DisplacedHome& home = *view->displacedHome();
          members.push_back({.id = home.layoutMember, .view = view});
        }
        const bool restoredState = workspace->layout().restoreState(*exact->snapshot, members);
        for (View* view : previousOrder) {
          if (view->workspace() == workspace && view->mapped() && view->tiled()) {
            workspace->layoutAttach(view);
          }
        }
        if (!restoredState) {
          for (View* view : exactViews) {
            if (view->workspace() == workspace && view->mapped() && view->tiled()) {
              workspace->layoutAttach(view);
            }
          }
        } else {
          if (workspace->scrollingLayout() != nullptr) {
            restoredViewports.push_back({
                .snapshot = exact->snapshot,
                .workspace = workspace,
                .geometryUnchanged = exact->representative.configGeneration == configStore().generation(),
            });
          }
          workspace->markArrange(false);
        }
        for (View* view : exactViews) {
          applyPendingNamedScrollingColumnExtent(view, *view->displacedHome());
        }
        restored += exactViews.size();
      }

      const bool foreignRefugeesRemain =
          std::ranges::any_of(m_registry.all(), [&groupHome, workspace](const auto& entry) {
            const auto& home = entry->displacedHome();
            return entry->workspace() == workspace && home.has_value() && home->outputName != groupHome.outputName;
          });
      const bool retainLayoutProtection =
          exact != nullptr && exact->representative.layoutProtectionOnly && foreignRefugeesRemain;
      const auto retainHome = [exact, retainLayoutProtection, snapshotMemberIsUnmapped, selectorMatched, workspace,
                               homeAvailable](const View* view) {
        const auto& home = view->displacedHome();
        if (!home) {
          return false;
        }
        return !homeAvailable
            || (retainLayoutProtection && home->layoutProtectionOnly)
            || (snapshotMemberIsUnmapped && home->layoutSnapshot.get() == exact->snapshot.get())
            || (!view->mapped()
                && selectorMatched
                && home->layoutSnapshot != nullptr
                && workspace->layoutMode() == home->layoutSnapshot->mode());
      };

      for (size_t index = first; index < last; ++index) {
        View* view = displaced[index];
        if (!homeAvailable && view->pinned()) {
          continue;
        }
        if (std::ranges::find(exactViews, view) != exactViews.end()) {
          if (!retainHome(view)) {
            view->clearDisplaced();
          }
          continue;
        }
        const View::DisplacedHome home = *view->displacedHome();
        const bool floating = view->floating();
        if (!retainHome(view)) {
          view->clearDisplaced();
        }
        const bool moved = view->workspace() != workspace;
        if (moved) {
          if (const Output* from = view->workspace() != nullptr && view->workspace()->group() != nullptr
                  ? view->workspace()->group()->output()
                  : nullptr;
              from != nullptr && target != nullptr) {
            view->remapRestoreBoxes(from->layoutBox(), target->layoutBox());
          }
          view->setWorkspace(workspace);
        }
        applyPendingNamedScrollingColumnExtent(view, home);
        if (floating && home.floatingOutputPosition && target != nullptr) {
          const wlr_box outputBox = target->layoutBox();
          if (outputBox.width > 0 && outputBox.height > 0) {
            view->cancelPositionAnimation();
            // The fractions are proportional to the output box; on a smaller output the result can resolve outside
            // the grabbable margin, so the placement is clamped like any other restore.
            const FloatingPoint restored{
                .x = outputBox.x + static_cast<int>(std::lround((*home.floatingOutputPosition)[0] * outputBox.width)),
                .y = outputBox.y + static_cast<int>(std::lround((*home.floatingOutputPosition)[1] * outputBox.height)),
            };
            const FloatingPoint origin = view->grabbableOrigin(restored, view->floatingUsableArea());
            view->setPosition(origin.x, origin.y);
          }
        } else if (floating && moved) {
          view->restoreFloatingPosition(true);
        }
        restored += moved ? 1 : 0;
      }

      first = last;
    }

    if (m_scratchpadManager != nullptr) {
      restored += m_scratchpadManager->restoreDisplaced(fallback);
    }

    // A fixed-size client can finish mapping while every output is absent. It never had a workspace, so it has no
    // displaced home for the restore pass above to find. Scratchpad entries are intentionally workspace-less; attach
    // every other mapped orphan once an output can own it.
    WorkspaceGroup* fallbackGroup = fallback->workspaceGroup();
    Workspace* refuge = fallbackGroup != nullptr ? fallbackGroup->active() : nullptr;
    if (refuge != nullptr) {
      for (const auto& entry : m_registry.placementRoots()) {
        View* view = entry.get();
        if (!view->mapped()
            || view->workspace() != nullptr
            || (m_scratchpadManager != nullptr && m_scratchpadManager->contains(view))) {
          continue;
        }
        const bool floating = view->floating();
        const bool positioned = view->m_positioned;
        const ResolvedWindowRule rule = view->resolvedRules();
        if (!view->attachToAvailableWorkspace(rule, LayoutAttachOrigin::ExistingView)) {
          continue;
        }
        if (floating) {
          if (positioned) {
            view->restoreFloatingPosition(false);
          } else {
            view->placeInUsableArea(rule.defaultPosition);
          }
          if (Workspace* workspace = view->workspace()) {
            workspace->syncViewPresentation(view);
          }
        }
        ++restored;
      }
    }

    bool workspaceSelectionRestored = false;
    for (auto selection = m_displacedWorkspaceSelections.begin(); selection != m_displacedWorkspaceSelections.end();) {
      Output* output = outputFromName(selection->outputName);
      WorkspaceGroup* group = output != nullptr ? output->workspaceGroup() : nullptr;
      if (group == nullptr) {
        ++selection;
        continue;
      }

      Workspace* workspace = selection->workspaceNamed ? group->workspaceNamed(selection->workspaceName) : nullptr;
      if (!selection->workspaceNamed && group->dynamic()) {
        while (group->workspaceCount() <= selection->workspaceIndex) {
          if (group->insertDynamicWorkspace(group->workspaceCount()) == nullptr) {
            break;
          }
        }
        workspace = group->workspaceAt(selection->workspaceIndex);
        if (workspace != nullptr && (workspace->named() || workspace->displacedWorkspace())) {
          Workspace* inserted = group->insertDynamicWorkspace(selection->workspaceIndex);
          workspace = inserted != nullptr ? inserted : group->active();
        }
      }
      if (workspace == nullptr && group->workspaceCount() > 0) {
        workspace = group->workspaceAt(std::min(selection->workspaceIndex, group->workspaceCount() - 1));
      }
      if (workspace != nullptr && workspace->displacedWorkspace()) {
        workspace = nativeFallback(group);
      }
      if (workspace == nullptr) {
        ++selection;
        continue;
      }
      group->activate(workspace, false);
      selection = m_displacedWorkspaceSelections.erase(selection);
      workspaceSelectionRestored = true;
    }

    if (restored > 0) {
      kLog.info("restored {} displaced windows", restored);
      refreshSurfaceScales();
    }
    if (restored > 0 || workspaceSelectionRestored) {
      m_focus.refocusAfterReplug();
    }

    // Refocus can reveal another scrolling lane. Reapply the snapshot anchor
    // synchronously while both the snapshot and its surviving views are alive.
    for (const RestoredViewport& restoredViewport : restoredViewports) {
      Workspace* workspace = restoredViewport.workspace;
      if (workspace == nullptr || workspace->layoutMode() != restoredViewport.snapshot->mode()) {
        continue;
      }
      if (ScrollingLayout* scrolling = workspace->scrollingLayout(); scrolling != nullptr) {
        scrolling->restoreSnapshotViewport(
            *restoredViewport.snapshot, workspace->scrollViewportExtent(), restoredViewport.geometryUnchanged
        );
      }
      workspace->markArrange(false);
    }
    if (restored > 0 || workspaceSelectionRestored) {
      scheduleIpcWindowsEvent();
    }
  }

  void Server::onOutputPowerSetMode(wl_listener* listener, void* data) {
    Server* self = wl_container_of(listener, self, m_outputPowerSetMode);
    const auto* event = static_cast<wlr_output_power_v1_set_mode_event*>(data);
    for (const auto& output : self->m_outputs) {
      if (output->wlr() == event->output) {
        (void)output->setPowered(event->mode == ZWLR_OUTPUT_POWER_V1_MODE_ON);
        // The panel's orientation sensor stops and starts with it.
        self->scheduleLidHoldReconcile();
        if (event->mode == ZWLR_OUTPUT_POWER_V1_MODE_ON) {
          self->scheduleDisplayLayoutRestore();
        }
        self->syncScreenActivity();
        return;
      }
    }
  }

  void Server::syncScreenActivity() {
    if (m_screenActivity != nullptr) {
      m_screenActivity->setScreenOn(
          std::ranges::any_of(m_outputs, [](const auto& o) { return o->desktopEnabled() && !o->dpmsOff(); })
      );
    }
  }

  void Server::onOutputManagerApply(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_outputManagerApply);
    self->applyOutputManagerConfig(static_cast<wlr_output_configuration_v1*>(data), false);
  }

  void Server::onOutputManagerTest(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_outputManagerTest);
    self->applyOutputManagerConfig(static_cast<wlr_output_configuration_v1*>(data), true);
  }

  void Server::onOutputLayoutChange(wl_listener* listener, void* /*data*/) {
    Server* self;
    self = wl_container_of(listener, self, m_outputLayoutChange);
    // Before the next frame: a commit that lands late can grow the layout while the session is locked.
    self->updateLockBlank();
    self->markDirty(Dirty::Backdrop);
    self->remapTouches();
    // A neighbour appearing, moving, or resizing changes where every output's content clip has to sit, and the clip is
    // refreshed from arrangeLayers.
    for (const auto& output : self->m_outputs) {
      output->markDirty(Dirty::LayerArrange);
    }
    if (self->m_stillCapture != nullptr) {
      self->m_stillCapture->outputsChanged();
    }
    if (!self->m_deferOutputManagerConfig) {
      self->updateOutputManagerConfig();
    }
    self->m_cursor->handleOutputLayoutChange();
    if (self->m_xwayland != nullptr) {
      self->m_xwayland->handleOutputLayoutChange();
    }
    if (self->m_eisInput != nullptr) {
      self->m_eisInput->updateOutputs();
    }
    if (self->m_inputCapture != nullptr) {
      self->m_inputCapture->updateOutputs();
    }
  }

  void Server::updateOutputManagerConfig() {
    // Every output state change that output management publishes also changes the IPC output listing.
    scheduleIpcOutputsEvent();
    if (m_inputCapture != nullptr && !m_deferOutputManagerConfig) {
      m_inputCapture->updateOutputs();
    }
    if (m_outputManager == nullptr || m_deferOutputManagerConfig) {
      return;
    }
    wlr_output_configuration_v1* cfg = wlr_output_configuration_v1_create();
    for (const auto& output : m_outputs) {
      wlr_output_configuration_head_v1* head = wlr_output_configuration_head_v1_create(cfg, output->wlr());
      // Physical DPMS is not logical disablement. Protocol-disabled heads are
      // absent from the desktop; DPMS-off heads remain mapped there.
      head->state.enabled = output->desktopEnabled() || output->mirrorSource() != nullptr;
      if (wlr_output_layout_output* lo = wlr_output_layout_get(m_outputLayout, output->wlr())) {
        head->state.x = lo->x;
        head->state.y = lo->y;
      }
    }
    wlr_output_manager_v1_set_configuration(m_outputManager, cfg);
  }

  bool Server::initialOutputEnabled(const Output& output) {
    return !lidHoldsOff(output) && policyOutputEnabled(output);
  }

  bool Server::policyOutputEnabled(const Output& output) {
    if (output.mirrorSource() != nullptr) {
      return false;
    }
    if (const std::optional<bool> override = m_outputEnableOverrides.resolve(output.identity())) {
      return *override;
    }
    return output.configuredEnabled();
  }

  bool Server::lidHoldsOff(const Output& output) {
    if (!builtInPanelName(output.wlr()->name)) {
      return false;
    }
    std::vector<LidHoldOutput> outputs = lidHoldOutputs();
    const auto found = std::ranges::find_if(m_outputs, [&output](const auto& candidate) { return candidate.get() == &output; });
    const auto index = static_cast<size_t>(found - m_outputs.begin());
    // An output still being created is not in m_outputs yet.
    if (found == m_outputs.end()) {
      const OutputRule* rule = findOutputRule(config(), output.identity());
      outputs.push_back({
          .builtIn = true,
          .mirroring = output.mirrorSource() != nullptr,
          .disableOnLid = rule != nullptr && rule->lidClose == LidClose::Disable,
      });
    }
    return lidHolds(outputs, index, lidClosedForHold());
  }

  bool Server::lidClosedForHold() const {
    return m_lidState.published() == LidState::Closed && !m_lidSourcesLost;
  }

  bool Server::lidHoldShown(const Output& output) {
    return !output.desktopEnabled() && policyOutputEnabled(output) && lidHoldsOff(output);
  }

  void Server::scheduleLidHoldReconcile() {
    if (m_lidHoldReconcileIdle != nullptr) {
      return;
    }
    m_lidHoldReconcileIdle = wl_event_loop_add_idle(wl_display_get_event_loop(m_display), onLidHoldReconcileIdle, this);
    if (m_lidHoldReconcileIdle == nullptr) {
      kLog.error("failed to register lid hold reconciliation idle source");
    }
  }

  void Server::onLidHoldReconcileIdle(void* data) {
    auto* server = static_cast<Server*>(data);
    server->m_lidHoldReconcileIdle = nullptr;
    server->reconcileLidHold();
  }

  std::vector<LidHoldOutput> Server::lidHoldOutputs() {
    std::vector<LidHoldOutput> outputs;
    for (const auto& output : m_outputs) {
      const bool builtIn = builtInPanelName(output->wlr()->name);
      const OutputRule* rule = findOutputRule(config(), output->identity());
      outputs.push_back({
          .builtIn = builtIn,
          .desktopEnabled = output->desktopEnabled(),
          .mirroring = output->mirrorSource() != nullptr,
          .policyEnabled = builtIn && policyOutputEnabled(*output),
          .disableOnLid = rule != nullptr && rule->lidClose == LidClose::Disable,
      });
    }
    return outputs;
  }

  void Server::reconcileLidHold() {
    // A queued apply starts from the state its predecessor commits, so the hold decides only when none is pending.
    // Every finished apply schedules the next pass.
    if (m_outputApplyInFlight != nullptr || !m_queuedOutputConfigs.empty()) {
      return;
    }
    const bool lidClosed = lidClosedForHold();
    const std::vector<LidHoldOutput> outputs = lidHoldOutputs();
    // Each commit schedules the next pass, so one change per pass reaches the settled state.
    for (size_t i = 0; i < outputs.size(); ++i) {
      switch (lidHoldAction(outputs, i, lidClosed)) {
      case LidHoldAction::None:
        continue;
      case LidHoldAction::Disable:
        kLog.info("output '{}': lid closed, taking the panel off the desktop", m_outputs[i]->wlr()->name);
        (void)applyOutputManagerConfig(QueuedOutputEnable{m_outputs[i].get(), false, true}, false);
        return;
      case LidHoldAction::Enable:
        kLog.info("output '{}': lid hold released, putting the panel back", m_outputs[i]->wlr()->name);
        (void)applyOutputManagerConfig(QueuedOutputEnable{m_outputs[i].get(), true, true}, false);
        return;
      }
    }
    // A panel under a closed lid stays on the desktop but dark, unless another display mirrors it.
    bool darkChanged = false;
    bool lit = false;
    for (size_t i = 0; i < outputs.size(); ++i) {
      Output& output = *m_outputs[i];
      const bool mirrored = std::ranges::any_of(m_outputs, [&output](const auto& other) {
        return other->mirrorSource() == &output;
      });
      const bool shown = outputs[i].desktopEnabled || outputs[i].mirroring;
      const bool dark = outputs[i].builtIn && lidClosed && shown && !mirrored;
      const bool wasDark = output.lidDark();
      const bool wasOff = output.dpmsOff();
      (void)output.setLidDark(dark);
      darkChanged = darkChanged || output.dpmsOff() != wasOff;
      lit = lit || (wasDark && !output.lidDark());
    }
    if (darkChanged) {
      syncScreenActivity();
    }
    if (lit) {
      // The restore skipped the panel's mode, scale and transform while it was dark.
      scheduleDisplayLayoutRestore();
    }
    std::vector<std::string> held;
    for (const auto& output : m_outputs) {
      if (lidHoldShown(*output)) {
        held.emplace_back(output->wlr()->name);
      }
    }
    if (held != m_lidHeldReported) {
      m_lidHeldReported = std::move(held);
      if (m_desktopOutputManager != nullptr) {
        m_desktopOutputManager->propertiesChanged();
      }
    }
    reconcileAutoRotate();
  }

  Output* Server::turningPanel() const {
    Output* panel = nullptr;
    for (const auto& output : m_outputs) {
      if (!builtInPanelName(output->wlr()->name) || !output->desktopEnabled()) {
        continue;
      }
      if (panel != nullptr) {
        return nullptr;
      }
      panel = output.get();
    }
    return panel;
  }

  bool Server::usedAsTablet() const {
#ifdef ANDROMEDA_TEST_IPC
    if (m_testTablet) {
      return *m_testTablet;
    }
#endif
    std::optional<bool> folded;
    for (const auto& device : m_switchDevices) {
      if (device->tabletMode) {
        folded = folded.value_or(false) || *device->tabletMode;
      }
    }
    return andromeda::usedAsTablet(folded, !m_touchDevices.empty(), !m_pointers.empty());
  }

  std::optional<AutoRotateState> Server::autoRotateState(const Output& panel) const {
    bool available = m_orientationWatch != nullptr && m_orientationWatch->available();
    PanelEdgeUp edge = m_orientationWatch != nullptr ? m_orientationWatch->edge() : PanelEdgeUp::Unknown;
#ifdef ANDROMEDA_TEST_IPC
    if (m_testPanelEdge) {
      available = true;
      edge = *m_testPanelEdge;
    }
#endif
    if (!available || turningPanel() != &panel) {
      return std::nullopt;
    }
    static const OutputRule defaults;
    const OutputRule* rule = findOutputRule(config(), panel.identity());
    const OutputRule& settings = rule != nullptr ? *rule : defaults;
    return AutoRotateState{
        .mode = settings.autoRotate,
        .tablet = m_tabletUse,
        .edge = edge,
        .locked = settings.rotationLock,
        .dismissed = m_turnDismissed,
    };
  }

  std::string_view Server::rotationStatus(const Output& output) const {
    const std::optional<AutoRotateState> state = autoRotateState(output);
    if (!state) {
      return "";
    }
    return state->mode == AutoRotate::Always || (state->mode == AutoRotate::Tablet && state->tablet) ? "on" : "ready";
  }

  bool Server::toggleRotationLock(std::string* error) {
    const auto reject = [error](std::string reason) {
      if (error != nullptr) {
        *error = std::move(reason);
      }
      return false;
    };
    const Output* panel = turningPanel();
    if (panel == nullptr || !autoRotateState(*panel)) {
      return reject("no display turns by itself on this computer");
    }
    const OutputRule* rule = findOutputRule(config(), panel->identity());
    const bool locked = rule != nullptr && rule->rotationLock;
    if (auto failure =
            m_desktopOutputManager->saveProperty(panel->wlr()->name, "rotation_lock", locked ? "" : "current")) {
      return reject(std::move(*failure));
    }
    return true;
  }

  void Server::scheduleTabletUse() {
    if (m_stopping) {
      return;
    }
    if (m_tabletUseTimer == nullptr) {
      m_tabletUseTimer = wl_event_loop_add_timer(wl_display_get_event_loop(m_display), onTabletUseTimer, this);
      if (m_tabletUseTimer == nullptr) {
        kLog.error("failed to register the tablet use timer");
        return;
      }
    }
    wl_event_source_timer_update(m_tabletUseTimer, kTabletUseSettleMs);
  }

  int Server::onTabletUseTimer(void* data) {
    auto* server = static_cast<Server*>(data);
    // While another session is in front the input devices are gone, which says nothing about the computer.
    if (!server->sessionActive()) {
      return 0;
    }
    const bool tablet = server->usedAsTablet();
    if (tablet != server->m_tabletUse) {
      server->m_tabletUse = tablet;
      server->m_turnDismissed.reset();
      kLog.info("the computer is used as a {}", tablet ? "tablet" : "laptop");
      server->applyTouchConfigs();
      server->scheduleLidHoldReconcile();
    }
    return 0;
  }

  // Runs at the end of a lid hold pass, so no apply is pending and the panel's own state is settled.
  void Server::reconcileAutoRotate() {
    Output* panel = turningPanel();
    const std::optional<AutoRotateState> state = panel != nullptr ? autoRotateState(*panel) : std::nullopt;
    if (m_orientationWatch != nullptr) {
      // System1 hands the sensor to the session in front, and a dark panel needs none.
      m_orientationWatch->setClaimed(state && autoRotates(*state) && !panel->dpmsOff() && sessionActive());
    }
    std::vector<std::string> status;
    for (const auto& output : m_outputs) {
      status.emplace_back(rotationStatus(*output));
    }
    if (status != m_rotationReported) {
      m_rotationReported = std::move(status);
      if (m_desktopOutputManager != nullptr) {
        m_desktopOutputManager->propertiesChanged();
      }
    }
    if (state && m_turnDismissed && state->edge != PanelEdgeUp::Unknown && state->edge != *m_turnDismissed) {
      m_turnDismissed.reset();
      scheduleLidHoldReconcile();
      return;
    }
    if (const std::optional<OutputTurn> turn = nextTurn()) {
      kLog.info(
          "output '{}': turning with the computer, transform {} to {}", turn->output->wlr()->name,
          static_cast<int>(turn->output->wlr()->transform),
          static_cast<int>(turn->transform.value_or(turn->output->chosenTransform()))
      );
      (void)applyOutputManagerConfig(*turn, false);
    }
  }

  std::optional<OutputTurn> Server::nextTurn() const {
    if (!sessionActive()) {
      return std::nullopt;
    }
    const Output* panel = turningPanel();
    const std::optional<AutoRotateState> state = panel != nullptr ? autoRotateState(*panel) : std::nullopt;
    for (const auto& output : m_outputs) {
      // A dark output takes no transform: its wake runs this pass again. A display that can no longer turn goes back.
      if (output->dpmsOff() || !output->desktopEnabled()) {
        continue;
      }
      const PanelTurn wanted =
          state && output.get() == panel ? panelTurn(*state) : PanelTurn{.kind = PanelTurn::Kind::Chosen};
      if (wanted.kind == PanelTurn::Kind::Kept) {
        continue;
      }
      const bool turned = wanted.kind == PanelTurn::Kind::Turned;
      const auto transform = static_cast<wl_output_transform>(turned ? wanted.transform : output->chosenTransform());
      if (output->turned() == turned && output->wlr()->transform == transform) {
        continue;
      }
      return OutputTurn{.output = output.get(), .transform = turned ? std::optional(transform) : std::nullopt};
    }
    return std::nullopt;
  }

  void Server::adoptOutputTurn(const OutputManagerApply& apply) {
    if (apply.turn) {
      for (const OutputManagerApply::RequestedHead& entry : apply.requested) {
        const auto chosen = static_cast<wl_output_transform>(entry.live.transform.value_or(0));
        if (entry.output == apply.turn->output) {
          entry.output->setTurn(apply.turn->transform, chosen);
        } else if (entry.live.position) {
          entry.output->setTurnShift(
              {entry.head->state.x - (*entry.live.position)[0], entry.head->state.y - (*entry.live.position)[1]}
          );
        }
      }
      return;
    }
    const bool saved = apply.origin == OutputApplyOrigin::Layout;
    for (const OutputManagerApply::RequestedHead& entry : apply.requested) {
      if (saved) {
        entry.output->setTurnShift({});
      }
      if (!entry.output->turned() || !entry.head->state.enabled) {
        continue;
      }
      if (saved) {
        entry.output->setTurn(std::nullopt, entry.head->state.transform);
      } else if (entry.head->state.transform != entry.shownTransform) {
        // Picked by hand while turned: it holds until the computer turns again.
        entry.output->setTurn(std::nullopt, entry.head->state.transform);
        const std::optional<AutoRotateState> state = autoRotateState(*entry.output);
        m_turnDismissed = state ? std::optional(state->edge) : std::nullopt;
        // The displays beside it stay where they are now.
        for (const auto& output : m_outputs) {
          output->setTurnShift({});
        }
      }
    }
  }

  void Server::rememberOutputEnableOverride(const Output& output, bool enabled) {
    m_outputEnableOverrides.remember(output.identity(), enabled);
  }

  void Server::rememberHeldOutputEnable(const HeldOutputEnable& held) {
    const auto target = std::ranges::find_if(m_outputs, [&held](const auto& output) {
      return savedOutputName(output->identity()) == held.name;
    });
    if (target != m_outputs.end()) {
      rememberOutputEnableOverride(**target, held.enabled);
    }
  }

  namespace {

    void
    stageOutputSnapshot(wlr_output_state& state, const OutputManagerApply::BackendSnapshot& snapshot, bool enabled) {
      wlr_output_state_set_enabled(&state, enabled);
      if (!enabled) {
        return;
      }
      if (snapshot.mode != nullptr) {
        wlr_output_state_set_mode(&state, snapshot.mode);
      } else {
        wlr_output_state_set_custom_mode(&state, snapshot.width, snapshot.height, snapshot.refresh);
      }
      wlr_output_state_set_scale(&state, snapshot.scale);
      wlr_output_state_set_transform(&state, snapshot.transform);
      if (snapshot.adaptiveSyncSupported) {
        wlr_output_state_set_adaptive_sync_enabled(&state, snapshot.adaptiveSyncEnabled);
      }
    }

  } // namespace

  wlr_output_configuration_v1* Server::outputConfigFrom(const QueuedOutputConfig& config) const {
    if (auto* const* ready = std::get_if<wlr_output_configuration_v1*>(&config)) {
      return *ready;
    }
    if (const auto* layout = std::get_if<QueuedOutputLayout>(&config)) {
      wlr_output_configuration_v1* built = wlr_output_configuration_v1_create();
      for (const auto& output : m_outputs) {
        wlr_output_configuration_head_v1* head = wlr_output_configuration_head_v1_create(built, output->wlr());
        head->state.enabled = output->desktopEnabled() || output->mirrorSource() != nullptr;
        const wlr_box box = output->layoutBox();
        // A saved layout knows no turn: the panel goes back to it, and the next reconcile turns it again.
        head->state.x = box.x - output->turnShift()[0];
        head->state.y = box.y - output->turnShift()[1];
        head->state.transform = output->chosenTransform();
        const std::string name = savedOutputName(output->identity());
        if (const auto saved = std::ranges::find(layout->outputs, name, &SavedOutput::name);
            saved != layout->outputs.end()) {
          applySavedHead(head->state, *output->wlr(), *saved);
        }
      }
      return built;
    }
    if (const auto* turn = std::get_if<OutputTurn>(&config)) {
      return turnConfig(*turn);
    }
    const auto& [target, enabled, lid] = std::get<QueuedOutputEnable>(config);
    wlr_output_configuration_v1* built = wlr_output_configuration_v1_create();
    for (const auto& output : m_outputs) {
      wlr_output_configuration_head_v1* head = wlr_output_configuration_head_v1_create(built, output->wlr());
      // A mirror is reported enabled: an off head would end it.
      head->state.enabled =
          output.get() == target ? enabled : output->desktopEnabled() || output->mirrorSource() != nullptr;
      const wlr_box box = output->layoutBox();
      head->state.x = box.x;
      head->state.y = box.y;
    }
    return built;
  }

  // Every head as it is now, the panel turned, and what its user placed right of or below it still next to it.
  wlr_output_configuration_v1* Server::turnConfig(const OutputTurn& turn) const {
    const wl_output_transform chosen = turn.output->chosenTransform();
    const auto size = [&turn](wl_output_transform transform) {
      wlr_box box = turn.output->layoutBox();
      if (((transform ^ turn.output->wlr()->transform) & WL_OUTPUT_TRANSFORM_90) != 0) {
        std::swap(box.width, box.height);
      }
      return PanelSize{box.width, box.height};
    };
    const PanelSize before = size(chosen);
    const PanelSize after = size(turn.transform.value_or(chosen));
    const auto place = [](const Output& output) {
      const wlr_box box = output.layoutBox();
      return std::array{box.x - output.turnShift()[0], box.y - output.turnShift()[1]};
    };
    wlr_output_configuration_v1* built = wlr_output_configuration_v1_create();
    for (const auto& output : m_outputs) {
      wlr_output_configuration_head_v1* head = wlr_output_configuration_head_v1_create(built, output->wlr());
      head->state.enabled = output->desktopEnabled() || output->mirrorSource() != nullptr;
      std::array<int, 2> position = place(*output);
      if (output.get() == turn.output) {
        head->state.transform = turn.transform.value_or(chosen);
      } else if (output->desktopEnabled()) {
        const std::array<int, 2> shift = shiftBesideTurn(place(*turn.output), before, after, position);
        position = {position[0] + shift[0], position[1] + shift[1]};
      }
      head->state.x = position[0];
      head->state.y = position[1];
    }
    return built;
  }

  OutputApplyOrigin Server::originOf(const QueuedOutputConfig& config) {
    if (const auto* enable = std::get_if<QueuedOutputEnable>(&config)) {
      return enable->lid ? OutputApplyOrigin::Lid : OutputApplyOrigin::Enable;
    }
    if (std::holds_alternative<QueuedOutputLayout>(config)) {
      return OutputApplyOrigin::Layout;
    }
    if (std::holds_alternative<OutputTurn>(config)) {
      return OutputApplyOrigin::Turn;
    }
    return OutputApplyOrigin::Client;
  }

  std::vector<HeldOutputEnable> Server::heldEnablesOf(const QueuedOutputConfig& config) {
    if (const auto* layout = std::get_if<QueuedOutputLayout>(&config)) {
      return layout->heldEnables;
    }
    return {};
  }

  std::optional<OutputTurn> Server::turnOf(const QueuedOutputConfig& config) {
    const auto* turn = std::get_if<OutputTurn>(&config);
    return turn != nullptr ? std::optional(*turn) : std::nullopt;
  }

  bool Server::setOutputEnabled(Output& output, bool enabled) {
    return output.desktopEnabled() == enabled || applyOutputManagerConfig(QueuedOutputEnable{&output, enabled}, false);
  }

  bool Server::applyOutputManagerConfig(QueuedOutputConfig config, bool testOnly) {
    noteConfiguredRequest();
    if (!testOnly && (m_outputApplyInFlight != nullptr || !m_queuedOutputConfigs.empty())) {
      // One apply at a time: the next one starts from the state this one commits.
      m_queuedOutputConfigs.push_back(config);
      return true;
    }
    if (!testOnly && !fx_renderer_context_home(m_renderer)) {
      // The draw needs the GL context: the apply starts once the render thread returns it.
      m_queuedOutputConfigs.push_back(config);
      fx_renderer_kick(m_renderer, onOutputManagerContextHome, this);
      return true;
    }
    return runOutputManagerConfig(
        outputConfigFrom(config), testOnly, originOf(config), heldEnablesOf(config), turnOf(config)
    );
  }

  bool Server::runOutputManagerConfig(
      wlr_output_configuration_v1* config, bool testOnly, OutputApplyOrigin origin,
      std::vector<HeldOutputEnable> heldEnables, std::optional<OutputTurn> turn
  ) {
    size_t statesLen = 0;
    wlr_backend_output_state* states = wlr_output_configuration_v1_build_state(config, &statesLen);
    if (states == nullptr) {
      wlr_output_configuration_v1_send_failed(config);
      wlr_output_configuration_v1_destroy(config);
      return false;
    }

    std::vector<OutputManagerApply::RequestedHead> requested;
    wlr_output_configuration_head_v1* head = nullptr;
    wl_list_for_each(head, &config->heads, link) {
      if (Output* output = outputFromWlr(head->state.output)) {
        requested.push_back({
            .head = head,
            .output = output,
            .wasDesktopEnabled = output->desktopEnabled(),
            .wasMirror = output->mirrorSource() != nullptr,
            // Off by the hold now, not only wanted off: a panel a failed or pending lid pass left on is the user's.
            .wasLidHeld = !output->desktopEnabled() && lidHoldsOff(*output),
            .shownTransform = output->wlr()->transform,
            .live = liveSavedOutput(*output, output->mirrorSource() != nullptr),
        });
      }
    }

    // Output management describes logical desktop membership, while DPMS is
    // physical power. Keep an already sleeping logical output asleep. Its
    // advertised backend properties remain available for complete client
    // transactions, but reject changes that cannot be applied while asleep.
    bool sleepingStateValid = true;
    for (size_t i = 0; i < statesLen; ++i) {
      Output* output = outputFromWlr(states[i].output);
      if (output == nullptr || !output->desktopEnabled() || !output->dpmsOff() || !states[i].base.enabled) {
        continue;
      }
      if (!outputStateMatchesCurrentBackend(states[i].base, *states[i].output)) {
        kLog.warn("rejecting output-management property changes for DPMS-off output '{}'", states[i].output->name);
        sleepingStateValid = false;
        continue;
      }
      wlr_output_state_finish(&states[i].base);
      wlr_output_state_init(&states[i].base);
      wlr_output_state_set_enabled(&states[i].base, false);
    }

    auto apply = std::make_unique<OutputManagerApply>();
    apply->config = config;
    apply->testOnly = testOnly;
    apply->origin = origin;
    apply->heldEnables = std::move(heldEnables);
    apply->turn = turn;
    apply->states = states;
    apply->statesLen = statesLen;
    apply->requested = std::move(requested);
    wlr_output_swapchain_manager& swapchainManager = apply->swapchainManager;
    wlr_output_swapchain_manager_init(&swapchainManager, m_backend);
    apply->ok = sleepingStateValid && wlr_output_swapchain_manager_prepare(&swapchainManager, states, statesLen);
    if (apply->ok && !testOnly) {
      using BackendSnapshot = OutputManagerApply::BackendSnapshot;
      std::vector<BackendSnapshot>& snapshots = apply->snapshots;
      std::vector<wlr_backend_output_state>& rollbackStates = apply->rollbackStates;
      const auto stageSnapshot = stageOutputSnapshot;
      snapshots.resize(statesLen);
      rollbackStates.resize(statesLen);
      for (size_t i = 0; i < statesLen; ++i) {
        wlr_output* output = states[i].output;
        BackendSnapshot& snapshot = snapshots[i];
        snapshot = {
            .output = output,
            .enabled = output->enabled,
            .mode = output->current_mode,
            .width = output->width,
            .height = output->height,
            .refresh = output->refresh,
            .scale = output->scale,
            .transform = output->transform,
            .adaptiveSyncSupported = output->adaptive_sync_supported,
            .adaptiveSyncEnabled = output->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED,
        };
        wlr_backend_output_state& rollback = rollbackStates[i];
        rollback.output = output;
        wlr_output_state_init(&rollback.base);
        stageSnapshot(rollback.base, snapshot, snapshot.enabled);
      }

      // The draw runs on the render thread; the commit follows from its kick, so main never waits for the GPU.
      m_outputApplyInFlight = std::move(apply);
      if (drawOutputApplyStep()) {
        return true;
      }
      apply = std::move(m_outputApplyInFlight);
      apply->ok = false;
    }
    completeOutputManagerApply(*apply);
    return apply->ok;
  }

  bool Server::drawOutputApplyStep() {
    OutputManagerApply& apply = *m_outputApplyInFlight;
    if (!fx_renderer_context_home(m_renderer)) {
      apply.phase = OutputManagerApply::Phase::WaitingContext;
      fx_renderer_kick(m_renderer, onOutputApplyKick, this);
      return true;
    }
    wlr_output_swapchain_manager* manager = &apply.stepManager;
    wlr_backend_output_state* pending = &apply.restore;
    size_t pendingLen = 1;
    if (apply.step == OutputManagerApply::Step::Apply) {
      manager = &apply.swapchainManager;
      pending = apply.states;
      pendingLen = apply.statesLen;
    } else if (apply.step == OutputManagerApply::Step::RestoreGroup) {
      pending = apply.rollbackStates.data();
      pendingLen = apply.rollbackStates.size();
    }
    fx_renderer_defer_submits(m_renderer, true);
    const bool built = buildOutputManagerSceneStates(apply.configuredFrameMasks, *manager, pending, pendingLen);
    fx_renderer_defer_submits(m_renderer, false);
    if (!built) {
      return false;
    }
    apply.phase = OutputManagerApply::Phase::Drawing;
    fx_renderer_kick(m_renderer, onOutputApplyKick, this);
    return true;
  }

  void Server::onOutputApplyKick(void* data, bool drawn) {
    auto* self = static_cast<Server*>(data);
    if (self->m_outputApplyInFlight->phase == OutputManagerApply::Phase::WaitingContext) {
      if (!self->drawOutputApplyStep()) {
        self->outputApplyStepDone(false);
      }
      return;
    }
    // A failed submit leaves the buffers unfinished: the step commits nothing.
    self->outputApplyStepDone(drawn);
  }

  namespace {
    void endStepDraw(OutputManagerApply& apply) {
      if (apply.stepManagerLive) {
        wlr_output_swapchain_manager_finish(&apply.stepManager);
        apply.stepManagerLive = false;
      }
      if (apply.restoreLive) {
        wlr_output_state_finish(&apply.restore.base);
        apply.restoreLive = false;
      }
    }

    // A dormant output's restore enables it to put its mode back; it goes off again at once.
    bool disableDormant(const OutputManagerApply::BackendSnapshot& snapshot) {
      if (!snapshot.output->enabled) {
        return true;
      }
      wlr_output_state disabled{};
      wlr_output_state_init(&disabled);
      wlr_output_state_set_enabled(&disabled, false);
      const bool committed = wlr_output_commit_state(snapshot.output, &disabled);
      wlr_output_state_finish(&disabled);
      return committed;
    }
  } // namespace

  void Server::outputApplyStepDone(bool drawn) {
    using Step = OutputManagerApply::Step;
    OutputManagerApply& apply = *m_outputApplyInFlight;
    bool committed = false;
    switch (apply.step) {
    case Step::Apply:
      if (drawn) {
        // Commits can synchronously emit layout changes for mode, scale, and
        // transform updates. Suppress those partial configurations until the
        // logical layout transaction is complete.
        m_deferOutputManagerConfig = true;
        apply.commitAttempted = true;
        committed = commitOutputManagerSceneStates(apply.states, apply.statesLen);
        if (committed) {
          wlr_output_swapchain_manager_apply(&apply.swapchainManager);
        }
      }
      apply.ok = committed;
      if (committed || !apply.commitAttempted) {
        finishOutputApply();
        return;
      }
      wlr_output_swapchain_manager_finish(&apply.swapchainManager);
      apply.swapchainManagerFinished = true;
      for (size_t i = 0; i < apply.statesLen; ++i) {
        wlr_output_state_finish(&apply.states[i].base);
        wlr_output_state_init(&apply.states[i].base);
      }
      apply.step = Step::RestoreGroup;
      wlr_output_swapchain_manager_init(&apply.stepManager, m_backend);
      apply.stepManagerLive = true;
      if (wlr_output_swapchain_manager_prepare(
              &apply.stepManager, apply.rollbackStates.data(), apply.rollbackStates.size()
          )
          && drawOutputApplyStep()) {
        return;
      }
      outputApplyStepDone(false);
      return;
    case Step::RestoreGroup:
      apply.restoredAsGroup =
          drawn && commitOutputManagerSceneStates(apply.rollbackStates.data(), apply.rollbackStates.size());
      if (apply.restoredAsGroup) {
        wlr_output_swapchain_manager_apply(&apply.stepManager);
      }
      endStepDraw(apply);
      // Release any buffers built from the grouped rollback swapchains before a one-output recovery.
      for (wlr_backend_output_state& rollback : apply.rollbackStates) {
        wlr_output_state_finish(&rollback.base);
      }
      apply.rollbackStates.clear();
      apply.step = Step::RestoreDormant;
      apply.restoreIndex = 0;
      continueOutputRestore();
      return;
    case Step::RestoreDormant:
    case Step::RestoreEnabled: {
      committed = drawn && commitOutputManagerSceneStates(&apply.restore, 1);
      if (committed) {
        wlr_output_swapchain_manager_apply(&apply.stepManager);
      }
      endStepDraw(apply);
      if (apply.step == Step::RestoreDormant) {
        committed = disableDormant(apply.snapshots[apply.restoreIndex]) && committed;
      }
      apply.restoredIndividually = apply.restoredIndividually && committed;
      ++apply.restoreIndex;
      continueOutputRestore();
      return;
    }
    }
  }

  void Server::continueOutputRestore() {
    using Step = OutputManagerApply::Step;
    OutputManagerApply& apply = *m_outputApplyInFlight;
    while (true) {
      if (apply.restoreIndex >= apply.snapshots.size()) {
        if (apply.step == Step::RestoreDormant && !apply.restoredAsGroup) {
          apply.step = Step::RestoreEnabled;
          apply.restoreIndex = 0;
          continue;
        }
        finishOutputApply();
        return;
      }
      const OutputManagerApply::BackendSnapshot& snapshot = apply.snapshots[apply.restoreIndex];
      const bool dormant = apply.step == Step::RestoreDormant;
      if (snapshot.enabled == dormant) {
        ++apply.restoreIndex;
        continue;
      }
      if (dormant) {
        // A successful child-backend commit can change the remembered mode of an output that was off before the
        // transaction: restore each such head alone, avoiding resource pressure from enabling several at once.
        wlr_output_state expected{};
        wlr_output_state_init(&expected);
        stageOutputSnapshot(expected, snapshot, true);
        const bool unchanged = (snapshot.mode == nullptr && (snapshot.width <= 0 || snapshot.height <= 0))
            || outputStateMatchesCurrentBackend(expected, *snapshot.output);
        wlr_output_state_finish(&expected);
        if (unchanged) {
          apply.restoredIndividually = disableDormant(snapshot) && apply.restoredIndividually;
          ++apply.restoreIndex;
          continue;
        }
      }
      apply.restore = {};
      apply.restore.output = snapshot.output;
      wlr_output_state_init(&apply.restore.base);
      apply.restoreLive = true;
      stageOutputSnapshot(apply.restore.base, snapshot, true);
      wlr_output_swapchain_manager_init(&apply.stepManager, m_backend);
      apply.stepManagerLive = true;
      if (wlr_output_swapchain_manager_prepare(&apply.stepManager, &apply.restore, 1) && drawOutputApplyStep()) {
        return;
      }
      endStepDraw(apply);
      if (dormant) {
        (void)disableDormant(snapshot);
      }
      apply.restoredIndividually = false;
      ++apply.restoreIndex;
    }
  }

  void Server::finishOutputApply() {
    const std::unique_ptr<OutputManagerApply> apply = std::move(m_outputApplyInFlight);
    if (apply->commitAttempted && !apply->ok) {
      if (!apply->restoredIndividually) {
        kLog.error("failed to restore all outputs after a partial output-management commit");
      } else if (!apply->restoredAsGroup) {
        kLog.warn("restored a partial output-management commit one output at a time");
      }
    }
    completeOutputManagerApply(*apply);
    startQueuedOutputConfig();
  }

  void Server::onOutputManagerContextHome(void* data, bool /*ok*/) {
    static_cast<Server*>(data)->startQueuedOutputConfig();
  }

  void Server::dropStaleOutputConfigs() {
    // A layout queued for a set that has changed since: that change queued the layout of the new set.
    // A lid hold or turn queued while the GL context was away, when the state has moved since: the reconcile decides
    // again.
    const bool lidClosed = lidClosedForHold();
    const std::vector<LidHoldOutput> holds = lidHoldOutputs();
    bool staleLidHold = false;
    std::erase_if(m_queuedOutputConfigs, [&](const QueuedOutputConfig& entry) {
      if (const auto* enable = std::get_if<QueuedOutputEnable>(&entry); enable != nullptr && enable->lid) {
        const auto target = std::ranges::find(m_outputs, enable->output, &std::unique_ptr<Output>::get);
        const LidHoldAction wanted = enable->enabled ? LidHoldAction::Enable : LidHoldAction::Disable;
        const bool stale = target == m_outputs.end()
            || lidHoldAction(holds, static_cast<size_t>(target - m_outputs.begin()), lidClosed) != wanted;
        staleLidHold = staleLidHold || stale;
        return stale;
      }
      if (const auto* turn = std::get_if<OutputTurn>(&entry)) {
        const bool stale = nextTurn() != *turn;
        staleLidHold = staleLidHold || stale;
        return stale;
      }
      const auto* layout = std::get_if<QueuedOutputLayout>(&entry);
      if (layout == nullptr) {
        return false;
      }
      std::vector<std::string> names;
      for (const auto& output : m_outputs) {
        names.push_back(savedOutputName(output->identity()));
      }
      std::ranges::sort(names);
      return names != layout->names;
    });
    if (staleLidHold) {
      scheduleLidHoldReconcile();
    }
  }

  // Runs the queue head directly: applyOutputManagerConfig would queue it again behind the others.
  void Server::startQueuedOutputConfig() {
    // An apply that ends while it starts comes back through finishOutputApply: the loop below goes on with the rest.
    if (m_startingQueuedOutputConfig) {
      return;
    }
    m_startingQueuedOutputConfig = true;
    while (m_outputApplyInFlight == nullptr) {
      dropStaleOutputConfigs();
      if (m_queuedOutputConfigs.empty()) {
        break;
      }
      if (!fx_renderer_context_home(m_renderer)) {
        fx_renderer_kick(m_renderer, onOutputManagerContextHome, this);
        break;
      }
      const QueuedOutputConfig next = std::move(m_queuedOutputConfigs.front());
      m_queuedOutputConfigs.pop_front();
      (void)runOutputManagerConfig(outputConfigFrom(next), false, originOf(next), heldEnablesOf(next), turnOf(next));
    }
    m_startingQueuedOutputConfig = false;
    if (Ipc* ipc = this->ipc()) {
      ipc->notifyConfiguredWork();
    }
  }

  void Server::abortOutputManagerApply() {
    fx_renderer_cancel_kick(m_renderer, onOutputManagerContextHome, this);
    if (m_outputApplyInFlight != nullptr) {
      fx_renderer_cancel_kick(m_renderer, onOutputApplyKick, this);
      const std::unique_ptr<OutputManagerApply> apply = std::move(m_outputApplyInFlight);
      endStepDraw(*apply);
      if (apply->commitAttempted) {
        // Nothing restores the rest: the outputs keep whatever the commit or restore step reached.
        kLog.warn("an output change cut short an output-management apply; outputs may hold a partial configuration");
      }
      apply->ok = false;
      completeOutputManagerApply(*apply);
    }
    // Queued configurations name heads of the configuration that changed: their clients retry.
    for (const QueuedOutputConfig& entry : m_queuedOutputConfigs) {
      if (auto* const* queued = std::get_if<wlr_output_configuration_v1*>(&entry)) {
        wlr_output_configuration_v1_send_failed(*queued);
        wlr_output_configuration_v1_destroy(*queued);
      }
    }
    m_queuedOutputConfigs.clear();
  }

  void Server::completeOutputManagerApply(OutputManagerApply& apply) {
    using RequestedHead = OutputManagerApply::RequestedHead;
    wlr_output_configuration_v1* config = apply.config;
    const bool testOnly = apply.testOnly;
    wlr_backend_output_state* states = apply.states;
    const size_t statesLen = apply.statesLen;
    const std::vector<RequestedHead>& requested = apply.requested;
    wlr_output_swapchain_manager& swapchainManager = apply.swapchainManager;
    const bool swapchainManagerFinished = apply.swapchainManagerFinished;
    std::vector<wlr_backend_output_state>& rollbackStates = apply.rollbackStates;
    const bool ok = apply.ok;
    const bool commitAttempted = apply.commitAttempted;
    if (ok && !testOnly) {
      // Make logical enablement authoritative before any callback can refresh
      // configured output policy and accidentally revive a disabled head.
      for (const RequestedHead& entry : requested) {
        // A panel the lid holds off keeps the choice it had: an off head for it is the hold, not the user.
        const bool heldOff = !entry.head->state.enabled && entry.wasLidHeld;
        const bool hardware = apply.origin == OutputApplyOrigin::Lid || apply.origin == OutputApplyOrigin::Turn;
        if (!hardware && !heldOff) {
          rememberOutputEnableOverride(*entry.output, entry.head->state.enabled);
        }
        // Mirrors are reported enabled: enabled keeps the mirror with its new mode, disabled ends it and powers off.
        if (entry.output->mirrorSource() != nullptr) {
          if (entry.head->state.enabled) {
            // The commit above drew the mirror's own off-layout scene: redraw the source's frame into it.
            entry.output->scheduleFullFrame();
            continue;
          }
          entry.output->setMirrorSource(nullptr, /*applyState=*/false);
          if (const std::string name = savedOutputName(entry.output->identity());
              configOwnedOutput(andromeda::config(), configRootOutputTables(), entry.output->identity())
                  .sets("mirror")) {
            kLog.info(
                "output '{}': {} sets mirror; not saving it to displays.toml", name,
                configRootPath().filename().string()
            );
          } else if (const auto file = includedDisplaysFile()) {
            saveMirror(*file, name, std::nullopt);
          }
        }
        entry.output->adoptOutputManagerEnabled(entry.head->state.enabled);
      }
      for (const HeldOutputEnable& held : apply.heldEnables) {
        rememberHeldOutputEnable(held);
      }

      cancelModifierTap();
      m_cursor->cancelLayoutInteraction();
      m_gestures->cancelForLayoutChange();
      m_overview->forceClose();
      for (const auto& output : m_outputs) {
        if (WorkspaceGroup* group = output->workspaceGroup()) {
          group->slideFinish();
        }
      }

      adoptOutputTurn(apply);

      // Layout mutations emit synchronously. Add every destination before
      // removing sources, then publish only the finished transaction.
      for (const RequestedHead& entry : requested) {
        if (entry.head->state.enabled && entry.output->mirrorSource() == nullptr) {
          entry.output->applyOutputManagerLayout(entry.head->state.x, entry.head->state.y);
        }
      }
      for (const RequestedHead& entry : requested) {
        if (!entry.head->state.enabled) {
          entry.output->applyOutputManagerLayout(entry.head->state.x, entry.head->state.y);
        }
      }

      for (const RequestedHead& entry : requested) {
        if (!entry.wasDesktopEnabled || entry.head->state.enabled) {
          continue;
        }
        Output* fallback = nullptr;
        for (const auto& candidate : m_outputs) {
          if (candidate.get() != entry.output && candidate->desktopEnabled() && candidate->wlr()->enabled) {
            fallback = candidate.get();
            break;
          }
        }
        reassignOutputViews(entry.output, fallback);
      }
      scheduleDisplacedViewRestore();
      markDirty(Dirty::Banner | Dirty::QuitConfirm);
      if (sessionLocked()) {
        updateLockBlank();
      }
      updateIdleInhibit();
      updateColorPreferences();
      refocus();
      refreshSurfaceScales();
      // A restored layout, the lid hold and a turn save nothing: displays.toml keeps what the user last applied.
      const bool userApply = apply.origin == OutputApplyOrigin::Client || apply.origin == OutputApplyOrigin::Enable;
      if (userApply) {
        std::vector<SavedOutput> saved;
        saved.reserve(requested.size());
        for (const RequestedHead& entry : requested) {
          SavedOutput changed = changedOutputKeys(entry.live, requestedSavedOutput(entry));
          std::vector<std::string> owned;
          for (const std::string& key :
               configOwnedOutput(andromeda::config(), configRootOutputTables(), entry.output->identity()).keys) {
            const SavedOutput before = changed;
            dropSavedKey(changed, key);
            if (before != changed) {
              owned.push_back(key);
            }
          }
          if (!owned.empty()) {
            kLog.info(
                "output '{}': {} sets {}; not saving {} to displays.toml", changed.name,
                configRootPath().filename().string(), owned, owned.size() == 1 ? "it" : "them"
            );
          }
          saved.push_back(std::move(changed));
        }
        if (const auto file = includedDisplaysFile()) {
          saveOutputs(*file, saved, [this, path = *file](bool ok) {
            if (!ok) {
              kLog.warn("failed to save output state to '{}'", path.string());
              return;
            }
            // The reload puts the saved state on every display. When a display came or went since the apply, the set
            // that is connected now has a layout of its own.
            handleConfigReload(reloadConfig());
            scheduleDisplayLayoutRestore();
          });
        } else {
          kLog.warn(
              "{} does not include displays.toml; output state is not saved", configRootPath().filename().string()
          );
        }
      }
      if (userApply) {
        // The apply may end the hold it started under (it turned the last other display off): the panel it left off is
        // still the hold's, not the user's.
        std::vector<const Output*> heldOff;
        for (const RequestedHead& entry : requested) {
          if (!entry.head->state.enabled && entry.wasLidHeld) {
            heldOff.push_back(entry.output);
          }
        }
        if (auto layout = liveDisplayLayout(heldOff)) {
          m_displayLayouts->remember(std::move(*layout));
        }
      }
    }
    if (commitAttempted) {
      m_deferOutputManagerConfig = false;
    }

    if (!swapchainManagerFinished) {
      wlr_output_swapchain_manager_finish(&swapchainManager);
    }
    for (size_t i = 0; i < statesLen; ++i) {
      wlr_output_state_finish(&states[i].base);
    }
    for (wlr_backend_output_state& rollback : rollbackStates) {
      wlr_output_state_finish(&rollback.base);
    }
    free(states);
    if (ok) {
      wlr_output_configuration_v1_send_succeeded(config);
    } else {
      wlr_output_configuration_v1_send_failed(config);
    }
    wlr_output_configuration_v1_destroy(config);

    if (commitAttempted) {
      updateOutputManagerConfig();
    }
    // A pass skipped while this apply was pending runs now. A failed lid or turn apply does not retry, or it would
    // loop.
    if (!testOnly && (ok || (apply.origin != OutputApplyOrigin::Lid && apply.origin != OutputApplyOrigin::Turn))) {
      scheduleLidHoldReconcile();
    }
  }

  bool Server::buildOutputManagerSceneStates(
      OutputManagerApply::FrameMasks& masks, wlr_output_swapchain_manager& manager, wlr_backend_output_state* pending,
      size_t pendingLen
  ) {
    masks.clear();
    for (size_t i = 0; i < pendingLen; ++i) {
      Output* output = outputFromWlr(pending[i].output);
      if (output == nullptr) {
        return false;
      }
      const bool enabled = (pending[i].base.committed & WLR_OUTPUT_STATE_ENABLED) != 0 ? pending[i].base.enabled
                                                                                       : pending[i].output->enabled;
      const bool unbound = wlr_output_layout_get(m_outputLayout, pending[i].output) == nullptr;
      if (enabled && (sessionLocked() || unbound)) {
        wlr_scene_rect* mask = output->createConfiguredFrameMask(pending[i].base);
        if (mask == nullptr) {
          return false;
        }
        masks.emplace_back(mask);
      }
      // This frame is built without the reveal pair, so resume native slide first.
      if (WorkspaceGroup* group = output->workspaceGroup()) {
        group->abandonReveal();
      }
      wlr_scene_output_state_options options{};
      options.swapchain = wlr_output_swapchain_manager_get_swapchain(&manager, pending[i].output);
      const bool hdr = (pending[i].base.committed & WLR_OUTPUT_STATE_IMAGE_DESCRIPTION) != 0
          ? pending[i].base.image_description != nullptr
          : output->hdrActive();
      options.color_transform = output->displayTransform(hdr);
      options.capture_sdr = options.color_transform != nullptr;
      if (!wlr_scene_output_build_state(output->sceneOutput(), &pending[i].base, &options)) {
        kLog.error("failed to build output-management scene state for '{}'", pending[i].output->name);
        return false;
      }
    }
    return true;
  }

  bool Server::commitOutputManagerSceneStates(wlr_backend_output_state* pending, size_t pendingLen) {
#ifdef ANDROMEDA_TEST_IPC
    if (m_failNextOutputCommitStallMs > 0) {
      (void)fx_renderer_inject_submit_stall(m_renderer, m_failNextOutputCommitStallMs);
      m_failNextOutputCommitStallMs = 0;
      return false;
    }
#endif
    std::vector<std::unique_ptr<Output::SceneCommit>> observations;
    observations.reserve(pendingLen);
    for (size_t i = 0; i < pendingLen; ++i) {
      if (Output* output = outputFromWlr(pending[i].output)) {
        observations.push_back(std::make_unique<Output::SceneCommit>(*output, pending[i].base, true));
      }
    }
    // Each output's successful commit event is authoritative even if a later child backend fails the group.
    return wlr_backend_commit(m_backend, pending, pendingLen);
  }

} // namespace andromeda
