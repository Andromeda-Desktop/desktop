#include "assist/magnifier.h"
#include "assist/text_input.h"
#include "chrome/hint_rect.h"
#include "chrome/popup_motion.h"
#include "chrome/quit_confirm.h"
#include "config/change.h"
#include "config/config.h"
#include "config/config_watcher.h"
#include "config/resolve.h"
#include "config/store.h"
#include "core/auto_rotate.h"
#include "core/log.h"
#include "desktop-unstable-v1-protocol.h"
#include "input/cursor.h"
#include "input/eis.h"
#include "input/gestures.h"
#include "input/input_capture.h"
#include "input/orientation_watch.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "layer/screen_content.h"
#include "lock/session_lock.h"
#include "model/color_port.h"
#include "output/display_layouts.h"
#include "output/display_store.h"
#include "output/lid_hold.h"
#include "output/mirror.h"
#include "output/output.h"
#include "output/output_configurator.h"
#include "overview/overview.h"
#include "qos/screen_activity_recorder.h"
#include "scene/effect_registry.h"
#include "seat/desktop_settings_manager.h"
#include "seat/focus.h"
#include "seat/keybinds.h"
#include "seat/keyboard.h"
#include "seat/keyboard_leds.h"
#include "seat/system_keymap.h"
#include "server/allocator.h"
#include "server/backend_manager.h"
#include "server/desktop_output_manager.h"
#include "server/server.h"
#include "server/server_events_internal.h"
#include "settings/identity.h"
#include "shell_link/desktop_shell.h"
#include "shell_link/still_capture.h"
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
#include <variant>
#include <vector>

namespace andromeda {

  namespace {
    constexpr Logger kLog("server");
    // A keyboard that folds away or comes off reports its switch and its devices one after the other, and devices
    // appear one by one at startup and after a session switch.
    constexpr int kTabletUseSettleMs = 500;

    enum class OutputApplyOrigin : uint8_t { Client, Enable, Layout, Lid, Turn };

    template <typename... Ts>
    struct Overloaded : Ts... {
      using Ts::operator()...;
    };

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
    SavedOutput requestedSavedOutput(const AppliedOutputHead& entry) {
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

  std::unique_ptr<OutputContent> Server::createOutputContent(Output& output) {
    return std::make_unique<ScreenContent>(m_model, output);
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
    // After a sleep with a VT switch every screen is a new one, and its first modeset needs a renderer that works.
    replaceLostRenderer();
    m_screens.add(std::make_unique<Output>(m_model, output));
    m_cursor->followLoginPlace();
    applyConfiguredMirrors();
    m_displaced.scheduleRestore();
    markDirty(Dirty::Backdrop | Dirty::Banner | Dirty::QuitConfirm);
    m_magnifier->outputsChanged();
    if (sessionLocked()) {
      m_layers.updateLockBlank();
      m_layers.raiseLock();
    }
    if (m_sessionLock != nullptr) {
      m_sessionLock->outputsChanged();
    }
    updateOutputManagerConfig();
    m_windows.refreshScales();
    m_layerSurfaces.refreshScales();
    scheduleDisplayLayoutRestore();
    scheduleLidHoldReconcile();
    // Startup shows every output's diagnostics once the banner exists; a later hotplug may bring a shadowed table.
    if (m_configBanner != nullptr
        && !shadowedRootOutputTables(config(), configRootOutputTables(), outputs().back()->identity()).empty()) {
      showConfigDiagnostics();
    }
  }

  void Server::removeOutput(Output* output) {
    m_outputConfigurator->abort();
    dismissSnapChrome();
    // Before this output's layer surfaces close: a still's overlay is one of them.
    if (m_stillCapture != nullptr) {
      m_stillCapture->outputRemoved(*output);
    }
    for (const auto& entry : outputs()) {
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
    m_effects.removeOutput(output, output->wlr());
    if (m_insertHint != nullptr && m_insertHint->output() == output) {
      m_insertHint->hideImmediate();
    }
    m_popupReturns.removeOutput(output);
    closeSnapshots().removeFor(*output);
    // wlroots 0.20 does not track output lifetime for layer surfaces, so their wlr_output pointer would dangle once the
    // output is freed. Destroy them now while the wlr_output is still valid.
    closeLayerSurfaces(output->wlr());

    Output* fallback = nullptr;
    for (const auto& entry : outputs()) {
      // Prefer a live monitor: rehoming windows onto a disabled one would
      // strand them off-screen.
      if (entry.get() != output && entry->onDesktop()) {
        fallback = entry.get();
        break;
      }
    }

    m_displaced.evacuate(output, fallback);
    if (scratchpadManager() != nullptr) {
      scratchpadManager()->releaseOutput(output);
    }

    if (m_sessionLock != nullptr) {
      m_sessionLock->forgetOutput(output->wlr());
    }
    const bool heldLoginPicture = output->holdsLoginPicture();
    m_screens.remove(*output);
    if (!m_sessionState.stopping()) {
      m_magnifier->outputsChanged();
      // A still may have waited for the removed screen's theme fade alone.
      if (m_stillCapture != nullptr) {
        m_stillCapture->screenIdle();
      }
    }
    m_frontDoor->notify(FrontDoor::Notice::ConfiguredWork);
    updatePresenting();
    if (hadRuntimeEffect && !m_sessionState.stopping()) {
      m_effects.prepare(m_device.renderer());
    }
    markDirty(Dirty::Banner | Dirty::QuitConfirm);
    if (sessionLocked()) {
      m_layers.updateLockBlank();
    }
    if (m_sessionLock != nullptr) {
      m_sessionLock->outputsChanged();
    }
    updateOutputManagerConfig();
    if (!m_sessionState.stopping()) {
      if (heldLoginPicture) {
        loginPictureLeft();
        // Before the refocus below, which takes the window under the pointer.
        giveLoginFocus();
      }
      m_focus->refocusAfterUnplug();
    }
    // Scratchpad and pinned views rehome without going through setWorkspace.
    m_windows.refreshScales();
    m_layerSurfaces.refreshScales();
    scheduleDisplayLayoutRestore();
    scheduleLidHoldReconcile();
    m_outputConfigurator->applyWaitingConfig();
  }

  std::optional<std::vector<SavedOutput>> Server::liveDisplayLayout(std::span<const Output* const> heldOff) {
    std::vector<SavedOutput> outputs;
    std::vector<std::string> names;
    for (const auto& output : m_screens.all()) {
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
    if (m_sessionState.stopping() || m_displayLayoutRestoreIdle != nullptr) {
      return;
    }
    m_displayLayoutRestoreIdle =
        wl_event_loop_add_idle(wl_display_get_event_loop(m_device.display()), onDisplayLayoutRestoreIdle, this);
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
    if (!live || m_displayLayouts == nullptr || std::ranges::any_of(outputs(), [](const auto& output) {
          return output->dpmsOff() && !output->lidDark();
        })) {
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
      const auto target = std::ranges::find_if(outputs(), [&output](const auto& candidate) {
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
        const auto target = std::ranges::find_if(outputs(), [&held](const auto& output) {
          return savedOutputName(output->identity()) == held.name;
        });
        if (target != outputs().end()) {
          rememberOutputEnableOverride(**target, held.enabled);
        }
      }
      return;
    }
    kLog.info("outputs {}: restoring their saved layout", names);
    std::ranges::sort(names);
    m_outputConfigurator->submitPolicy(OutputRequest{OutputLayoutRequest{
        .names = std::move(names), .outputs = std::move(wanted), .heldEnables = std::move(heldEnables)
    }});
  }

  void Server::onOutputPowerSetMode(wl_listener* listener, void* data) {
    Server* self = wl_container_of(listener, self, m_outputPowerSetMode);
    const auto* event = static_cast<wlr_output_power_v1_set_mode_event*>(data);
    for (const auto& output : self->outputs()) {
      if (output->wlr() == event->output) {
        (void)output->setPowered(event->mode == ZWLR_OUTPUT_POWER_V1_MODE_ON);
        // The panel's orientation sensor stops and starts with it.
        self->scheduleLidHoldReconcile();
        if (event->mode == ZWLR_OUTPUT_POWER_V1_MODE_ON) {
          self->scheduleDisplayLayoutRestore();
          self->checkFirstFrames();
        }
        self->syncScreenActivity();
        return;
      }
    }
  }

  void Server::syncScreenActivity() {
    if (m_screenActivity != nullptr) {
      m_screenActivity->setScreenOn(std::ranges::any_of(outputs(), [](const auto& o) {
        return o->desktopEnabled() && !o->dpmsOff();
      }));
    }
  }

  void Server::onOutputManagerApply(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_outputManagerApply);
    self->m_outputConfigurator->submitClient(static_cast<wlr_output_configuration_v1*>(data), false);
  }

  void Server::onOutputManagerTest(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_outputManagerTest);
    self->m_outputConfigurator->submitClient(static_cast<wlr_output_configuration_v1*>(data), true);
  }

  void Server::onOutputLayoutChange(wl_listener* listener, void* /*data*/) {
    Server* self;
    self = wl_container_of(listener, self, m_outputLayoutChange);
    // Before the next frame: a commit that lands late can grow the layout while the session is locked.
    self->m_layers.updateLockBlank();
    self->markDirty(Dirty::Backdrop);
    self->remapTouches();
    // A neighbour appearing, moving, or resizing changes where every output's content clip has to sit, and the clip is
    // refreshed from arrangeLayers.
    for (const auto& output : self->outputs()) {
      output->markDirty(Dirty::LayerArrange);
    }
    if (self->m_stillCapture != nullptr) {
      self->m_stillCapture->outputsChanged();
    }
    if (!self->m_outputConfigurator->publicationHeld()) {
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
    const bool held = m_outputConfigurator->publicationHeld();
    if (m_inputCapture != nullptr && !held) {
      m_inputCapture->updateOutputs();
    }
    if (m_outputManager == nullptr || held) {
      return;
    }
    wlr_output_configuration_v1* cfg = wlr_output_configuration_v1_create();
    for (const auto& output : outputs()) {
      wlr_output_configuration_head_v1* head = wlr_output_configuration_head_v1_create(cfg, output->wlr());
      // Physical DPMS is not logical disablement. Protocol-disabled heads are
      // absent from the desktop; DPMS-off heads remain mapped there.
      head->state.enabled = output->desktopEnabled() || output->mirrorSource() != nullptr;
      if (wlr_output_layout_output* lo = wlr_output_layout_get(outputLayout(), output->wlr())) {
        head->state.x = lo->x;
        head->state.y = lo->y;
      }
    }
    wlr_output_manager_v1_set_configuration(m_outputManager, cfg);
  }

  bool Server::initialOutputEnabled(const Output& output) {
    return !lidHoldsOff(output) && policyOutputEnabled(output);
  }

  void Server::outputPropertiesChanged(Output& output) {
    if (m_desktopOutputManager != nullptr) {
      m_desktopOutputManager->outputPropertiesChanged(output);
    }
  }

  void Server::broadcastOutput(Output& output) {
    if (m_desktopOutputManager != nullptr) {
      m_desktopOutputManager->broadcast(output);
    }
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
    const auto screens = m_screens.all();
    const auto found = std::ranges::find(screens, &output, &std::unique_ptr<Output>::get);
    const auto index = static_cast<size_t>(found - screens.begin());
    // An output still being created is not in the list yet.
    if (found == screens.end()) {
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
    if (m_sessionState.stopping() || m_lidHoldReconcileIdle != nullptr) {
      return;
    }
    m_lidHoldReconcileIdle = wl_event_loop_add_idle(wl_display_get_event_loop(m_device.display()), onLidHoldReconcileIdle, this);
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
    for (const auto& output : m_screens.all()) {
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
    if (m_outputConfigurator->pending()) {
      return;
    }
    const bool lidClosed = lidClosedForHold();
    const auto screens = m_screens.all();
    const std::vector<LidHoldOutput> outputs = lidHoldOutputs();
    // Each commit schedules the next pass, so one change per pass reaches the settled state.
    for (size_t i = 0; i < outputs.size(); ++i) {
      switch (lidHoldAction(outputs, i, lidClosed)) {
      case LidHoldAction::None:
        continue;
      case LidHoldAction::Disable:
        kLog.info("output '{}': lid closed, taking the panel off the desktop", screens[i]->wlr()->name);
        (void)m_outputConfigurator->submitPolicy(OutputRequest{OutputEnableRequest{screens[i].get(), false, true}});
        return;
      case LidHoldAction::Enable:
        kLog.info("output '{}': lid hold released, putting the panel back", screens[i]->wlr()->name);
        (void)m_outputConfigurator->submitPolicy(OutputRequest{OutputEnableRequest{screens[i].get(), true, true}});
        return;
      }
    }
    // A panel under a closed lid stays on the desktop but dark, unless another display mirrors it.
    bool darkChanged = false;
    bool lit = false;
    for (size_t i = 0; i < outputs.size(); ++i) {
      Output& output = *screens[i];
      const bool mirrored =
          std::ranges::any_of(screens, [&output](const auto& other) { return other->mirrorSource() == &output; });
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
      checkFirstFrames();
    }
    std::vector<std::string> held;
    for (const auto& output : screens) {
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
    for (const auto& output : outputs()) {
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
    if (m_sessionState.stopping()) {
      return;
    }
    if (m_tabletUseTimer == nullptr) {
      m_tabletUseTimer = wl_event_loop_add_timer(wl_display_get_event_loop(m_device.display()), onTabletUseTimer, this);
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

  void Server::rememberOutputEnableOverride(const Output& output, bool enabled) {
    m_outputEnableOverrides.remember(output.identity(), enabled);
  }

  bool Server::setOutputEnabled(Output& output, bool enabled) {
    return output.desktopEnabled() == enabled
        || m_outputConfigurator->submitPolicy(OutputRequest{OutputEnableRequest{&output, enabled}});
  }

  struct OutputPolicy final : OutputConfigurator::Policy {
    explicit OutputPolicy(Server& server) : m_server(server) {}

    [[nodiscard]] wlr_backend* backend() const override { return m_server.m_backend; }
    [[nodiscard]] wlr_renderer* renderer() const override { return m_server.renderer(); }
    [[nodiscard]] wlr_output_layout* outputLayout() const override { return m_server.outputLayout(); }
    [[nodiscard]] Output* outputFromWlr(wlr_output* output) const override { return m_server.outputFromWlr(output); }
    [[nodiscard]] bool sessionLocked() const override { return m_server.sessionLocked(); }

    void noteRequest() override { m_server.noteConfiguredRequest(); }

    [[nodiscard]] bool requestStale(const OutputRequest& request) override {
      return std::visit(
          Overloaded{
              [this](const OutputEnableRequest& enable) {
                if (!enable.lid) {
                  return false;
                }
                const bool lidClosed = m_server.lidClosedForHold();
                const std::vector<LidHoldOutput> holds = m_server.lidHoldOutputs();
                const auto target = std::ranges::find(m_server.outputs(), enable.output, &std::unique_ptr<Output>::get);
                const LidHoldAction wanted = enable.enabled ? LidHoldAction::Enable : LidHoldAction::Disable;
                const bool stale = target == m_server.outputs().end()
                    || lidHoldAction(holds, static_cast<size_t>(target - m_server.outputs().begin()), lidClosed)
                        != wanted;
                if (stale) {
                  m_server.scheduleLidHoldReconcile();
                }
                return stale;
              },
              [this](const OutputTurn& turn) {
                const bool stale = nextTurnFor(m_server) != turn;
                if (stale) {
                  m_server.scheduleLidHoldReconcile();
                }
                return stale;
              },
              [this](const OutputLayoutRequest& layout) {
                std::vector<std::string> names;
                for (const auto& output : m_server.outputs()) {
                  names.push_back(savedOutputName(output->identity()));
                }
                std::ranges::sort(names);
                return names != layout.names;
              },
          },
          request
      );
    }

    [[nodiscard]] wlr_output_configuration_v1* buildRequest(const OutputRequest& request) const override {
      return std::visit(
          Overloaded{
              [this](const OutputLayoutRequest& layout) {
                wlr_output_configuration_v1* built = wlr_output_configuration_v1_create();
                for (const auto& output : m_server.outputs()) {
                  wlr_output_configuration_head_v1* head = wlr_output_configuration_head_v1_create(built, output->wlr());
                  head->state.enabled = output->desktopEnabled() || output->mirrorSource() != nullptr;
                  const wlr_box box = output->layoutBox();
                  // A saved layout knows no turn: the panel goes back to it, and the next reconcile turns it again.
                  head->state.x = box.x - output->turnShift()[0];
                  head->state.y = box.y - output->turnShift()[1];
                  head->state.transform = output->chosenTransform();
                  const std::string name = savedOutputName(output->identity());
                  if (const auto saved = std::ranges::find(layout.outputs, name, &SavedOutput::name);
                      saved != layout.outputs.end()) {
                    applySavedHead(head->state, *output->wlr(), *saved);
                  }
                }
                return built;
              },
              [this](const OutputTurn& turn) { return turnConfig(m_server, turn); },
              [this](const OutputEnableRequest& enable) {
                wlr_output_configuration_v1* built = wlr_output_configuration_v1_create();
                for (const auto& output : m_server.outputs()) {
                  wlr_output_configuration_head_v1* head = wlr_output_configuration_head_v1_create(built, output->wlr());
                  // A mirror is reported enabled: an off head would end it.
                  head->state.enabled = output.get() == enable.output
                      ? enable.enabled
                      : output->desktopEnabled() || output->mirrorSource() != nullptr;
                  const wlr_box box = output->layoutBox();
                  head->state.x = box.x;
                  head->state.y = box.y;
                }
                return built;
              },
          },
          request
      );
    }

    [[nodiscard]] OutputHeadSnapshot snapshotHead(const Output& output) const override {
      return {
          .wasLidHeld = !output.desktopEnabled() && m_server.lidHoldsOff(output),
          .live = liveSavedOutput(output, output.mirrorSource() != nullptr),
      };
    }

    void applySucceeded(const OutputRequest* request, std::span<const AppliedOutputHead> requested) override {
      const OutputApplyOrigin origin = originOf(request);
      const std::vector<HeldOutputEnable>* heldEnables = nullptr;
      const OutputTurn* turn = nullptr;
      if (request != nullptr) {
        const auto& policy = *request;
        if (const auto* layout = std::get_if<OutputLayoutRequest>(&policy)) {
          heldEnables = &layout->heldEnables;
        }
        turn = std::get_if<OutputTurn>(&policy);
      }

      // 1-3: record session choices, update mirrors, adopt logical enablement and held choices.
      for (const AppliedOutputHead& entry : requested) {
        // A panel the lid holds off keeps the choice it had: an off head for it is the hold, not the user.
        const bool heldOff = !entry.head->state.enabled && entry.wasLidHeld;
        const bool hardware = origin == OutputApplyOrigin::Lid || origin == OutputApplyOrigin::Turn;
        if (!hardware && !heldOff) {
          m_server.rememberOutputEnableOverride(*entry.output, entry.head->state.enabled);
        }
        // Mirrors are reported enabled: enabled keeps the mirror with its new mode, disabled ends it and powers off.
        if (entry.output->mirrorSource() != nullptr) {
          if (entry.head->state.enabled) {
            entry.output->scheduleFullFrame();
            continue;
          }
          entry.output->setMirrorSource(nullptr, /*applyState=*/false);
          if (const std::string name = savedOutputName(entry.output->identity());
              configOwnedOutput(config(), configRootOutputTables(), entry.output->identity()).sets("mirror")) {
            kLog.info(
                "output '{}': {} sets mirror; not saving it to displays.toml", name,
                configRootPath().filename().string()
            );
          } else if (const auto file = includedDisplaysFile()) {
            saveMirror(*file, name, std::nullopt, reloadAfterSave(*file));
          }
        }
        entry.output->adoptOutputManagerEnabled(entry.head->state.enabled);
      }
      if (heldEnables != nullptr) {
        for (const HeldOutputEnable& held : *heldEnables) {
          const auto target = std::ranges::find_if(m_server.outputs(), [&held](const auto& output) {
            return savedOutputName(output->identity()) == held.name;
          });
          if (target != m_server.outputs().end()) {
            m_server.rememberOutputEnableOverride(**target, held.enabled);
          }
        }
      }

      // 4: end running interactions.
      m_server.keybinds().cancelModifierTap();
      m_server.m_cursor->cancelLayoutInteraction();
      m_server.m_gestures->cancelForLayoutChange();
      m_server.m_overview->forceClose();
      for (const auto& output : m_server.outputs()) {
        if (WorkspaceGroup* group = output->workspaceGroup()) {
          group->slideFinish();
        }
      }

      // 5: adopt turn, then add destinations before removing sources.
      adoptTurn(m_server, turn, origin == OutputApplyOrigin::Layout, requested);

      for (const AppliedOutputHead& entry : requested) {
        if (entry.head->state.enabled && entry.output->mirrorSource() == nullptr) {
          entry.output->applyOutputManagerLayout(entry.head->state.x, entry.head->state.y);
        }
      }
      for (const AppliedOutputHead& entry : requested) {
        if (!entry.head->state.enabled) {
          entry.output->applyOutputManagerLayout(entry.head->state.x, entry.head->state.y);
        }
      }

      // 6: evacuate disabled outputs and schedule displaced view restore.
      for (const AppliedOutputHead& entry : requested) {
        if (!entry.wasDesktopEnabled || entry.head->state.enabled) {
          continue;
        }
        Output* fallback = nullptr;
        for (const auto& candidate : m_server.outputs()) {
          if (candidate.get() != entry.output && candidate->desktopEnabled() && candidate->wlr()->enabled) {
            fallback = candidate.get();
            break;
          }
        }
        m_server.m_displaced.evacuate(entry.output, fallback);
      }
      m_server.m_displaced.scheduleRestore();
      m_server.markDirty(Dirty::Banner | Dirty::QuitConfirm);
      if (m_server.sessionLocked()) {
        m_server.layers().updateLockBlank();
      }
      m_server.updateIdleInhibit();
      m_server.colorPort().updatePreferredDescriptions();
      m_server.refocus();
      m_server.m_windows.refreshScales();
      m_server.m_layerSurfaces.refreshScales();

      // 7: save displays.toml and remember the layout of the connected set for Client and Enable only.
      const bool userApply = origin == OutputApplyOrigin::Client || origin == OutputApplyOrigin::Enable;
      if (!userApply) {
        return;
      }
      std::vector<SavedOutput> saved;
      saved.reserve(requested.size());
      for (const AppliedOutputHead& entry : requested) {
        SavedOutput changed = changedOutputKeys(entry.live, requestedSavedOutput(entry));
        std::vector<std::string> owned;
        for (const std::string& key :
             configOwnedOutput(config(), configRootOutputTables(), entry.output->identity()).keys) {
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
        saveOutputs(*file, saved, reloadAfterSave(*file));
      } else {
        kLog.warn(
            "{} does not include displays.toml; output state is not saved", configRootPath().filename().string()
        );
      }
      std::vector<const Output*> heldOff;
      for (const AppliedOutputHead& entry : requested) {
        if (!entry.head->state.enabled && entry.wasLidHeld) {
          heldOff.push_back(entry.output);
        }
      }
      if (auto layout = m_server.liveDisplayLayout(heldOff)) {
        m_server.m_displayLayouts->remember(std::move(*layout));
      }
    }

    void publish() override { m_server.updateOutputManagerConfig(); }

    void afterApply(const OutputRequest* request, bool ok) override {
      const OutputApplyOrigin origin = originOf(request);
      // A failed lid or turn apply does not retry, or it would loop.
      if (ok || (origin != OutputApplyOrigin::Lid && origin != OutputApplyOrigin::Turn)) {
        m_server.scheduleLidHoldReconcile();
      }
    }

    void applyConfig() override { m_server.applyOutputConfig(); }

    void waitingConfigApplied() override {
      if (m_server.m_desktopOutputManager != nullptr) {
        m_server.m_desktopOutputManager->propertiesChanged();
      }
    }

    // Reads a saved change back into the config. A config that waited for the save is applied either way.
    [[nodiscard]] WriteDone reloadAfterSave(const std::filesystem::path& file) {
      m_server.m_outputConfigurator->saveStarted();
      return [server = &m_server, file](bool ok) {
        server->m_outputConfigurator->saveEnded();
        if (ok) {
          server->handleConfigReload(reloadConfig());
          server->scheduleDisplayLayoutRestore();
        } else {
          kLog.warn("failed to save output state to '{}'", file.string());
        }
        server->m_outputConfigurator->applyWaitingConfig();
      };
    }

    void queueSettled() override { m_server.m_frontDoor->notify(FrontDoor::Notice::ConfiguredWork); }

    static OutputApplyOrigin originOf(const OutputRequest* request) {
      if (request == nullptr) {
        return OutputApplyOrigin::Client;
      }
      const auto& policy = *request;
      return std::visit(
          Overloaded{
              [](const OutputEnableRequest& enable) {
                return enable.lid ? OutputApplyOrigin::Lid : OutputApplyOrigin::Enable;
              },
              [](const OutputLayoutRequest&) { return OutputApplyOrigin::Layout; },
              [](const OutputTurn&) { return OutputApplyOrigin::Turn; },
          },
          policy
      );
    }

    static std::optional<OutputTurn> nextTurnFor(const Server& server) {
      if (!server.sessionActive()) {
        return std::nullopt;
      }
      const Output* panel = server.turningPanel();
      const std::optional<AutoRotateState> state = panel != nullptr ? server.autoRotateState(*panel) : std::nullopt;
      for (const auto& output : server.outputs()) {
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

    static void adoptTurn(
        Server& server, const OutputTurn* turn, bool saved, std::span<const AppliedOutputHead> requested
    ) {
      if (turn != nullptr) {
        for (const AppliedOutputHead& entry : requested) {
          const auto chosen = static_cast<wl_output_transform>(entry.live.transform.value_or(0));
          if (entry.output == turn->output) {
            entry.output->setTurn(turn->transform, chosen);
          } else if (entry.live.position) {
            entry.output->setTurnShift(
                {entry.head->state.x - (*entry.live.position)[0], entry.head->state.y - (*entry.live.position)[1]}
            );
          }
        }
        return;
      }
      for (const AppliedOutputHead& entry : requested) {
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
          const std::optional<AutoRotateState> state = server.autoRotateState(*entry.output);
          server.m_turnDismissed = state ? std::optional(state->edge) : std::nullopt;
          // The displays beside it stay where they are now.
          for (const auto& output : server.outputs()) {
            output->setTurnShift({});
          }
        }
      }
    }

    // Every head as it is now, the panel turned, and what its user placed right of or below it still next to it.
    static wlr_output_configuration_v1* turnConfig(const Server& server, const OutputTurn& turn) {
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
      for (const auto& output : server.outputs()) {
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

    Server& m_server;
  };

  // Runs at the end of a lid hold pass, so no apply is pending and the panel's own state is settled.
  void Server::reconcileAutoRotate() {
    Output* panel = turningPanel();
    const std::optional<AutoRotateState> state = panel != nullptr ? autoRotateState(*panel) : std::nullopt;
    if (m_orientationWatch != nullptr) {
      // System1 hands the sensor to the session in front, and a dark panel needs none.
      m_orientationWatch->setClaimed(state && autoRotates(*state) && !panel->dpmsOff() && sessionActive());
    }
    std::vector<std::string> status;
    for (const auto& output : outputs()) {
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
    if (const std::optional<OutputTurn> turn = OutputPolicy::nextTurnFor(*this)) {
      kLog.info(
          "output '{}': turning with the computer, transform {} to {}", turn->output->wlr()->name,
          static_cast<int>(turn->output->wlr()->transform),
          static_cast<int>(turn->transform.value_or(turn->output->chosenTransform()))
      );
      (void)m_outputConfigurator->submitPolicy(OutputRequest{*turn});
    }
  }

  std::unique_ptr<OutputConfigurator> server_events::createOutputConfigurator(Server& server) {
    return std::make_unique<OutputConfigurator>(std::make_unique<OutputPolicy>(server));
  }

} // namespace andromeda
