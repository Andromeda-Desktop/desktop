#include "output/output_configurator.h"

#include "core/log.h"
#include "output/output.h"
#include "workspace/workspace.h"

#include <cstdlib>
#include <optional>

namespace andromeda {

  namespace {
    constexpr Logger kLog("server");

    struct SceneRectDestroy {
      void operator()(wlr_scene_rect* rect) const {
        if (rect != nullptr) {
          wlr_scene_node_destroy(&rect->node);
        }
      }
    };
    using FrameMasks = std::vector<std::unique_ptr<wlr_scene_rect, SceneRectDestroy>>;

    struct BackendSnapshot {
      wlr_output* output = nullptr;
      bool enabled = false;
      wlr_output_mode* mode = nullptr;
      int width = 0;
      int height = 0;
      int refresh = 0;
      float scale = 1.0F;
      wl_output_transform transform = WL_OUTPUT_TRANSFORM_NORMAL;
      bool adaptiveSyncSupported = false;
      bool adaptiveSyncEnabled = false;
    };

    // Each step draws on the render thread and commits from its kick. WaitingContext waits for the render thread to
    // return the GL context; Drawing has a submitted draw whose commit is due.
    enum class ApplyStage : uint8_t {
      ApplyWaitingContext,
      ApplyDrawing,
      RestoreGroupWaitingContext,
      RestoreGroupDrawing,
      RestoreDormantWaitingContext,
      RestoreDormantDrawing,
      RestoreEnabledWaitingContext,
      RestoreEnabledDrawing,
    };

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

    void stageOutputSnapshot(wlr_output_state& state, const BackendSnapshot& snapshot, bool enabled) {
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

    // A dormant output's restore enables it to put its mode back; it goes off again at once.
    bool disableDormant(const BackendSnapshot& snapshot) {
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

  struct OutputConfigurator::Apply {
    wlr_output_configuration_v1* config = nullptr;
    bool testOnly = false;
    std::optional<OutputRequest> policyRequest;
    wlr_backend_output_state* states = nullptr;
    size_t statesLen = 0;
    std::vector<AppliedOutputHead> requested;
    wlr_output_swapchain_manager swapchainManager{};
    bool swapchainManagerFinished = false;
    std::vector<BackendSnapshot> snapshots;
    std::vector<wlr_backend_output_state> rollbackStates;
    FrameMasks configuredFrameMasks;
    ApplyStage stage = ApplyStage::ApplyWaitingContext;
    size_t restoreIndex = 0;
    wlr_output_swapchain_manager stepManager{};
    bool stepManagerLive = false;
    wlr_backend_output_state restore{};
    bool restoreLive = false;
    bool commitAttempted = false;
    bool restoredAsGroup = false;
    bool restoredIndividually = true;
    bool ok = false;

    void endStepDraw() {
      if (stepManagerLive) {
        wlr_output_swapchain_manager_finish(&stepManager);
        stepManagerLive = false;
      }
      if (restoreLive) {
        wlr_output_state_finish(&restore.base);
        restoreLive = false;
      }
    }
  };

  OutputConfigurator::OutputConfigurator(std::unique_ptr<Policy> policy) : m_policy(std::move(policy)) {}

  OutputConfigurator::~OutputConfigurator() = default;

  bool OutputConfigurator::submitClient(wlr_output_configuration_v1* config, bool testOnly) {
    return enqueueOrRun(QueuedRequest{config}, testOnly);
  }

  bool OutputConfigurator::submitPolicy(OutputRequest request) {
    return enqueueOrRun(QueuedRequest{std::move(request)}, false);
  }

  bool OutputConfigurator::enqueueOrRun(QueuedRequest request, bool testOnly) {
    m_policy->noteRequest();
    if (!testOnly && (m_apply != nullptr || !m_queue.empty())) {
      m_queue.push_back(std::move(request));
      return true;
    }
    if (!testOnly && !fx_renderer_context_home(m_policy->renderer())) {
      m_queue.push_back(std::move(request));
      fx_renderer_kick(m_policy->renderer(), onContextHome, this);
      return true;
    }
    if (auto* const* client = std::get_if<wlr_output_configuration_v1*>(&request)) {
      return run(*client, testOnly, std::nullopt);
    }
    OutputRequest payload = std::move(std::get<OutputRequest>(request));
    wlr_output_configuration_v1* config = m_policy->buildRequest(payload);
    return run(config, testOnly, std::move(payload));
  }

  bool OutputConfigurator::run(
      wlr_output_configuration_v1* config, bool testOnly, std::optional<OutputRequest> policyRequest
  ) {
    size_t statesLen = 0;
    wlr_backend_output_state* states = wlr_output_configuration_v1_build_state(config, &statesLen);
    if (states == nullptr) {
      wlr_output_configuration_v1_send_failed(config);
      wlr_output_configuration_v1_destroy(config);
      return false;
    }

    std::vector<AppliedOutputHead> requested;
    wlr_output_configuration_head_v1* head = nullptr;
    wl_list_for_each(head, &config->heads, link) {
      if (Output* output = m_policy->outputFromWlr(head->state.output)) {
        OutputHeadSnapshot snapshot = m_policy->snapshotHead(*output);
        requested.push_back({
            .head = head,
            .output = output,
            .wasDesktopEnabled = output->desktopEnabled(),
            .wasMirror = output->mirrorSource() != nullptr,
            .wasLidHeld = snapshot.wasLidHeld,
            .shownTransform = output->wlr()->transform,
            .live = std::move(snapshot.live),
        });
      }
    }

    // Output management describes logical desktop membership, while DPMS is physical power. Keep an already sleeping
    // logical output asleep; reject changes that cannot be applied while asleep.
    bool sleepingStateValid = true;
    for (size_t i = 0; i < statesLen; ++i) {
      Output* output = m_policy->outputFromWlr(states[i].output);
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

    auto apply = std::make_unique<Apply>();
    apply->config = config;
    apply->testOnly = testOnly;
    apply->policyRequest = std::move(policyRequest);
    apply->states = states;
    apply->statesLen = statesLen;
    apply->requested = std::move(requested);
    wlr_output_swapchain_manager_init(&apply->swapchainManager, m_policy->backend());
    apply->ok = sleepingStateValid && wlr_output_swapchain_manager_prepare(&apply->swapchainManager, states, statesLen);
    if (apply->ok && !testOnly) {
      apply->snapshots.resize(statesLen);
      apply->rollbackStates.resize(statesLen);
      for (size_t i = 0; i < statesLen; ++i) {
        wlr_output* output = states[i].output;
        BackendSnapshot& snapshot = apply->snapshots[i];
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
        wlr_backend_output_state& rollback = apply->rollbackStates[i];
        rollback.output = output;
        wlr_output_state_init(&rollback.base);
        stageOutputSnapshot(rollback.base, snapshot, snapshot.enabled);
      }

      apply->stage = ApplyStage::ApplyWaitingContext;
      m_apply = std::move(apply);
      if (drawStep()) {
        return true;
      }
      apply = std::move(m_apply);
      apply->ok = false;
    }
    complete(*apply);
    return apply->ok;
  }

  bool OutputConfigurator::drawStep() {
    Apply& apply = *m_apply;
    wlr_renderer* renderer = m_policy->renderer();
    if (!fx_renderer_context_home(renderer)) {
      switch (apply.stage) {
      case ApplyStage::ApplyWaitingContext:
      case ApplyStage::ApplyDrawing:
        apply.stage = ApplyStage::ApplyWaitingContext;
        break;
      case ApplyStage::RestoreGroupWaitingContext:
      case ApplyStage::RestoreGroupDrawing:
        apply.stage = ApplyStage::RestoreGroupWaitingContext;
        break;
      case ApplyStage::RestoreDormantWaitingContext:
      case ApplyStage::RestoreDormantDrawing:
        apply.stage = ApplyStage::RestoreDormantWaitingContext;
        break;
      case ApplyStage::RestoreEnabledWaitingContext:
      case ApplyStage::RestoreEnabledDrawing:
        apply.stage = ApplyStage::RestoreEnabledWaitingContext;
        break;
      }
      fx_renderer_kick(renderer, onApplyKick, this);
      return true;
    }

    wlr_output_swapchain_manager* manager = &apply.stepManager;
    wlr_backend_output_state* pending = &apply.restore;
    size_t pendingLen = 1;
    ApplyStage drawingStage = ApplyStage::ApplyDrawing;
    switch (apply.stage) {
    case ApplyStage::ApplyWaitingContext:
    case ApplyStage::ApplyDrawing:
      manager = &apply.swapchainManager;
      pending = apply.states;
      pendingLen = apply.statesLen;
      drawingStage = ApplyStage::ApplyDrawing;
      break;
    case ApplyStage::RestoreGroupWaitingContext:
    case ApplyStage::RestoreGroupDrawing:
      pending = apply.rollbackStates.data();
      pendingLen = apply.rollbackStates.size();
      drawingStage = ApplyStage::RestoreGroupDrawing;
      break;
    case ApplyStage::RestoreDormantWaitingContext:
    case ApplyStage::RestoreDormantDrawing:
      drawingStage = ApplyStage::RestoreDormantDrawing;
      break;
    case ApplyStage::RestoreEnabledWaitingContext:
    case ApplyStage::RestoreEnabledDrawing:
      drawingStage = ApplyStage::RestoreEnabledDrawing;
      break;
    }
    fx_renderer_defer_submits(renderer, true);
    const bool built = buildSceneStates(apply, *manager, pending, pendingLen);
    fx_renderer_defer_submits(renderer, false);
    if (!built) {
      return false;
    }
    apply.stage = drawingStage;
    fx_renderer_kick(renderer, onApplyKick, this);
    return true;
  }

  void OutputConfigurator::onApplyKick(void* data, bool drawn) {
    auto* self = static_cast<OutputConfigurator*>(data);
    switch (self->m_apply->stage) {
    case ApplyStage::ApplyWaitingContext:
    case ApplyStage::RestoreGroupWaitingContext:
    case ApplyStage::RestoreDormantWaitingContext:
    case ApplyStage::RestoreEnabledWaitingContext:
      if (!self->drawStep()) {
        self->stepDone(false);
      }
      return;
    case ApplyStage::ApplyDrawing:
    case ApplyStage::RestoreGroupDrawing:
    case ApplyStage::RestoreDormantDrawing:
    case ApplyStage::RestoreEnabledDrawing:
      self->stepDone(drawn);
      return;
    }
  }

  void OutputConfigurator::stepDone(bool drawn) {
    Apply& apply = *m_apply;
    switch (apply.stage) {
    case ApplyStage::ApplyWaitingContext:
    case ApplyStage::ApplyDrawing: {
      bool committed = false;
      if (drawn) {
        // Hold manager publication until the logical layout transaction finishes.
        m_deferPublication = true;
        apply.commitAttempted = true;
        committed = commitSceneStates(apply.states, apply.statesLen);
        if (committed) {
          wlr_output_swapchain_manager_apply(&apply.swapchainManager);
        }
      }
      apply.ok = committed;
      if (committed || !apply.commitAttempted) {
        finish();
        return;
      }
      wlr_output_swapchain_manager_finish(&apply.swapchainManager);
      apply.swapchainManagerFinished = true;
      for (size_t i = 0; i < apply.statesLen; ++i) {
        wlr_output_state_finish(&apply.states[i].base);
        wlr_output_state_init(&apply.states[i].base);
      }
      apply.stage = ApplyStage::RestoreGroupWaitingContext;
      wlr_output_swapchain_manager_init(&apply.stepManager, m_policy->backend());
      apply.stepManagerLive = true;
      if (wlr_output_swapchain_manager_prepare(
              &apply.stepManager, apply.rollbackStates.data(), apply.rollbackStates.size()
          )
          && drawStep()) {
        return;
      }
      stepDone(false);
      return;
    }
    case ApplyStage::RestoreGroupWaitingContext:
    case ApplyStage::RestoreGroupDrawing:
      apply.restoredAsGroup = drawn && commitSceneStates(apply.rollbackStates.data(), apply.rollbackStates.size());
      if (apply.restoredAsGroup) {
        wlr_output_swapchain_manager_apply(&apply.stepManager);
      }
      apply.endStepDraw();
      for (wlr_backend_output_state& rollback : apply.rollbackStates) {
        wlr_output_state_finish(&rollback.base);
      }
      apply.rollbackStates.clear();
      apply.stage = ApplyStage::RestoreDormantWaitingContext;
      apply.restoreIndex = 0;
      continueRestore();
      return;
    case ApplyStage::RestoreDormantWaitingContext:
    case ApplyStage::RestoreDormantDrawing:
    case ApplyStage::RestoreEnabledWaitingContext:
    case ApplyStage::RestoreEnabledDrawing: {
      const bool dormant = apply.stage == ApplyStage::RestoreDormantWaitingContext
          || apply.stage == ApplyStage::RestoreDormantDrawing;
      bool committed = drawn && commitSceneStates(&apply.restore, 1);
      if (committed) {
        wlr_output_swapchain_manager_apply(&apply.stepManager);
      }
      apply.endStepDraw();
      if (dormant) {
        committed = disableDormant(apply.snapshots[apply.restoreIndex]) && committed;
      }
      apply.restoredIndividually = apply.restoredIndividually && committed;
      ++apply.restoreIndex;
      continueRestore();
      return;
    }
    }
  }

  void OutputConfigurator::continueRestore() {
    Apply& apply = *m_apply;
    while (true) {
      bool dormant = false;
      switch (apply.stage) {
      case ApplyStage::RestoreDormantWaitingContext:
      case ApplyStage::RestoreDormantDrawing:
        dormant = true;
        break;
      case ApplyStage::RestoreEnabledWaitingContext:
      case ApplyStage::RestoreEnabledDrawing:
        dormant = false;
        break;
      case ApplyStage::ApplyWaitingContext:
      case ApplyStage::ApplyDrawing:
      case ApplyStage::RestoreGroupWaitingContext:
      case ApplyStage::RestoreGroupDrawing:
        std::unreachable();
      }
      if (apply.restoreIndex >= apply.snapshots.size()) {
        if (dormant && !apply.restoredAsGroup) {
          apply.stage = ApplyStage::RestoreEnabledWaitingContext;
          apply.restoreIndex = 0;
          continue;
        }
        finish();
        return;
      }
      const BackendSnapshot& snapshot = apply.snapshots[apply.restoreIndex];
      if (snapshot.enabled == dormant) {
        ++apply.restoreIndex;
        continue;
      }
      if (dormant) {
        // Restore each previously off output alone to avoid enabling several at once.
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
      wlr_output_swapchain_manager_init(&apply.stepManager, m_policy->backend());
      apply.stepManagerLive = true;
      if (wlr_output_swapchain_manager_prepare(&apply.stepManager, &apply.restore, 1) && drawStep()) {
        return;
      }
      apply.endStepDraw();
      if (dormant) {
        (void)disableDormant(snapshot);
      }
      apply.restoredIndividually = false;
      ++apply.restoreIndex;
    }
  }

  void OutputConfigurator::finish() {
    const std::unique_ptr<Apply> apply = std::move(m_apply);
    if (apply->commitAttempted && !apply->ok) {
      if (!apply->restoredIndividually) {
        kLog.error("failed to restore all outputs after a partial output-management commit");
      } else if (!apply->restoredAsGroup) {
        kLog.warn("restored a partial output-management commit one output at a time");
      }
    }
    complete(*apply);
    startQueue();
  }

  void OutputConfigurator::onContextHome(void* data, bool /*ok*/) {
    static_cast<OutputConfigurator*>(data)->startQueue();
  }

  void OutputConfigurator::dropStale() {
    std::erase_if(m_queue, [this](const QueuedRequest& entry) {
      const auto* policy = std::get_if<OutputRequest>(&entry);
      return policy != nullptr && m_policy->requestStale(*policy);
    });
  }

  void OutputConfigurator::startQueue() {
    // An apply that ends while it starts re-enters through finish(); the loop below drains the rest.
    if (m_startingQueue) {
      return;
    }
    m_startingQueue = true;
    while (m_apply == nullptr) {
      dropStale();
      if (m_queue.empty()) {
        break;
      }
      if (!fx_renderer_context_home(m_policy->renderer())) {
        fx_renderer_kick(m_policy->renderer(), onContextHome, this);
        break;
      }
      QueuedRequest next = std::move(m_queue.front());
      m_queue.pop_front();
      if (auto* const* client = std::get_if<wlr_output_configuration_v1*>(&next)) {
        (void)run(*client, false, std::nullopt);
      } else {
        OutputRequest payload = std::move(std::get<OutputRequest>(next));
        wlr_output_configuration_v1* config = m_policy->buildRequest(payload);
        (void)run(config, false, std::move(payload));
      }
    }
    m_startingQueue = false;
    applyWaitingConfig();
    m_policy->queueSettled();
  }

  void OutputConfigurator::applyConfig() {
    if (pending() || m_savesInFlight > 0) {
      m_configWaiting = true;
      m_policy->noteRequest();
      return;
    }
    m_configWaiting = false;
    m_policy->applyConfig();
  }

  void OutputConfigurator::applyWaitingConfig() {
    if (!m_configWaiting || pending() || m_savesInFlight > 0 || m_stopping) {
      return;
    }
    m_configWaiting = false;
    m_policy->applyConfig();
    m_policy->waitingConfigApplied();
    m_policy->queueSettled();
  }

  void OutputConfigurator::abort() {
    if (m_stopping) {
      return;
    }
    wlr_renderer* renderer = m_policy->renderer();
    fx_renderer_cancel_kick(renderer, onContextHome, this);
    if (m_apply != nullptr) {
      fx_renderer_cancel_kick(renderer, onApplyKick, this);
      const std::unique_ptr<Apply> apply = std::move(m_apply);
      apply->endStepDraw();
      if (apply->commitAttempted) {
        kLog.warn("an output change cut short an output-management apply; outputs may hold a partial configuration");
      }
      apply->ok = false;
      complete(*apply);
    }
    for (const QueuedRequest& entry : m_queue) {
      if (auto* const* queued = std::get_if<wlr_output_configuration_v1*>(&entry)) {
        wlr_output_configuration_v1_send_failed(*queued);
        wlr_output_configuration_v1_destroy(*queued);
      }
    }
    m_queue.clear();
  }

  void OutputConfigurator::stop() {
    m_stopping = true;
    wlr_renderer* renderer = m_policy->renderer();
    fx_renderer_cancel_kick(renderer, onApplyKick, this);
    fx_renderer_cancel_kick(renderer, onContextHome, this);
  }

  void OutputConfigurator::complete(Apply& apply) {
    const OutputRequest* request = apply.policyRequest ? &*apply.policyRequest : nullptr;
    if (apply.ok && !apply.testOnly) {
      m_policy->applySucceeded(request, apply.requested);
    }
    if (apply.commitAttempted) {
      m_deferPublication = false;
    }

    if (!apply.swapchainManagerFinished) {
      wlr_output_swapchain_manager_finish(&apply.swapchainManager);
    }
    for (size_t i = 0; i < apply.statesLen; ++i) {
      wlr_output_state_finish(&apply.states[i].base);
    }
    for (wlr_backend_output_state& rollback : apply.rollbackStates) {
      wlr_output_state_finish(&rollback.base);
    }
    free(apply.states);
    if (apply.ok) {
      wlr_output_configuration_v1_send_succeeded(apply.config);
    } else {
      wlr_output_configuration_v1_send_failed(apply.config);
    }
    wlr_output_configuration_v1_destroy(apply.config);

    if (apply.commitAttempted) {
      m_policy->publish();
    }
    if (!apply.testOnly) {
      m_policy->afterApply(request, apply.ok);
    }
  }

  bool OutputConfigurator::buildSceneStates(
      Apply& apply, wlr_output_swapchain_manager& manager, wlr_backend_output_state* pending, size_t pendingLen
  ) {
    FrameMasks& masks = apply.configuredFrameMasks;
    masks.clear();
    for (size_t i = 0; i < pendingLen; ++i) {
      Output* output = m_policy->outputFromWlr(pending[i].output);
      if (output == nullptr) {
        return false;
      }
      const bool enabled = (pending[i].base.committed & WLR_OUTPUT_STATE_ENABLED) != 0 ? pending[i].base.enabled
                                                                                       : pending[i].output->enabled;
      const bool unbound = wlr_output_layout_get(m_policy->outputLayout(), pending[i].output) == nullptr;
      if (enabled && (m_policy->sessionLocked() || unbound)) {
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

  bool OutputConfigurator::commitSceneStates(wlr_backend_output_state* pending, size_t pendingLen) {
#ifdef ANDROMEDA_TEST_IPC
    if (m_failNextCommitStallMs > 0) {
      (void)fx_renderer_inject_submit_stall(m_policy->renderer(), m_failNextCommitStallMs);
      m_failNextCommitStallMs = 0;
      return false;
    }
#endif
    std::vector<std::unique_ptr<Output::SceneCommit>> observations;
    observations.reserve(pendingLen);
    for (size_t i = 0; i < pendingLen; ++i) {
      if (Output* output = m_policy->outputFromWlr(pending[i].output)) {
        observations.push_back(std::make_unique<Output::SceneCommit>(*output, pending[i].base, true));
      }
    }
    // Each output's successful commit event is authoritative even if a later child backend fails the group.
    return wlr_backend_commit(m_policy->backend(), pending, pendingLen);
  }

} // namespace andromeda
