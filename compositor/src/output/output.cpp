#include "output/output.h"

#include "config/config.h"
#include "config/resolve.h"
#include "core/animation_loop.h"
#include "core/event_time.h"
#include "core/greeter_mode.h"
#include "core/log.h"
#include "core/render_device.h"
#include "core/scanout_keeper.h"
#include "core/session_state.h"
#include "core/tracy.h"
#include "design_tokens.h"
#include "model/activity_port.h"
#include "model/color_port.h"
#include "model/focus_port.h"
#include "model/lock_port.h"
#include "model/magnifier_port.h"
#include "model/model_context.h"
#include "model/model_events.h"
#include "model/output_policy_port.h"
#include "model/overlay_port.h"
#include "model/overview_port.h"
#include "model/pointer_port.h"
#include "model/screen_list_port.h"
#include "model/still_port.h"
#include "output/connector_hdr_state.h"
#include "output/cursor_plane_pace.h"
#include "output/format_sequence.h"
#include "output/frame_limit.h"
#include "output/frame_schedule.h"
#include "output/gamma_transition.h"
#include "output/hdr_format.h"
#include "output/hdr_metadata.h"
#include "output/mirror.h"
#include "output/mode_selection.h"
#include "output/output_content.h"
#include "output/rendered_state_commit.h"
#include "output/screen_freeze.h"
#include "output/sdr_format.h"
#include "output/zoom.h"
#include "protocols/async_file_writer.h"
#include "qos/holds.h"
#include "scene/effect_registry.h"
#include "scene/effect_slots.h"
#include "scene/node.h"
#include "scene/scene_layers.h"
#include "scene/surface_position.h"
#include "settings/identity.h"
#include "surface/client_protocols.h"
#include "surface/commit_timing.h"
#include "surface/dsk_surface.h"
#include "surface/fifo.h"
#include "wlr.h"

extern "C" {
#include <andromedafx/render/effect.h>
#include <andromedafx/render/frame_stats.h>
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/interfaces/wlr_output.h>
#include <wlr/util/transform.h>
}

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cassert>
#include <cmath>
#include <limits>
#include <cstdlib>
#include <ctime>
#include <drm_fourcc.h>
#include <format>
#include <unistd.h>

#ifdef TRACY_ENABLE
#include <set>
#endif

namespace andromeda {

  namespace {
    constexpr Logger kLog("output");
    constexpr int kFrameRetryDelayMs = 16;
    // The login picture stays this long, and up to 10 s in all while the desktop shows nothing yet.
    constexpr int kHeldFrameMs = 3000;
    constexpr int kHeldFrameLookMs = 100;
    constexpr int kHeldFrameLooks = 70;
    // A nonblocking flip can fail with EBUSY while the kernel still finishes the previous commit on a plane
    // ("busy with a previous commit"); it clears within about a millisecond. The frame retries on a 1 ms timer, so the
    // main thread never sleeps; after kBusyCommitRetries in a row it falls back to the 16 ms retry.
    constexpr int kBusyCommitRetries = 3;
    constexpr int kBusyRetryDelayMs = 1;
    // wlroots paces frame callbacks and picks buffer scale from every output a surface overlaps, so an off-layout
    // output that keeps drawing (a mirror) must sit where no surface can reach it.
    constexpr int kOffLayoutOrigin = -(1 << 24);

    std::string_view directScanoutReason(wlr_scene_direct_scanout_status status) {
      switch (status) {
      case WLR_SCENE_DIRECT_SCANOUT_ACTIVE:
        return "";
      case WLR_SCENE_DIRECT_SCANOUT_DISABLED:
        return "disabled";
      case WLR_SCENE_DIRECT_SCANOUT_NO_CANDIDATE:
        return "no_candidate";
      case WLR_SCENE_DIRECT_SCANOUT_COMPOSITED:
        return "composited";
      case WLR_SCENE_DIRECT_SCANOUT_EFFECTS:
        return "effects";
      case WLR_SCENE_DIRECT_SCANOUT_COLOR:
        return "color_conversion";
      case WLR_SCENE_DIRECT_SCANOUT_CAPTURE:
        return "capture";
      case WLR_SCENE_DIRECT_SCANOUT_CROPPED:
        return "cropped";
      case WLR_SCENE_DIRECT_SCANOUT_TRANSFORM:
        return "transform";
      case WLR_SCENE_DIRECT_SCANOUT_MODESET:
        return "modeset";
      case WLR_SCENE_DIRECT_SCANOUT_RENDER_LOCKED:
        return "render_locked";
      case WLR_SCENE_DIRECT_SCANOUT_SOFTWARE_CURSOR:
        return "software_cursor";
      case WLR_SCENE_DIRECT_SCANOUT_REJECTED:
        return "rejected";
      case WLR_SCENE_DIRECT_SCANOUT_DEBUG_DAMAGE:
        return "debug_damage";
      case WLR_SCENE_DIRECT_SCANOUT_OVERLAY:
        return "overlay";
      }
      return "unknown";
    }

    struct OutputFrameScope {
      explicit OutputFrameScope(AnimationLoop& owner) : animation(owner) { animation.beginOutputFrame(); }
      ~OutputFrameScope() { animation.endOutputFrame(); }
      AnimationLoop& animation;
    };

    wlr_box
    pendingSceneBox(const wlr_output& output, const wlr_output_state& state, const wlr_scene_output& sceneOutput) {
      int width = output.width;
      int height = output.height;
      if ((state.committed & WLR_OUTPUT_STATE_MODE) != 0) {
        if (state.mode_type == WLR_OUTPUT_STATE_MODE_FIXED && state.mode != nullptr) {
          width = state.mode->width;
          height = state.mode->height;
        } else if (state.mode_type == WLR_OUTPUT_STATE_MODE_CUSTOM) {
          width = state.custom_mode.width;
          height = state.custom_mode.height;
        }
      }

      const wl_output_transform transform =
          (state.committed & WLR_OUTPUT_STATE_TRANSFORM) != 0 ? state.transform : output.transform;
      wlr_output_transform_coords(transform, &width, &height);
      const float scale = (state.committed & WLR_OUTPUT_STATE_SCALE) != 0 ? state.scale : output.scale;
      if (scale > 0.0F) {
        width = static_cast<int>(std::ceil(static_cast<double>(width) / scale));
        height = static_cast<int>(std::ceil(static_cast<double>(height) / scale));
      }
      return {.x = sceneOutput.x, .y = sceneOutput.y, .width = width, .height = height};
    }

    // Only DRM takes a mode from its list; headless and X11 assert on one, and their list holds only the modes the
    // harness IPC `output-test-modes` added.
    void stageListedMode(wlr_output_state& state, wlr_output& output, wlr_output_mode* mode) {
      if (wlr_output_is_drm(&output)) {
        wlr_output_state_set_mode(&state, mode);
      } else {
        wlr_output_state_set_custom_mode(&state, mode->width, mode->height, mode->refresh);
      }
    }

    // Staging any mode, even the live one, makes wlroots request ALLOW_MODESET, which makes the display resync.
    wlr_output_mode* keepLiveModeOrStage(wlr_output_state& state, wlr_output& output, wlr_output_mode* mode) {
      if (!liveModeMatches(output, mode)) {
        stageListedMode(state, output, mode);
        return nullptr;
      }
      kLog.info("output '{}': keeping live mode {}x{}@{}mHz", output.name, mode->width, mode->height, mode->refresh);
      return mode;
    }

#ifdef TRACY_ENABLE
    // Tracy keeps a plot's name pointer and reads it while a capture runs, so
    // the per-output names live for the rest of the process.
    const char* tracyPlotName(std::string name) {
      static std::set<std::string> names;
      return names.insert(std::move(name)).first->c_str();
    }
#endif

    // Greeter outputs have no user config: 160 DPI per 1.0 scale, in 0.25 steps, from 1 to 3.
    [[nodiscard]] float greeterScale(const wlr_output& output, const wlr_output_mode* mode) {
      const int width = mode != nullptr ? mode->width : output.width;
      if (output.phys_width <= 0 || width <= 0) {
        return 1.0F;
      }
      const double dpi = width * 25.4 / output.phys_width;
      return static_cast<float>(std::clamp(std::round(dpi / 160.0 * 4.0) / 4.0, 1.0, 3.0));
    }

  } // namespace

  OutputIdentity Output::identity() const {
    const auto text = [](const char* value) { return value != nullptr ? std::string_view(value) : std::string_view(); };
    return m_output != nullptr
        ? OutputIdentity{
              .connector = text(m_output->name),
              .make = text(m_output->make),
              .model = text(m_output->model),
              .serial = text(m_output->serial),
          }
        : OutputIdentity{};
  }

  Output::Output(const ModelContext& model, wlr_output* output)
      : m_model(model), m_output(output), m_defaultScale(output->scale),
        m_hdrStaticMetadata(hdrStaticMetadataForOutput(output)) {
    m_output->data = this;
    m_content = m_model.ports.outputPolicy->createOutputContent(*this);
    wlr_output_init_render(m_output, m_model.device.allocator(), m_model.device.renderer());
    // Create the scene output before the initial configuration so startup and
    // resume modesets carry rendered content instead of wlroots' empty buffer.
    m_sceneOutput = wlr_scene_output_create(m_model.layers.scene(), m_output);
    if (m_sceneOutput == nullptr) {
      kLog.error("output '{}': failed to create scene output", m_output->name);
      std::abort();
    }
    m_freeze = std::make_unique<ScreenFreeze>(m_model, *this, *this);
    m_sceneOutput->request_tick = [](wlr_output* output) {
      if (auto* owner = static_cast<Output*>(output->data)) {
        owner->requestTick();
      }
    };
    m_foreignPlanes = foreignPlanes(m_output);
    if (wlr_output_is_drm(m_output)) {
      kLog.info("output '{}': {} planes left by the previous master", m_output->name, m_foreignPlanes.size());
      m_awaitingFirstFrame = true;
      scanout_keeper::expectFirstFrame();
    }
    // Before the first commit: the greeter's frame is still on the CRTC and stays on screen through the modeset.
    if (HeldFrame::loginHandoff() && m_model.ports.outputPolicy->awaitingFirstPicture()) {
      m_heldFrame = HeldFrame::capture(m_output, m_model.layers.heldFrame(), m_loginPointer);
    }
    if (m_heldFrame != nullptr) {
      m_heldFramePhase = HeldFramePhase::Holding;
      m_heldFrameTimer = wl_event_loop_add_timer(wl_display_get_event_loop(m_model.device.display()), onHeldFrameTimer, this);
      wl_event_source_timer_update(m_heldFrameTimer, kHeldFrameMs);
    }
    applyDirectScanoutConfig();
    applyColorProfileConfig();

    m_frame.connect(&m_output->events.frame, this, onFrame);

    m_requestState.connect(&m_output->events.request_state, this, onRequestState);

    m_present.connect(&m_output->events.present, this, onPresent);
    m_committed.connect(&m_output->events.commit, this, onCommitted);

    m_destroy.connect(&m_output->events.destroy, this, onDestroy);

    m_frameRetryTimer =
        wl_event_loop_add_timer(wl_display_get_event_loop(m_model.device.display()), onFrameRetryTimer, this);
        wl_display_get_event_loop(m_model.device.display()),
    m_backdropTimer = wl_event_loop_add_timer(wl_display_get_event_loop(m_model.device.display()), onBackdropTimer, this);
    m_directScanoutTimer =
        wl_event_loop_add_timer(wl_display_get_event_loop(m_model.device.display()), onDirectScanoutTimer, this);
    m_settleTimer = wl_event_loop_add_timer(wl_display_get_event_loop(m_model.device.display()), onSettleTimer, this);

    applyCursorConfig();
    m_createdMode = m_model.ports.outputPolicy->pendingOutputMode();
    m_desktopEnabled = m_model.ports.outputPolicy->initialOutputEnabled(*this);
    // Do not advertise a logical output whose initial backend enable failed.
    // Keeping it disabled lets a later output-enable action retry the commit.
    m_unlit = applyConfiguredState({.desktopEnabled = false, .dpmsOff = m_dpmsOff}) == CommitResult::Failed;
    updateSceneSdrWhite();
    if (desktopEnabled()) {
      wlr_output_layout_output* layoutOutput = addToLayout();
      wlr_scene_output_layout_add_output(m_model.layers.sceneLayout(), layoutOutput, m_sceneOutput);
    }
    if (m_heldFrame != nullptr) {
      wlr_box box{};
      wlr_output_layout_get_box(m_model.ports.screens->layout(), m_output, &box);
      if (!desktopEnabled() || wlr_box_empty(&box) || !heldFrameFits(nullptr)) {
        dropHeldFrame();
      } else {
        // The layout box has the committed scale; the first configured commit may still be in flight.
        placeHeldFrame(m_configuredSubmit.has_value() ? &m_configuredSubmit->state : nullptr);
      }
    }
    m_model.effectSlots.resolveOutput(*this);
    applyOutputEffects();

    for (uint32_t layer = 0; layer < kLayerCount; ++layer) {
      m_layerTrees[layer] = wlr_scene_tree_create(m_model.layers.shellLayer(layer));
      // A desktop or wallpaper menu must draw above windows and the dock.
      m_layerPopupTrees[layer] = wlr_scene_tree_create(
          layer < ZWLR_LAYER_SHELL_V1_LAYER_TOP ? m_model.layers.desktopPopups() : m_model.layers.shellLayer(layer)
      );
    }
    m_desktopCoverTree = wlr_scene_tree_create(m_model.layers.desktopCover());
    m_viewRoot = wlr_scene_tree_create(m_model.layers.windows());
    m_fullscreenRoot = wlr_scene_tree_create(m_model.layers.fullscreen());
    m_pinnedRoot = wlr_scene_tree_create(m_model.layers.pinned());
    arrangeLayers();
    m_content->openWorkspaces();
  }

  bool Output::configuredEnabled() const {
    if (m_mirrorSource != nullptr) {
      return false;
    }
    const OutputRule* rule = findOutputRule(config(), identity());
    return rule != nullptr ? rule->enabled : outputCanAutoEnable(m_output);
  }

  void Output::scheduleEffectFrame() {
    if (m_handlingFrame) {
      return; // handleFrame arms the next effect frame after its tick
    }
    m_effectFrameDue = true;
    wlr_output_schedule_frame(m_output);
  }

  void Output::scheduleAudioFrame() {
    if (m_model.session.locked() || !outputFrameAllowed(m_model.session.stopping(), m_model.device.session())) {
      m_effectAudio = {};
      wlr_scene_output_set_effect_audio(m_sceneOutput, m_effectAudio.data());
      return;
    }
    if (!wlr_scene_output_audio_active(m_sceneOutput)) {
      return;
    }
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    armEffectFrame(static_cast<uint64_t>(now.tv_sec) * 1000 + static_cast<uint64_t>(now.tv_nsec) / 1'000'000);
  }

  bool Output::audioPending() const {
    return m_effectAudio != m_model.effects.audio() && wlr_scene_output_audio_active(m_sceneOutput);
  }

  void Output::applyOutputEffects() {
    EffectRegistry& registry = m_model.effects;
    const Effects& settings = config().effects;
    // Nothing configured: touch nothing (no addon, no scene calls). The registry's counts are zero too; a bound
    // screen or cursor slot keeps a ledger instance, so it is still detached below.
    if (settings.presets.empty() && !registry.active() && !registry.persistentReferenced()) {
      return;
    }
    wlr_scene_output_set_effect_capture_policy(m_sceneOutput, settings.inCapture);
    const std::string_view screenName = m_screenEffectSlot.effectiveName();
    const std::string_view cursorName = m_model.effectSlots.cursorSlot().effectiveName();
    const bool suspended = registry.ledger().suspended();
    fx_effect_shader* screen = suspended ? nullptr : registry.preset(screenName, EffectKind::Screen);
    const EffectPreset* screenPreset = screen != nullptr ? registry.presetConfig(screenName) : nullptr;
    fx_effect_shader* cursor = suspended ? nullptr : registry.preset(cursorName, EffectKind::Cursor);
    const EffectPreset* cursorPreset = cursor != nullptr ? registry.presetConfig(cursorName) : nullptr;
    bool advancing = true;
#ifdef ANDROMEDA_TEST_IPC
    advancing = !m_model.animation.frozen();
#endif
    wlr_scene_output_set_effect_time(m_sceneOutput, m_model.animation.clockMsec());
    m_outputEffectsTimed = false;
    // Register demand after the cursor program and motion history have been updated.
    const auto bind = [&](const void* owner, fx_effect_shader* shader, bool visible) {
      const bool motion = fx_effect_shader_reads(shader, "andromeda_pointer_history")
          || fx_effect_shader_reads(shader, "andromeda_pointer_path");
      const bool readsTime = fx_effect_shader_reads(shader, "andromeda_time")
          || (motion && wlr_scene_output_cursor_motion_active(m_sceneOutput));
      m_outputEffectsTimed = m_outputEffectsTimed || (readsTime && visible);
      registry.updateInstance(
          owner, {.output = this, .visible = visible, .readsTime = readsTime, .advancing = advancing}
      );
    };
    if (screenPreset != nullptr) {
      fx_animation_parameters parameters{};
      registry.fillTimeUniforms(parameters, m_effectSeconds, *screenPreset, screen);
      bind(this, screen, m_output->enabled);
      wlr_scene_output_set_screen_effect(m_sceneOutput, screen, &parameters);
    } else {
      wlr_scene_output_set_screen_effect(m_sceneOutput, nullptr, nullptr);
      registry.removeInstance(this);
    }
    const PointerPort& pointer = *m_model.ports.pointer;
    if (const auto position = pointer.position(); cursorPreset != nullptr && position) {
      const auto [lx, ly] = *position;
      const bool here = m_model.ports.screens->at(lx, ly) == this;
      fx_animation_parameters parameters{};
      registry.fillTimeUniforms(parameters, m_effectSeconds, *cursorPreset, cursor);
      wlr_scene_output_set_cursor_effect(m_sceneOutput, cursor, &parameters, cursorPreset->radius);
      // A newly set cursor program draws nothing until the pointer is pushed after it.
      wlr_scene_output_set_effect_time(m_sceneOutput, m_model.animation.clockMsec());
      wlr_scene_output_set_effect_pointer(m_sceneOutput, lx, ly, pointer.visible());
      bind(&m_cursorEffectOwner, cursor, m_output->enabled && here && pointer.visible());
    } else {
      wlr_scene_output_set_cursor_effect(m_sceneOutput, nullptr, nullptr, 0);
      registry.removeInstance(&m_cursorEffectOwner);
    }
  }

  void Output::scheduleEffectCaptureRelease() {
    if (m_effectCaptureBuilt && outputFrameAllowed(m_model.session.stopping(), m_model.device.session())) {
      wlr_output_schedule_frame(m_output);
    }
  }

  int Output::externalRenderLocks() const { return m_output->attach_render_locks - (m_animationRenderLocked ? 1 : 0); }

  int Output::captureRenderLocks(int externalLocks) const {
    if (wlr_export_dmabuf_manager_v1* manager = m_model.protocols.exportDmabuf) {
      wlr_export_dmabuf_frame_v1* frame;
      wl_list_for_each(frame, &manager->frames, link) {
        if (frame->output == m_output) {
          --externalLocks;
        }
      }
    }
    return externalLocks;
  }

  bool Output::effectCapturePending(int captureLocks) const {
    // Keyed on configuration, not instances: a close snapshot keeps its window slots after its instances leave.
    return captureLocks > 0 && !config().effects.inCapture && m_model.effects.inPlaceReferenced();
  }

  unsigned Output::effectEligible() const { return m_model.effects.ledger().eligible(this); }

  wlr_box Output::layoutBox() const {
    wlr_box box{.x = m_arrangedLayoutX, .y = m_arrangedLayoutY, .width = 0, .height = 0};
    wlr_output_effective_resolution(m_output, &box.width, &box.height);
    if (const wlr_output_layout_output* layoutOutput =
            wlr_output_layout_get(m_model.ports.screens->layout(), m_output)) {
      box.x = layoutOutput->x;
      box.y = layoutOutput->y;
    }
    return box;
  }

  bool Output::overlaps(const wlr_box& box) const {
    const wlr_box screen = layoutBox();
    wlr_box shown{};
    return wlr_box_intersection(&shown, &box, &screen);
  }

  wlr_box Output::usableArea() const {
    wlr_box area = m_localUsableArea;
    const wlr_box box = layoutBox();
    area.x += box.x;
    area.y += box.y;
    return area;
  }

  wlr_box Output::tilingArea() const {
    wlr_box area = m_localTilingArea;
    const wlr_box box = layoutBox();
    area.x += box.x;
    area.y += box.y;
    return area;
  }

  wlr_box Output::floatingArea() const {
    wlr_box area = tilingArea();
    area.height += m_keyboardZone;
    return area;
  }

  KeyboardRoom Output::keyboardRoom() const {
    if (m_localKeyboard.empty()) {
      return {};
    }
    wlr_box taken = m_localKeyboard.taken();
    const wlr_box box = layoutBox();
    taken.x += box.x;
    taken.y += box.y;
    return KeyboardRoom(taken);
  }

  HdrMode Output::hdrMode() const {
    const OutputRule* rule = findOutputRule(config(), identity());
    return rule != nullptr ? rule->hdr : HdrMode::Off;
  }

  bool Output::hdrRequested() const {
    if (const std::optional<FocusedWindow> focused = m_content->focused(); focused && focused->hdr) {
      return hdrEnabled(*focused->hdr, focused->hdrFullscreen, focused->autoHdr);
    }
    const HdrMode mode = hdrMode();
    return hdrEnabled(mode, m_fullscreenHdrRequested, m_content->autoHdrHeld());
  }

  bool Output::hdrActive() const { return m_output->image_description != nullptr; }

  bool Output::automaticHdrAvailable() const {
    if (!m_output->enabled || !m_desktopEnabled || !m_hdrAvailable) {
      return false;
    }
    HdrMode mode = hdrMode();
    if (const std::optional<FocusedWindow> focused = m_content->focused()) {
      mode = focused->hdr.value_or(mode);
    }
    return mode == HdrMode::Auto;
  }

  void Output::updateHdrAvailability(bool activationRejected) {
    m_hdrAvailable = false;
    if (!m_output->enabled
        || !m_desktopEnabled
        || (m_output->supported_transfer_functions & WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ) == 0
        || (m_output->supported_primaries & WLR_COLOR_NAMED_PRIMARIES_BT2020) == 0
        || !m_model.device.renderer()->features.output_color_transform) {
      return;
    }
    if (hdrActive()) {
      m_hdrAvailable = true;
      return;
    }
    // A successful SDR fallback after a rejected HDR request is not evidence
    // that HDR became available. A later configuration retry can probe again.
    if (activationRejected) {
      return;
    }
    const wlr_drm_format_set* formats = wlr_output_get_primary_formats(m_output, m_model.device.allocator()->buffer_caps);
    wlr_output_state state{};
    wlr_output_state_init(&state);
    state.allow_reconfiguration = true;
    wlr_output_state_set_color_transform(&state, nullptr);
    const auto description = makeHdrOutputDescription(m_output->default_primaries, m_hdrStaticMetadata);
    if (wlr_output_state_set_image_description(&state, &description)) {
      m_hdrAvailable = selectHdrRenderFormat(m_output->render_format, [&](uint32_t format) {
                         if (formats != nullptr && wlr_drm_format_set_get(formats, format) == nullptr) {
                           return false;
                         }
                         wlr_output_state_set_render_format(&state, format);
                         if (wlr_output_test_state(m_output, &state)) {
                           return true;
                         }
                         // The real activation path can drop VRR when HDR needs it disabled.
                         if (m_output->adaptive_sync_supported
                             && m_output->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED) {
                           wlr_output_state_set_adaptive_sync_enabled(&state, false);
                           return wlr_output_test_state(m_output, &state);
                         }
                         return false;
                       }).has_value();
    }
    wlr_output_state_finish(&state);
    if (m_hdrAvailable && hdrRequested()) {
      // A mode change can make a previously rejected request usable. Retry at
      // the frame boundary instead of treating its old SDR fallback as final.
      m_hdrTransition.recordCommit(true, false, true);
      scheduleFullFrame();
    }
  }

  bool Output::bitDepthActive() const {
    return deriveTenBitSdrActive(m_output->enabled, hdrActive(), m_output->render_format);
  }

  float Output::configuredSdrWhite() const {
    const OutputRule* rule = findOutputRule(config(), identity());
    return rule != nullptr ? rule->sdrWhite : 203.0F;
  }

  float Output::sdrWhite() const { return m_runtimeSdrWhite.value_or(configuredSdrWhite()); }

  SdrTransfer Output::configuredSdrTransfer() const {
    const OutputRule* rule = findOutputRule(config(), identity());
    return rule != nullptr ? rule->sdrTransfer : SdrTransfer::Gamma22;
  }

  void Output::setRuntimeSdrWhite(float nits) {
    if (m_runtimeSdrWhite && *m_runtimeSdrWhite == nits) {
      return;
    }
    m_runtimeSdrWhite = nits;
    kLog.info("output '{}': live SDR white {} cd/m2", m_output->name, nits);
    updateSceneSdrWhite();
    m_model.ports.color->updatePreferredDescriptions();
    wlr_output_schedule_frame(m_output);
  }

  int Output::configuredBitDepth() const {
    const OutputRule* rule = findOutputRule(config(), identity());
    return rule != nullptr ? rule->bitDepth : 8;
  }

  bool Output::configuredDirectScanoutEnabled() const {
    const OutputRule* rule = findOutputRule(config(), identity());
    return rule == nullptr || rule->directScanout;
  }

  bool Output::configuredTearingAllowed() const {
    const OutputRule* rule = findOutputRule(config(), identity());
    return rule != nullptr && rule->allowTearing;
  }

  bool Output::configuredCyclicWorkspaces() const {
    const OutputRule* rule = findOutputRule(config(), identity());
    return rule != nullptr && rule->cyclicWorkspaces;
  }

  bool Output::tearingEligible(View* view) const {
    const TearingWindow window = m_content->tearing();
    return view != nullptr && window.view == view && tearingAllowed(window);
  }

  bool Output::tearingAllowed(const TearingWindow& window) const {
    return window.view != nullptr && tearingEnabled(configuredTearingAllowed(), window.rule, window.asyncHint);
  }

  bool Output::tearingRequested() const { return tearingAllowed(m_content->tearing()); }

  std::optional<bool> Output::lastPresentationVsync() const {
    if (!m_lastPresentationFlags || *m_lastPresentationFlags == 0) {
      return std::nullopt;
    }
    return (*m_lastPresentationFlags & WLR_OUTPUT_PRESENT_VSYNC) != 0;
  }

  void Output::resetTearingState() {
    m_tearingFallbackReason.clear();
    m_tearingRecovery.reset();
    wlr_output_schedule_frame(m_output);
  }

  bool Output::applyColorProfileConfig() {
    const OutputRule* rule = findOutputRule(config(), identity());
    const std::string_view setting = rule != nullptr ? std::string_view(rule->colorProfile) : std::string_view();
    if (setting == m_colorProfile.setting && profileFile(setting) == m_colorProfile.file) {
      return false;
    }
    m_colorProfile = loadColorProfile(setting, m_output->default_primaries);
    if (!m_colorProfile.error.empty()) {
      kLog.warn("output '{}': no color profile: {}", m_output->name, m_colorProfile.error);
    } else if (!setting.empty()) {
      kLog.info("output '{}': color profile {}", m_output->name, m_colorProfile.name.empty() ? setting : m_colorProfile.name);
    }
    wlr_scene_output_damage_all(m_sceneOutput);
    m_mirrorDirty = true;
    wlr_output_schedule_frame(m_output);
    return true;
  }

  std::optional<std::array<uint8_t, 3>> Output::displayPixelForTest(int x, int y) const {
    std::array<uint8_t, 3> rgb{};
    if (m_lastFrame == nullptr || x < 0 || y < 0 || x >= m_lastFrame->width || y >= m_lastFrame->height
        || !fx_renderer_context_home(m_model.device.renderer())
        || !fx_renderer_read_display_pixel_for_test(m_model.device.renderer(), m_lastFrame, x, y, rgb.data())) {
      return std::nullopt;
    }
    return rgb;
  }

  bool Output::describesColors() const { return usablePrimaries(m_output->default_primaries); }

  wlr_color_transform* Output::displayTransform(bool hdr) const { return hdr ? nullptr : m_colorProfile.transform.get(); }

  bool Output::frameRead() const {
    return m_zoom.magnifies() || m_mirrorTargets > 0
        || (m_freeze != nullptr && freezeReadsFrame(m_freeze->phase()));
  }

  void Output::applyDirectScanoutConfig() {
    wlr_scene_output_set_direct_scanout_enabled(m_sceneOutput, !frameRead() && configuredDirectScanoutEnabled());
    const OutputRule* rule = findOutputRule(config(), identity());
    wlr_scene_output_set_overlay_planes_enabled(m_sceneOutput, rule == nullptr || rule->overlayPlanes);
  }

  void Output::setHdrFallbackReason(std::string_view reason) {
    if (m_hdrFallbackReason == reason) {
      return;
    }
    m_hdrFallbackReason = reason;
    if (!reason.empty()) {
      kLog.warn("output '{}': HDR unavailable: {}", m_output->name, reason);
    }
  }

  void Output::setBitDepthFallbackReason(std::string_view reason) {
    if (m_bitDepthFallbackReason == reason) {
      return;
    }
    m_bitDepthFallbackReason = reason;
    if (!reason.empty()) {
      kLog.warn("output '{}': 10-bit SDR unavailable: {}", m_output->name, reason);
    }
  }

  void Output::updateSceneSdrWhite() {
    if (m_sceneOutput == nullptr) {
      return;
    }
    const float level = hdrActive() ? sdrWhite() : 0.0F;
    wlr_scene_output_set_sdr_white_level(m_sceneOutput, level);
    updateSceneHdrWhitePoint(wlr_gamma_control_manager_v1_get_control(m_model.protocols.gamma, m_output));
  }

  void Output::updateSceneHdrWhitePoint(wlr_gamma_control_v1* control) {
    if (m_sceneOutput == nullptr) {
      return;
    }
    const auto white = hdrWhitePointFromGamma(
        control != nullptr ? control->table : nullptr, control != nullptr ? control->ramp_size : 0
    );
    wlr_scene_output_set_hdr_white_point(m_sceneOutput, white.data());
  }

  wlr_scene_rect* Output::createConfiguredFrameMask(const wlr_output_state& state) const {
    const wlr_box box = pendingSceneBox(*m_output, state, *m_sceneOutput);
    if (box.width <= 0 || box.height <= 0) {
      kLog.error("output '{}': configured frame has no secure logical extent", m_output->name);
      return nullptr;
    }
    auto color = config().colors.backdrop;
    color[3] = 1.0F;
    wlr_scene_rect* mask = wlr_scene_rect_create(&m_model.layers.scene()->tree, box.width, box.height, color.data());
    if (mask == nullptr) {
      kLog.error("output '{}': failed to create secure mask for configured frame", m_output->name);
      return nullptr;
    }
    wlr_scene_node_set_position(&mask->node, box.x, box.y);
    wlr_scene_node_raise_to_top(&mask->node);
    return mask;
  }

  bool Output::configuredPowered() const {
    return m_mirrorSource != nullptr ? !m_lidDark && !m_sleepDark && !m_mirrorSource->dpmsOff()
                                     : desktopEnabled() && !dpmsOff();
  }

  CommitResult Output::applyConfiguredState(PowerState restore, bool stageGeometry, ConfiguredOrigin origin) {
    // wlroots fails a nonblocking commit while a page flip is pending, and the live-mode fallback would then force a
    // modeset (a black blink). An apply that keeps a lit output lit runs at the next frame event instead.
    const bool flipPending = m_output->enabled && m_output->frame_pending && configuredPowered();
    m_model.ports.outputPolicy->noteConfiguredRequest();
    std::optional<ConfiguredWait> wait;
    if (origin == ConfiguredOrigin::Request && m_handlingFrame) {
      // A request from inside the frame handler runs at the next frame event of this enabled output.
      wait = ConfiguredWait::Flip;
      wlr_output_schedule_frame(m_output);
    } else if (origin == ConfiguredOrigin::Request && !renderIdle()) {
      wait = ConfiguredWait::Render;
    } else if (flipPending) {
      wait = ConfiguredWait::Flip;
    }
    const std::optional<ConfiguredRun> run = m_configuredCommit.request(stageGeometry, restore, wait);
    if (!run.has_value()) {
      resumeConfiguredRun();
      return CommitResult::Pending;
    }
    return runConfiguredState(*run, origin);
  }

  const OutputMode* Output::requestedMode(const OutputRule* rule) const {
    if (m_createdMode.has_value()) {
      return &*m_createdMode;
    }
    return rule != nullptr && rule->mode ? &*rule->mode : nullptr;
  }

  bool Output::renderIdle() const {
    return m_frameState == FrameState::Idle && fx_renderer_context_home(m_model.device.renderer());
  }

  bool Output::configuredWorkPending() const {
    return m_configuredSubmit.has_value() || m_configuredCommit.pending();
  }

  bool Output::darkForSleep() const { return !configuredWorkPending() && (!m_output->enabled || m_sleepDark); }

  void Output::onConfiguredRenderReady(void* data, bool /*ok*/) { static_cast<Output*>(data)->resumeConfiguredRun(); }

  void Output::resumeConfiguredRun() {
    // A frame or configured state in flight calls this again when it completes.
    if (!m_configuredCommit.waitsForRender() || m_frameState != FrameState::Idle) {
      return;
    }
    if (!fx_renderer_context_home(m_model.device.renderer())) {
      // Its own kick, not a frame event: a disabled output gets none. The kick runs at once only when Home.
      fx_renderer_cancel_kick(m_model.device.renderer(), onConfiguredRenderReady, this);
      fx_renderer_kick(m_model.device.renderer(), onConfiguredRenderReady, this);
      return;
    }
    const std::optional<ConfiguredRun> run = m_configuredCommit.takeRenderReady();
    if (runConfiguredState(*run, ConfiguredOrigin::Request) == CommitResult::Applied) {
      m_model.ports.outputPolicy->updateOutputManagerConfig();
    }
  }

  CommitResult Output::runConfiguredState(const ConfiguredRun& run, ConfiguredOrigin origin) {
    // With libliftoff, wlroots silently rejects a commit whose visible cursor layer did not get a plane, which
    // happens on modesets (eDP-1, xe): the cursor is drawn in software until the next frame.
    wlr_output_lock_software_cursors(m_output, true);
    std::string_view failure;
    const std::optional<CommitOutcome> outcome = commitConfiguredState(run, origin, failure);
    if (!outcome.has_value()) {
      // The software cursors stay locked until completeConfiguredSubmit commits the state.
      return CommitResult::Submitted;
    }
    wlr_output_lock_software_cursors(m_output, false);
    return finishConfiguredRun(run, *outcome, failure);
  }

  CommitResult Output::finishConfiguredRun(const ConfiguredRun& run, CommitOutcome outcome, std::string_view failure) {
    // A disabled output never presents; the next compositor's release must not wait for it.
    if (m_awaitingFirstFrame && !m_output->enabled) {
      m_awaitingFirstFrame = false;
      scanout_keeper::firstFrameShown();
    }
    const ConfiguredFinish finished = m_configuredCommit.finish(run, outcome, powerState());
    if (finished.result == CommitResult::Pending) {
      armFrameRetry(kFrameRetryDelayMs);
    } else if (finished.restore.has_value()) {
      if (run.deferred) {
        kLog.error("output '{}': deferred configured state failed ({}); the panel keeps its power", m_output->name, failure);
      }
      m_desktopEnabled = finished.restore->desktopEnabled;
      m_dpmsOff = finished.restore->dpmsOff;
      // A display that refused to come up, at resume or as the lid opens, must not count as lit: no input would try it
      // again. It counts as switched off, which the next input ends.
      if (!m_output->enabled && configuredPowered() && !m_configuredCommit.pending()) {
        kLog.warn("output '{}': did not light up; the next input tries again", m_output->name);
        m_dpmsOff = true;
        m_unlit = true;
      }
    }
    // The lock focuses only active outputs: tell it once the commit settled the connector's enabled state.
    if (run.stageGeometry && finished.result != CommitResult::Pending) {
      m_model.ports.lock->handleOutputStateChanged(*this);
    }
    m_model.ports.events->configuredWorkEnded();
    m_model.ports.outputPolicy->noteOutputSettled();
    return finished.result;
  }

  std::optional<CommitOutcome>
  Output::commitConfiguredState(const ConfiguredRun& run, ConfiguredOrigin origin, std::string_view& failure) {
    const bool stageGeometry = run.stageGeometry;
    m_content->abandonReveal();
    const float previousScale = m_output->scale;
    const OutputRule* rule = findOutputRule(config(), identity());
    const auto sdrTransfer = configuredSdrTransfer() == SdrTransfer::Srgb ? WLR_COLOR_TRANSFER_FUNCTION_SRGB
                                                                          : WLR_COLOR_TRANSFER_FUNCTION_GAMMA22;
    if (!wlr_scene_output_set_sdr_transfer_function(m_sceneOutput, sdrTransfer)) {
      kLog.error("output '{}': failed to apply SDR transfer function", m_output->name);
      failure = "SDR transfer function rejected";
      return CommitOutcome::Failed;
    }
    const std::optional<double> configuredScale = rule != nullptr ? rule->scale : std::nullopt;
    const bool enabled = configuredPowered();
    wlr_output_state state{};
    wlr_output_state_init(&state);
    if (stageGeometry && outputEnableNeedsStaging(*m_output, enabled)) {
      wlr_output_state_set_enabled(&state, enabled);
    }

    const bool hdrWasActive =
        hdrActive() || m_model.ports.outputPolicy->connectorHdrState().mayHoldHdr(m_output->backend, m_output->name);
    const bool hdrRequested = this->hdrRequested();

    // Stage geometry.
    bool scaleStaged = false;
    const OutputMode* configuredModeSpec = nullptr;
    wlr_output_mode* stagedMode = nullptr;
    wlr_output_mode* keptLiveMode = nullptr;
    if (enabled && stageGeometry) {
      if (const OutputMode* requested = requestedMode(rule)) {
        if (wlr_output_is_wl(m_output)) {
          kLog.info("output '{}': mode is ignored in nested sessions", m_output->name);
        } else {
          configuredModeSpec = requested;
          stagedMode = selectOutputMode(m_output, *requested);
          if (stagedMode != nullptr) {
            keptLiveMode = keepLiveModeOrStage(state, *m_output, stagedMode);
          } else {
            wlr_output_state_set_custom_mode(&state, requested->width, requested->height, requested->refreshMHz);
          }
        }
      } else if (!wlr_output_is_wl(m_output)) {
        stagedMode = fastestPreferredMode(m_output, static_cast<int>(qos::registry().refreshCap * 1000));
        if (stagedMode != nullptr) {
          keptLiveMode = keepLiveModeOrStage(state, *m_output, stagedMode);
        }
      }

      if (configuredScale) {
        wlr_output_state_set_scale(&state, static_cast<float>(*configuredScale));
        scaleStaged = true;
      } else if (greeterMode()) {
        wlr_output_state_set_scale(&state, greeterScale(*m_output, stagedMode));
        scaleStaged = true;
      } else if (m_appliedConfiguredScale) {
        wlr_output_state_set_scale(&state, m_defaultScale);
        scaleStaged = true;
      }
      if (rule != nullptr && rule->transform) {
        const auto chosen = static_cast<wl_output_transform>(*rule->transform);
        if (m_turn) {
          m_chosenTransform = chosen;
        }
        wlr_output_state_set_transform(&state, m_turn.value_or(chosen));
      }
    }

    // VRR variants. Try with VRR first (if requested and supported), then without.
    const bool vrrRequested = enabled && configuredVrrEnabled();
    const bool vrrSupported = m_output->adaptive_sync_supported;
    if (vrrRequested && !vrrSupported) {
      kLog.warn("output '{}': VRR requested but adaptive sync is not supported", m_output->name);
    }

    const bool tryVrrOn = vrrRequested && vrrSupported;

    // HDR pre-flight.
    std::string_view earlyHdrFail;
    bool imageDescAvailable = false;
    wlr_output_image_description hdrDescription{};
    if (enabled && hdrRequested) {
      if ((m_output->supported_transfer_functions & WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ) == 0) {
        earlyHdrFail = "display does not advertise PQ";
      } else if ((m_output->supported_primaries & WLR_COLOR_NAMED_PRIMARIES_BT2020) == 0) {
        earlyHdrFail = "display does not advertise BT.2020 primaries";
      } else if (!m_model.device.renderer()->features.output_color_transform) {
        earlyHdrFail = "renderer lacks FP16 output transform";
      } else {
        hdrDescription = makeHdrOutputDescription(m_output->default_primaries, m_hdrStaticMetadata);

        if (!wlr_output_state_set_image_description(&state, &hdrDescription)) {
          earlyHdrFail = "failed to stage HDR image description";
        } else {
          imageDescAvailable = true;
        }
      }
    }

    const wlr_drm_format_set* primaryFormats =
        enabled ? wlr_output_get_primary_formats(m_output, m_model.device.allocator()->buffer_caps) : nullptr;
    const int bitDepth = configuredBitDepth();

    const auto tenBitFormatName = [](uint32_t fmt) { return fmt == DRM_FORMAT_XRGB2101010 ? "XR30" : "XB30"; };

    const auto isPrimaryFormat = [&](uint32_t fmt) {
      return primaryFormats == nullptr || wlr_drm_format_set_get(primaryFormats, fmt) != nullptr;
    };
    const auto stageVrr = [&](bool vrr) {
      if (vrrSupported) {
        wlr_output_state_set_adaptive_sync_enabled(&state, vrr);
      }
    };
    const GammaTransitionOps gammaOps{
        .clear = [&] { wlr_output_state_set_color_transform(&state, nullptr); },
        .apply =
            [&] {
              wlr_gamma_control_v1* control =
                  wlr_gamma_control_manager_v1_get_control(m_model.protocols.gamma, m_output);
              if (wlr_gamma_control_v1_apply(control, &state)) {
                return true;
              }
              if (control != nullptr) {
                wlr_gamma_control_v1_send_failed_and_destroy(control);
              }
              return false;
            },
    };

    // wlroots writes max bpc only in commits that allow a modeset, and the kernel may require one to change
    // colorspace or to switch HDR on or off. A staged mode or enable needs one too, and so may an image-description or
    // max-bpc change on a configured-state commit that keeps the geometry.
    const auto modesetFor = [&](uint32_t fmt, bool hdr) {
      return !stageGeometry || (state.committed & (WLR_OUTPUT_STATE_MODE | WLR_OUTPUT_STATE_ENABLED)) != 0
          || colorChangeNeedsModeset(*m_output, fmt, hdr);
    };

    const auto stageHdr = [&](uint32_t fmt, bool vrr, ModesetPolicy policy) -> StageResult {
      if (!isPrimaryFormat(fmt)) {
        return StageResult::Unsupported;
      }
      if (policy == ModesetPolicy::Forbidden && colorChangeNeedsModeset(*m_output, fmt, true)) {
        return StageResult::NeedsModeset;
      }
      stageVrr(vrr);
      (void)stageGammaForOutputMode(GammaOutputMode::Hdr, gammaOps);
      wlr_output_state_set_image_description(&state, &hdrDescription);
      wlr_output_state_set_render_format(&state, fmt);
      state.allow_reconfiguration = policy == ModesetPolicy::Allowed && modesetFor(fmt, true);
      return StageResult::Staged;
    };

    const auto stageSdr = [&](uint32_t fmt, bool vrr, ModesetPolicy policy) -> StageResult {
      if (fmt != DRM_FORMAT_XRGB8888 && !isPrimaryFormat(fmt)) {
        return StageResult::Unsupported;
      }
      if (policy == ModesetPolicy::Forbidden && colorChangeNeedsModeset(*m_output, fmt, false)) {
        return StageResult::NeedsModeset;
      }
      stageVrr(vrr);
      (void)stageGammaForOutputMode(GammaOutputMode::Sdr, gammaOps);
      wlr_output_state_set_render_format(&state, fmt);
      state.allow_reconfiguration = policy == ModesetPolicy::Allowed && modesetFor(fmt, false);
      return StageResult::Staged;
    };

    // Run the format sequence, retrying with the preferred mode on failure.
    bool anyCommitted = false;
    bool usedModeFallback = false;
    std::string_view pendingHdrFail = earlyHdrFail;
    std::string_view pendingSdr10Fail;
    bool hdrRejected = !earlyHdrFail.empty();

    if (enabled) {
      const std::string automaticMode = configuredModeSpec == nullptr && stagedMode != nullptr
          ? std::format("{}x{}@{}mHz", stagedMode->width, stagedMode->height, stagedMode->refresh)
          : std::string();
      // The no-modeset pass keeps the live colour state, so it must not skip an HDR or 10-bit request that no commit
      // has tried yet.
      const bool colorRequestSettled = !m_hdrTransition.pending(enabled, hdrRequested)
          && (bitDepth != 10 || hdrWasActive || bitDepthActive() || !m_bitDepthFallbackReason.empty());
      const FormatSequenceParams seqParams{
          .hdrRequested = hdrRequested,
          .imageDescAvailable = imageDescAvailable,
          .hdrWasActive = hdrWasActive,
          .currentRenderFormat = m_output->render_format,
          .bitDepth = bitDepth,
          .tryVrrOn = tryVrrOn,
          .configuredModeSpec = stageGeometry ? configuredModeSpec : nullptr,
          .automaticMode = stageGeometry ? std::string_view(automaticMode) : std::string_view{},
          .preferredMode = stageGeometry ? preferredFallbackMode(m_output, stagedMode) : nullptr,
          .keptLiveMode = keptLiveMode,
          .refreshOnlyChange = stageGeometry && colorRequestSettled && refreshOnlyChange(*m_output, stagedMode),
          .modeFallbackAlreadyWarned = m_modeFallbackWarned,
          .vrrDroppedTier = m_vrrDroppedTier,
          .earlyHdrFail = earlyHdrFail,
      };

      // Candidates are only tested: a KMS test renders nothing the main thread waits for, and the chosen state is
      // built and committed once, after the render thread ran its draw.
      const auto testStaged = [&] {
        // A kept live mode leaves wlroots nothing to change, so it skips the KMS test unless a buffer is sent.
        if (keptLiveMode != nullptr && !wlr_output_configure_primary_swapchain(m_output, &state, &m_output->swapchain)) {
          return false;
        }
        return wlr_output_test_state(m_output, &state);
      };

      const FormatSequenceOps seqOps{
          .stageSdr = stageSdr,
          .stageHdr = stageHdr,
          .test = testStaged,
          .commit = [&] { return testStaged() ? FormatCommitResult::Committed : FormatCommitResult::Rejected; },
          .clearImageDescription = [&] { wlr_output_state_set_image_description(&state, nullptr); },
          .stageMode = [&](wlr_output_mode* mode) { stageListedMode(state, *m_output, mode); },
          .warnModeFallback =
              [&](std::string_view requested, const wlr_output_mode& fallback) {
                kLog.warn(
                    "output '{}': the {} mode could not be applied, using preferred mode "
                    "{}x{}@{}mHz",
                    m_output->name, requested, fallback.width, fallback.height, fallback.refresh
                );
              },
          .warnVrrDropped =
              [&](FormatTier tier) {
                switch (tier) {
                case FormatTier::Hdr:
                  kLog.warn("output '{}': HDR is incompatible with VRR, keeping VRR disabled", m_output->name);
                  break;
                case FormatTier::Sdr10:
                  kLog.warn("output '{}': 10-bit SDR is incompatible with VRR, keeping VRR disabled", m_output->name);
                  break;
                case FormatTier::Sdr8:
                  kLog.warn(
                      "output '{}': configured state commit failed with VRR enabled, keeping VRR disabled",
                      m_output->name
                  );
                  break;
                }
              },
      };

      // A modeset test draws an empty buffer: its submit waits for the kick like the build below.
      fx_renderer_defer_submits(m_model.device.renderer(), true);
      const FormatSequenceResult seq = runFormatSequence(seqParams, seqOps);
      fx_renderer_defer_submits(m_model.device.renderer(), false);
      anyCommitted = seq.committed;
      usedModeFallback = seq.usedModeFallback;
      if (seq.usedLiveModeRetry) {
        kLog.info(
            "output '{}': backend rejected keeping live mode {}x{}@{}mHz, retried with a modeset", m_output->name,
            keptLiveMode->width, keptLiveMode->height, keptLiveMode->refresh
        );
      }
      switch (seq.refreshPass) {
      case RefreshPass::NotRun:
      case RefreshPass::Busy:
        break;
      case RefreshPass::Committed:
        kLog.info("output '{}': changed the refresh without a modeset", m_output->name);
        break;
      case RefreshPass::Rejected:
        kLog.info(
            "output '{}': backend rejected the refresh change without a modeset, retried with one", m_output->name
        );
        break;
      case RefreshPass::NoLiveCandidate:
        kLog.info(
            "output '{}': the refresh change also changes the colour state, so it needs a modeset", m_output->name
        );
        break;
      }
      if (seq.modeFallbackWarnedNow) {
        m_modeFallbackWarned = true;
      }
      if (seq.committed) {
        m_vrrDroppedTier = seq.vrrDropped ? std::optional(seq.committedTier) : std::nullopt;
        if (seq.committedTier == FormatTier::Hdr) {
          kLog.info(
              "output '{}': selected HDR render format {}", m_output->name, tenBitFormatName(seq.committedFormat)
          );
        } else if (seq.committedTier == FormatTier::Sdr10) {
          kLog.info(
              "output '{}': selected 10-bit SDR render format {}", m_output->name, tenBitFormatName(seq.committedFormat)
          );
        }
      }
      // The no-modeset pass skipped the tiers above the live colour state, which an earlier commit already rejected.
      const bool colorKept = seq.refreshPass == RefreshPass::Committed;
      pendingHdrFail = colorKept ? std::string_view(m_hdrFallbackReason) : seq.hdrFail;
      pendingSdr10Fail = colorKept ? std::string_view(m_bitDepthFallbackReason) : seq.sdr10Fail;
      hdrRejected = hdrRequested && !seq.retry && !pendingHdrFail.empty();
    } else {
      anyCommitted = wlr_output_commit_state(m_output, &state);
    }

    ConfiguredFinishData data{
        .enabled = enabled,
        .hdrRequested = hdrRequested,
        .stageGeometry = stageGeometry,
        .usedModeFallback = usedModeFallback,
        .scaleStaged = scaleStaged,
        .hdrRejected = hdrRejected,
        .configuredScale = configuredScale,
        .previousScale = previousScale,
        .bitDepth = bitDepth,
        .pendingHdrFail = std::string(pendingHdrFail),
        .pendingSdr10Fail = std::string(pendingSdr10Fail),
    };
    // A disable commits above with no buffer; an enabled state is built once the sequence chose it.
    if (enabled && anyCommitted
        && submitConfiguredState(ConfiguredSubmit{.run = run, .origin = origin, .finish = data, .state = state})) {
      return std::nullopt;
    }
    return finishConfiguredState(data, state, enabled ? false : anyCommitted, false, failure);
  }

  CommitOutcome Output::finishConfiguredState(
      const ConfiguredFinishData& data, wlr_output_state& state, bool committed, bool busy, std::string_view& failure
  ) {
    const bool enabled = data.enabled;
    const bool hdrRequested = data.hdrRequested;
    const bool anyCommitted = committed;
    const bool commitBusy = busy;
    const bool hdrRejected = data.hdrRejected;
    const std::string_view pendingHdrFail = data.pendingHdrFail;
    const std::string_view pendingSdr10Fail = data.pendingSdr10Fail;
    const std::optional<double>& configuredScale = data.configuredScale;
    const int bitDepth = data.bitDepth;
    const bool imageDescriptionCommitted = (state.committed & WLR_OUTPUT_STATE_IMAGE_DESCRIPTION) != 0;
    wlr_output_state_finish(&state);
    m_hdrTransition.recordCommit(enabled, hdrRequested, anyCommitted);
    if (anyCommitted) {
      m_model.ports.outputPolicy->connectorHdrState().recordCommit(
          m_output->backend, m_output->name, imageDescriptionCommitted, hdrActive()
      );
    }
    if (hdrRejected) {
      m_hdrAvailable = false;
    }
    if (!anyCommitted) {
      // A failed candidate may have prepared the scene for the requested
      // transfer function. Keep the renderer aligned with the live output.
      updateSceneSdrWhite();
      m_model.ports.color->updatePreferredDescriptions();
      if (commitBusy) {
        return CommitOutcome::Busy;
      }
      kLog.error("output '{}': failed to commit configured state", m_output->name);
      failure = "backend rejected the commit";
      // A rejected modeset leaves no frame scheduled; without one the cursor plane stays put until a client damages.
      if (enabled) {
        scheduleFullFrame();
      }
      return CommitOutcome::Failed;
    }
    if (m_output->current_mode == nullptr && !wlr_output_is_drm(m_output)) {
      // stageListedMode commits a custom mode here, which wlroots leaves without a current mode.
      m_output->current_mode = runningListedMode(m_output);
    }
    if (data.stageGeometry && !data.usedModeFallback) {
      m_modeFallbackWarned = false;
    }
    if (enabled && m_mirrorSource != nullptr) {
      scheduleFullFrame();
    }
    if (enabled && data.scaleStaged) {
      m_appliedConfiguredScale = configuredScale.has_value();
    }
    if (enabled) {
      // Every successful enabled-state commit above staged either an HDR bypass
      // or the latest SDR gamma table.
      m_gammaDirty = false;
    }
    const bool hdrIsActive = hdrActive();
    if (hdrIsActive != std::exchange(m_colorProfileWaits, hdrIsActive) && !m_colorProfile.setting.empty()) {
      m_model.ports.outputPolicy->outputPropertiesChanged(*this);
    }
    if (hdrIsActive) {
      m_hdrAvailable = true;
      setHdrFallbackReason({});
    } else {
      if (!hdrRequested) {
        setHdrFallbackReason({});
      } else if (enabled) {
        if (!pendingHdrFail.empty()) {
          m_hdrAvailable = false;
        }
        setHdrFallbackReason(pendingHdrFail);
      }
    }
    if (!enabled || bitDepthActive() || hdrIsActive || bitDepth != 10) {
      setBitDepthFallbackReason({});
    } else {
      setBitDepthFallbackReason(pendingSdr10Fail);
    }
    updateSceneSdrWhite();
    m_model.ports.activity->updateIdleInhibit();
    if (enabled) {
      kLog.info(
          "output '{}': applied mode={}x{}@{}mHz scale={} transform={}", m_output->name, m_output->width,
          m_output->height, m_output->refresh, m_output->scale, static_cast<int>(m_output->transform)
      );
      // An apply deferred past a pending page flip lands after the reload told every surface its scale.
      if (m_output->scale != data.previousScale) {
        m_content->scaleChanged();
        m_model.ports.overlay->syncScreenCorners();
      }
    } else if (!desktopEnabled() && m_mirrorSource == nullptr) {
      const OutputRule* rule = findOutputRule(config(), identity());
      if (rule == nullptr && !outputCanAutoEnable(m_output)) {
        kLog.info(
            "output '{}': not enabled automatically because it has no preferred mode or display identity",
            m_output->name
        );
      } else {
        kLog.info("output '{}': disabled by {}", m_output->name, configuredEnabled() ? "output management" : "config");
      }
    } else {
      kLog.info("output '{}': powered off", m_output->name);
    }
    if (data.stageGeometry) {
      updateHdrAvailability(hdrRejected);
    }
    m_model.ports.color->updatePreferredDescriptions();
    return CommitOutcome::Ok;
  }

  bool Output::submitConfiguredState(ConfiguredSubmit&& submit) {
    wlr_output_state& state = submit.state;
    const bool targetHdr = state.image_description != nullptr;
    wlr_scene_output_set_sdr_white_level(m_sceneOutput, targetHdr ? sdrWhite() : 0.0F);
    wlr_damage_ring_add_whole(&m_sceneOutput->damage_ring);

    if (m_heldFrame != nullptr) {
      if (heldFrameFits(&state)) {
        placeHeldFrame(&state);
      } else {
        dropHeldFrame();
      }
    }

    const bool unbound = wlr_output_layout_get(m_model.ports.screens->layout(), m_output) == nullptr;
    if (submit.finish.stageGeometry && (m_model.session.locked() || unbound)) {
      // An unbound scene output still samples the scene origin, and a
      // locked geometry change can outgrow the permanent blank until the
      // layout callback resizes it. Render this configured frame through
      // a temporary opaque mask so neither path exposes unrelated content.
      submit.secureMask = createConfiguredFrameMask(state);
      if (submit.secureMask == nullptr) {
        return false;
      }
      // At login the held greeter frame covers the whole output: it stays over the mask, or the hand-off's first
      // frame is the mask (a black blink between the greeter and the desktop).
      if (m_heldFrame != nullptr && !m_model.session.locked()) {
        wlr_scene_node_raise_to_top(&m_model.layers.heldFrame()->node);
        m_model.layers.raiseScreenCorners();
      }
    }

    const int captureLocks = captureRenderLocks(externalRenderLocks());
    wlr_scene_output_state_options sceneOptions{};
    sceneOptions.color_transform = displayTransform(targetHdr);
    // Whatever reads a corrected frame back (a capture, a mirror, the zoom, a held frame) corrects it again or not at all.
    sceneOptions.capture_sdr = sceneOptions.color_transform != nullptr || (targetHdr && captureLocks > 0);
    sceneOptions.effect_capture_pending = effectCapturePending(captureLocks);
    m_effectCaptureBuilt = sceneOptions.effect_capture_pending;
    sceneOptions.hide_capture_excluded = prepareCaptureExclusion();

    // The commit waits for the draw in completeConfiguredSubmit, so main never waits for the GPU.
    fx_renderer_defer_submits(m_model.device.renderer(), true);
    const bool built = wlr_scene_output_build_state(m_sceneOutput, &state, &sceneOptions);
    fx_renderer_defer_submits(m_model.device.renderer(), false);
    noteCaptureExclusion(sceneOptions.hide_capture_excluded);
    if (!built || (state.committed & WLR_OUTPUT_STATE_BUFFER) == 0 || state.buffer == nullptr) {
      if (built) {
        kLog.error("output '{}': configured scene state has no buffer", m_output->name);
      }
      if (submit.secureMask != nullptr) {
        wlr_scene_node_destroy(&submit.secureMask->node);
      }
      return false;
    }
    // A frame origin is already in the frame handler; a request enters it, so a mode change waits for the commit.
    (void)m_configuredCommit.beginFrame();
    m_configuredSubmit.emplace(std::move(submit));
    m_frameState = FrameState::Submitting;
    fx_renderer_kick(m_model.device.renderer(), onConfiguredSubmitted, this);
    return true;
  }

  bool Output::heldFrameFits(const wlr_output_state* staged) const {
    int width = m_output->width;
    int height = m_output->height;
    wl_output_transform transform = m_output->transform;
    if (staged != nullptr && (staged->committed & WLR_OUTPUT_STATE_MODE) != 0) {
      width = staged->mode != nullptr ? staged->mode->width : staged->custom_mode.width;
      height = staged->mode != nullptr ? staged->mode->height : staged->custom_mode.height;
    }
    if (staged != nullptr && (staged->committed & WLR_OUTPUT_STATE_TRANSFORM) != 0) {
      transform = staged->transform;
    }
    return transform == WL_OUTPUT_TRANSFORM_NORMAL && m_heldFrame->bufferWidth() == width
        && m_heldFrame->bufferHeight() == height;
  }

  double Output::stagedScale(const wlr_output_state* staged) const {
    const float scale =
        staged != nullptr && (staged->committed & WLR_OUTPUT_STATE_SCALE) != 0 ? staged->scale : m_output->scale;
    return scale > 0.0F ? scale : 1.0;
  }

  std::optional<Output::HandedPointer> Output::loginPointer() const {
    if (!m_loginPointer.has_value()) {
      return std::nullopt;
    }
    const wlr_output_state* staged = m_configuredSubmit.has_value() ? &m_configuredSubmit->state : nullptr;
    const bool turns = staged != nullptr && (staged->committed & WLR_OUTPUT_STATE_TRANSFORM) != 0;
    return HandedPointer{
        .pointer = *m_loginPointer,
        .scale = stagedScale(staged),
        .transform = turns ? staged->transform : m_output->transform,
    };
  }

  void Output::placeHeldFrame(const wlr_output_state* staged) {
    // The next frame renders at the staged scale, which the output does not have until that commit lands
    // (1.0 before the first one): a box from the old scale draws the held frame zoomed.
    const double scale = stagedScale(staged);
    m_heldFrame->setBox(
        m_sceneOutput->x, m_sceneOutput->y, static_cast<int>(std::lround(m_heldFrame->bufferWidth() / scale)),
        static_cast<int>(std::lround(m_heldFrame->bufferHeight() / scale))
    );
  }

  void Output::onConfiguredSubmitted(void* data, bool ok) {
    static_cast<Output*>(data)->completeConfiguredSubmit(ok);
  }

  void Output::completeConfiguredSubmit(bool submitted) {
    ConfiguredSubmit submit = std::move(*m_configuredSubmit);
    m_configuredSubmit.reset();
    bool committed = false;
    bool busy = false;
    // A failed submit leaves the buffer unfinished: no commit.
    if (submitted) {
      SceneCommit observation(*this, submit.state);
      errno = 0;
      committed = !m_model.ports.outputPolicy->takeConfiguredCommitFailure()
          && wlr_output_commit_state(m_output, &submit.state);
      busy = !committed && errno == EBUSY;
    }
    if (submit.secureMask != nullptr) {
      wlr_scene_node_destroy(&submit.secureMask->node);
    }
    const bool recoveringFromFailedCommit = m_tearingRecovery.regularCommitPending();
    if (submitted) {
      m_tearingRecovery.recordCommit(false, committed);
    }
    if (committed) {
      m_lastCommitTearing = false;
      m_trackingPresentation = true;
      m_trackedPresentationCommitSeq = m_output->commit_seq;
      m_lastPresentationPresented.reset();
      m_lastPresentationFlags.reset();
      if (recoveringFromFailedCommit && !m_tearingRecovery.regularCommitPending()) {
        m_tearingFallbackReason = "recovered with regular page flip";
      }
      m_model.ports.lock->handleOutputCommit(*this, m_output->commit_seq);
    }
    std::string_view failure;
    const CommitOutcome outcome = finishConfiguredState(submit.finish, submit.state, committed, busy, failure);
    wlr_output_lock_software_cursors(m_output, false);
    const CommitResult result = finishConfiguredRun(submit.run, outcome, failure);
    if (result == CommitResult::Applied) {
      m_model.ports.outputPolicy->updateOutputManagerConfig();
      // An output that comes up gets its workspace group with this commit: windows displaced from it return now.
      m_content->outputReturned();
    }
    if (submit.origin == ConfiguredOrigin::SceneFrame) {
      PendingFrame& frame = *m_pendingFrame;
      frame.commitFailed = result != CommitResult::Applied;
      if (result == CommitResult::Applied && frame.effectFrame) {
        ++m_effectFrames;
      }
      completeFrame(true);
      return;
    }
    const bool dirty = m_frameState == FrameState::SubmittingDirty;
    m_frameState = FrameState::Idle;
    if (submit.origin == ConfiguredOrigin::MirrorFrame) {
      m_model.ports.events->outputFrameEnded(*this);
    }
    // A run queued meanwhile follows a request at once (a disabled output draws no frame), a mirror frame at the next.
    const ConfiguredWait next =
        submit.origin == ConfiguredOrigin::Request ? ConfiguredWait::Render : ConfiguredWait::Flip;
    if (const std::optional<RequestedMode> mode = m_configuredCommit.endFrame(next)) {
      applyMode(mode->width, mode->height, mode->refreshMHz);
    }
    resumeConfiguredRun();
    submitEnded(dirty);
  }

  bool Output::configuredVrrEnabled() const {
    const OutputRule* rule = findOutputRule(config(), identity());
    const VrrMode outputMode = rule != nullptr ? rule->vrr : OutputRule{}.vrr;
    const bool fullscreen = outputMode == VrrMode::FullscreenAny ? m_content->hasFullscreenOnAnyWorkspace()
        : outputMode == VrrMode::Games                           ? fullscreenGame() != nullptr
                                                                 : hasFullscreenView();

    const std::optional<FocusedWindow> focused = m_content->focused();
    return effectiveVrrEnabled(
        outputMode, fullscreen, focused ? focused->vrr : std::nullopt, focused && focused->vrrFullscreen
    );
  }

  // Some drivers (i915 on eDP) only accept a VRR_ENABLED change as part of a modeset, which blanks the display. Nobody
  // asked for that at every start of a game, so the "games" policy turns it on only where that is not needed. Whoever
  // chose another policy, for the output or with a window rule, asked for it, and turning it off always goes through.
  bool Output::vrrMayBlank(bool enabled) const {
    const OutputRule* rule = findOutputRule(config(), identity());
    const std::optional<FocusedWindow> focused = m_content->focused();
    return !enabled
        || (rule != nullptr ? rule->vrr : OutputRule{}.vrr) != VrrMode::Games
        || (focused && focused->vrr.has_value());
  }

  bool Output::vrrRejected(bool enabled) const {
    return m_vrrRejected == enabled && (m_vrrRejectedWithMode || !vrrMayBlank(enabled));
  }

  WorkspaceGroup* Output::workspaceGroup() const { return m_content->workspaceGroup(); }

  bool Output::hasFullscreenView(const View* ignored) const { return m_content->hasFullscreen(ignored); }

  const View* Output::fullscreenViewShowing() const { return m_content->fullscreenShowing(); }

  View* Output::fullscreenGame() const {
    if (!m_output->enabled) {
      return nullptr;
    }
    const std::optional<FullscreenWindow> window = m_content->activeFullscreen();
    return window && window->game ? window->view : nullptr;
  }

  void Output::updateHdr() {
    std::optional<std::string> app;
    if (const std::optional<FullscreenWindow> window = m_content->activeFullscreen()) {
      app = window->app;
    }
    if (app != m_fullscreenApp) {
      m_fullscreenApp = std::move(app);
      m_model.ports.outputPolicy->outputPropertiesChanged(*this);
    }
    const HdrMode mode = hdrMode();
    if (mode == HdrMode::Fullscreen) {
      m_content->trackAutoHdr(false);
      m_fullscreenHdrRequested = hasFullscreenView();
    } else if (mode == HdrMode::Auto) {
      m_fullscreenHdrRequested = false;
      m_content->trackAutoHdr(true);
    } else {
      m_fullscreenHdrRequested = false;
      m_content->trackAutoHdr(false);
    }

    if (m_hdrTransition.pending(m_output->enabled, hdrRequested())) {
      scheduleFullFrame();
    }
    m_model.ports.color->updatePreferredDescriptions();
    m_model.ports.activity->updateGame();
  }

  void Output::onViewRemoved(const View* view) {
    if (hdrMode() == HdrMode::Fullscreen && !hasFullscreenView(view)) {
      m_fullscreenHdrRequested = false;
    }
    if (m_hdrTransition.pending(m_output->enabled, hdrRequested())) {
      scheduleFullFrame();
    }
    m_model.ports.color->updatePreferredDescriptions();
  }

  void Output::updateVrr() {
    // A disabled output picks up VRR from its configured state when it is enabled again.
    if (!m_output->adaptive_sync_supported || !m_output->enabled) {
      return;
    }
    const bool enabled = configuredVrrEnabled();
    const bool currentlyEnabled = m_output->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED;
    if (enabled == currentlyEnabled) {
      m_vrrPending = false;
      m_vrrRejected.reset();
      return;
    }
    if (vrrRejected(enabled)) {
      return;
    }

    // Apply with the next frame commit: a separate commit supersedes the pending page flip, and wlroots then never
    // resolves that frame's presentation feedback, stalling clients that pace on it.
    m_vrrPending = true;
    wlr_output_schedule_frame(m_output);
  }

  std::optional<bool> Output::addVrrChange(wlr_output_state& state) {
    const bool enabled = configuredVrrEnabled();
    if (enabled == (m_output->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED) || vrrRejected(enabled)) {
      return std::nullopt;
    }
    wlr_output_state_set_adaptive_sync_enabled(&state, enabled);
    if (wlr_output_test_state(m_output, &state)) {
      return enabled;
    }
    const bool hadMode = (state.committed & WLR_OUTPUT_STATE_MODE) != 0;
    const bool mayBlank = vrrMayBlank(enabled);
    if (!hadMode && mayBlank && m_output->current_mode != nullptr) {
      wlr_output_state_set_mode(&state, m_output->current_mode);
      if (wlr_output_test_state(m_output, &state)) {
        return enabled;
      }
      state.committed &= ~WLR_OUTPUT_STATE_MODE;
    }
    state.committed &= ~WLR_OUTPUT_STATE_ADAPTIVE_SYNC_ENABLED;
    kLog.warn(
        "output '{}': failed to {} VRR; not retrying until the setting changes", m_output->name,
        enabled ? "enable" : "disable"
    );
    m_vrrRejected = enabled;
    m_vrrRejectedWithMode = mayBlank;
    return std::nullopt;
  }

  wlr_output_layout_output* Output::addToLayout() {
    const OutputRule* rule = findOutputRule(config(), identity());
    wlr_output_layout* layout = m_model.ports.screens->layout();
    if (rule == nullptr || !rule->position) {
      return wlr_output_layout_add_auto(layout, m_output);
    }
    wlr_box box{
        .x = (*rule->position)[0] + m_turnShift[0], .y = (*rule->position)[1] + m_turnShift[1], .width = 0, .height = 0
    };
    wlr_output_effective_resolution(m_output, &box.width, &box.height);
    // Joining on top of another output (a saved position shared with a former mirror source) would stack the two.
    const bool joining = wlr_output_layout_get(layout, m_output) == nullptr;
    const bool covered = std::ranges::any_of(m_model.ports.screens->all(), [&](const auto& other) {
      wlr_box otherBox{};
      wlr_box overlap{};
      wlr_output_layout_get_box(layout, other->m_output, &otherBox);
      return other.get() != this && !wlr_box_empty(&otherBox) && wlr_box_intersection(&overlap, &box, &otherBox);
    });
    if (joining && covered) {
      kLog.info(
          "output '{}': configured position {},{} overlaps another output, placing it automatically", m_output->name,
          box.x, box.y
      );
      return wlr_output_layout_add_auto(layout, m_output);
    }
    return wlr_output_layout_add(layout, m_output, box.x, box.y);
  }

  void Output::applyRefreshCap() {
    // Same pick as commitConfiguredState: a configured mode or a nested output ignores the cap.
    const OutputRule* rule = findOutputRule(config(), identity());
    if (m_output->enabled && requestedMode(rule) == nullptr && !wlr_output_is_wl(m_output)) {
      const wlr_output_mode* mode =
          fastestPreferredMode(m_output, static_cast<int>(qos::registry().refreshCap * 1000));
      if (mode != nullptr && !liveModeMatches(*m_output, mode)) {
        (void)applyOutputState();
      }
    }
    m_model.ports.outputPolicy->outputPropertiesChanged(*this);
  }

  bool Output::refreshCapLimits() const {
    const unsigned cap = qos::registry().refreshCap;
    const OutputRule* rule = findOutputRule(config(), identity());
    if (cap == 0 || !m_output->enabled || requestedMode(rule) != nullptr || wlr_output_is_wl(m_output)) {
      return false;
    }
    const wlr_output_mode* capped = fastestPreferredMode(m_output, static_cast<int>(cap * 1000));
    const wlr_output_mode* fastest = fastestPreferredMode(m_output);
    return capped != nullptr && fastest != nullptr && capped->refresh < fastest->refresh
        && liveModeMatches(*m_output, capped);
  }

  bool Output::applyOutputState() {
    m_runtimeSdrWhite.reset();
    const bool previousDesktopEnabled = m_desktopEnabled;
    const bool previousDpmsOff = m_dpmsOff;
    // A reload keeps a panel the lid holds off where it is.
    m_desktopEnabled = configuredEnabled() && !m_model.ports.outputPolicy->lidHoldsOff(*this);
    if (m_desktopEnabled != previousDesktopEnabled) {
      // Logical disablement subsumes DPMS. A later logical enable must power
      // the connector on instead of reviving it in a stale DPMS-off state.
      m_dpmsOff = false;
    }
    const HdrMode nextHdrMode = hdrMode();
    if (nextHdrMode == HdrMode::Auto) {
      m_fullscreenHdrRequested = false;
      m_content->trackAutoHdr(true);
    } else if (nextHdrMode == HdrMode::Fullscreen) {
      m_content->trackAutoHdr(false);
      m_fullscreenHdrRequested = hasFullscreenView();
    } else {
      m_content->trackAutoHdr(false);
      m_fullscreenHdrRequested = false;
    }
    if (applyConfiguredState({.desktopEnabled = previousDesktopEnabled, .dpmsOff = previousDpmsOff})
        == CommitResult::Failed) {
      return false;
    }
    if (desktopEnabled()) {
      wlr_output_layout_output* layoutOutput = addToLayout();
      // Re-bind the scene output after a disable removed it from the layout.
      // No-op while it is still bound.
      wlr_scene_output_layout_add_output(m_model.layers.sceneLayout(), layoutOutput, m_sceneOutput);
    } else {
      wlr_output_layout_remove(m_model.ports.screens->layout(), m_output);
      wlr_scene_output_set_position(m_sceneOutput, kOffLayoutOrigin, kOffLayoutOrigin);
      // A held frame lives in layout space: off the layout it would cover another output.
      dropHeldFrame();
      // As for a mirror: a hidden exclusive layer would keep keyboard focus from every window.
      m_model.ports.outputPolicy->closeLayerSurfaces(m_output);
    }
    applyOutputEffects();
    markDirty(Dirty::LayerArrange | Dirty::Banner);
    if (m_model.session.locked()) {
      m_model.layers.updateLockBlank();
    }
    m_model.ports.lock->handleOutputStateChanged(*this);
    wlr_output_schedule_frame(m_output);
    return true;
  }

  void Output::adoptOutputManagerEnabled(bool enabled) {
    const bool wasDesktopEnabled = m_desktopEnabled;
    m_desktopEnabled = enabled;
    if (!enabled || !wasDesktopEnabled) {
      // A logical disable is not a pending DPMS request. Re-enabling through
      // output management must therefore bring the connector up.
      m_dpmsOff = false;
    }
  }

  void Output::setTurn(std::optional<wl_output_transform> turn, wl_output_transform chosen) {
    m_turn = turn;
    m_chosenTransform = chosen;
  }

  void Output::applyOutputManagerLayout(int x, int y) {
    if (desktopEnabled()) {
      wlr_output_layout_output* layoutOutput = wlr_output_layout_add(m_model.ports.screens->layout(), m_output, x, y);
      wlr_scene_output_layout_add_output(m_model.layers.sceneLayout(), layoutOutput, m_sceneOutput);
    } else {
      wlr_output_layout_remove(m_model.ports.screens->layout(), m_output);
      wlr_scene_output_set_position(m_sceneOutput, kOffLayoutOrigin, kOffLayoutOrigin);
      // A held frame lives in layout space: off the layout it would cover another output.
      dropHeldFrame();
      // As for a mirror: a hidden exclusive layer would keep keyboard focus from every window.
      m_model.ports.outputPolicy->closeLayerSurfaces(m_output);
    }
    applyOutputEffects();
    handleExternalConfigChange();
    kLog.info(
        "output '{}': {} by output management, power {}", m_output->name, desktopEnabled() ? "enabled" : "disabled",
        m_output->enabled ? "on" : "off"
    );
    if (!m_output->enabled) {
      m_configuredCommit.noFlipComes();
      resumeConfiguredRun();
    }
    m_model.ports.lock->handleOutputStateChanged(*this);
  }

  bool Output::setPowered(bool powered) {
    if (!desktopEnabled()) {
      return false;
    }
    const bool dpmsOff = !powered;
    if (m_dpmsOff == dpmsOff) {
      return true;
    }
    m_unlit = false;

    const PowerState previous = powerState();
    m_dpmsOff = dpmsOff;
    return applyPowerChange(previous);
  }

  bool Output::setLidDark(bool dark) {
    if (m_lidDark == dark) {
      return true;
    }
    m_lidDark = dark;
    kLog.info("output '{}': lid {}, panel power {}", m_output->name, dark ? "closed" : "opened", dpmsOff() ? "off" : "on");
    if (applyPowerChange(powerState())) {
      return true;
    }
    // The panel did not go dark. One that did not light up is off by DPMS now (finishConfiguredRun).
    m_lidDark = false;
    return false;
  }

  void Output::relightAfterReset() {
    if (m_output->enabled || !std::exchange(m_unlit, false)) {
      return;
    }
    kLog.info("output '{}': lighting it with the new renderer", m_output->name);
    m_dpmsOff = false;
    // The first modeset of a new output takes its place in the layout too.
    (void)(m_desktopEnabled ? applyPowerChange(powerState()) : applyOutputState());
  }

  bool Output::setSleepDark(bool dark) {
    if (m_sleepDark == dark) {
      return true;
    }
    const PowerState previous = powerState();
    m_sleepDark = dark;
    if (applyPowerChange(previous)) {
      return true;
    }
    m_sleepDark = false; // as in setLidDark
    return false;
  }

  bool Output::applyPowerChange(PowerState previous) {
    if (applyConfiguredState(previous) == CommitResult::Failed) {
      return false;
    }
    for (const auto& output : m_model.ports.screens->all()) {
      if (output->m_mirrorSource == this) {
        (void)output->applyConfiguredState(output->powerState());
      }
    }
    applyOutputEffects();

    if (!dpmsOff()) {
      m_gammaDirty = true;
      markDirty(Dirty::LayerArrange | Dirty::Banner | Dirty::Backdrop);
      if (m_model.session.locked()) {
        m_model.layers.updateLockBlank();
      }
      wlr_output_schedule_frame(m_output);
      m_content->outputReturned();
    }
    m_model.ports.activity->scheduleSuspensionSync();
    m_model.ports.outputPolicy->updateOutputManagerConfig();
    return true;
  }

#ifdef ANDROMEDA_TEST_IPC
  bool Output::holdLoginPictureForTest(std::optional<LoginPointer> pointer, bool onPlanes) {
    dropHeldFrame();
    if (m_output->swapchain == nullptr) {
      return false;
    }
    if (onPlanes) {
      const int width = m_output->width;
      const int height = m_output->height;
      const int strip = height / 4;
      const auto painted = [this](int w, int h, int top, const wlr_render_color& above, const wlr_render_color& below) {
        wlr_buffer* buffer = wlr_allocator_create_buffer(m_output->allocator, w, h, &m_output->swapchain->format);
        wlr_render_pass* pass =
            buffer != nullptr ? wlr_renderer_begin_buffer_pass(m_model.device.renderer(), buffer, nullptr) : nullptr;
        if (pass != nullptr) {
          wlr_render_rect_options rect{};
          rect.box = {.x = 0, .y = 0, .width = w, .height = h};
          rect.color = below;
          wlr_render_pass_add_rect(pass, &rect);
          if (top > 0) {
            rect.box.height = top;
            rect.color = above;
            wlr_render_pass_add_rect(pass, &rect);
          }
          wlr_render_pass_submit(pass);
        }
        return buffer;
      };
      constexpr wlr_render_color kRed{.r = 1.0F, .g = 0.0F, .b = 0.0F, .a = 1.0F};
      constexpr wlr_render_color kGreen{.r = 0.0F, .g = 1.0F, .b = 0.0F, .a = 1.0F};
      constexpr wlr_render_color kBlack{.r = 0.0F, .g = 0.0F, .b = 0.0F, .a = 1.0F};
      wlr_buffer* picture = painted(width, height, strip, kRed, kBlack);
      // As the scene does it: the plane shows a part of the whole window's buffer.
      wlr_buffer* window = painted(width, height, strip, kBlack, kGreen);
      if (picture != nullptr && window != nullptr) {
        const wlr_box below{.x = 0, .y = strip, .width = width, .height = height - strip};
        const wlr_fbox part{
            .x = 0.0,
            .y = static_cast<double>(strip),
            .width = static_cast<double>(below.width),
            .height = static_cast<double>(below.height),
        };
        const std::array layers{
            HeldLayer{.buffer = picture, .src = {}, .box = {.x = 0, .y = 0, .width = width, .height = height}},
            HeldLayer{.buffer = window, .src = part, .box = below},
        };
        m_heldFrame = HeldFrame::join(m_output, layers, width, height, m_model.layers.heldFrame());
      }
      for (wlr_buffer* buffer : {picture, window}) {
        if (buffer != nullptr) {
          wlr_buffer_drop(buffer);
        }
      }
    } else {
      wlr_buffer* picture = wlr_swapchain_acquire(m_output->swapchain);
      if (picture == nullptr) {
        return false;
      }
      m_heldFrame = HeldFrame::copy(m_output, m_model.device.renderer(), picture, m_model.layers.heldFrame());
      wlr_buffer_unlock(picture);
    }
    if (m_heldFrame == nullptr) {
      return false;
    }
    m_loginPointer = pointer;
    m_heldFramePhase = HeldFramePhase::Holding;
    m_heldFrameTimer = wl_event_loop_add_timer(wl_display_get_event_loop(m_model.device.display()), onHeldFrameTimer, this);
    placeHeldFrame(nullptr);
    wlr_output_schedule_frame(m_output);
    return true;
  }

  void Output::setSyntheticPlaneCursorForTest(
      double x, double y, bool visible, std::uintptr_t image, int width, int height, int hotspotX, int hotspotY
  ) {
    m_syntheticPlaneCursor = CursorPlaneState{
        .valid = false,
        .enabled = true,
        .visible = visible,
        .x = x,
        .y = y,
        .width = width,
        .height = height,
        .hotspot_x = hotspotX,
        .hotspot_y = hotspotY,
        .image = reinterpret_cast<const void*>(image),
    };
  }
#endif

  void Output::restoreCursorPlane() {
    // A recorder locks and unlocks around every frame it copies; the wait keeps the cursor from flipping between them.
    const bool plane = m_output->hardware_cursor != nullptr;
    if (plane) {
      m_cursorPlaneFrames.reset();
    } else if (m_hadCursorPlane || m_output->software_cursor_locks > 0) {
      m_cursorPlaneFrames = kCursorPlaneRetryFrames;
    } else if (m_cursorPlaneFrames && --*m_cursorPlaneFrames == 0) {
      m_cursorPlaneFrames.reset();
      m_model.ports.pointer->restorePlane();
    }
    m_hadCursorPlane = m_output->hardware_cursor != nullptr;
  }

  bool Output::paceCursorPlaneTransition() {
    if (m_output == nullptr || m_sceneOutput == nullptr) {
      return false;
    }
    const wlr_output_cursor* plane = m_output->hardware_cursor;
    CursorPlaneState now{
        .valid = false,
        .enabled = plane != nullptr && plane->enabled,
        .visible = plane != nullptr && plane->visible,
        .x = plane != nullptr ? plane->x : 0,
        .y = plane != nullptr ? plane->y : 0,
        .width = plane != nullptr ? static_cast<int>(plane->width) : 0,
        .height = plane != nullptr ? static_cast<int>(plane->height) : 0,
        .hotspot_x = plane != nullptr ? plane->hotspot_x : 0,
        .hotspot_y = plane != nullptr ? plane->hotspot_y : 0,
        .image = plane != nullptr ? m_output->cursor_front_buffer : nullptr,
    };
#ifdef ANDROMEDA_TEST_IPC
    if (m_syntheticPlaneCursor.has_value()) {
      now = *m_syntheticPlaneCursor;
    }
#endif
    // The snapshot advances on every sample, consumer or not: a client that
    // starts recording later must diff from where the cursor is now, not from
    // wherever it was when the last session ended.
    CursorPlaneState previous;
    if (!cursorPlaneAdvance(&m_lastCursorPlane, now, &previous)) {
      return false;
    }
    // Past this point the transition is real, so the sweep over live capture
    // sessions is worth its cost; on a stationary cursor it never runs.
    if (!needsCursorCapturePacing()) {
      return false;
    }
    const CursorPlaneDamage damage = cursorPlaneDamageFor(&previous, &now);
    if (damage.has_leave) {
      wlr_scene_output_damage_box(m_sceneOutput, &damage.leave_box);
    }
    if (damage.has_enter) {
      wlr_scene_output_damage_box(m_sceneOutput, &damage.enter_box);
    }
    return true;
  }

  bool Output::needsCursorCapturePacing() const {
    if (m_output == nullptr) {
      return false;
    }
    // Only an output whose capture source carries a live cursor-metadata
    // session is paced. The session bookkeeping and the source mapping live
    // in Server; screencopy and export-dmabuf never register there.
    return m_model.ports.activity->hasCopyCaptureFor(m_output);
  }

  void Output::applyCursorConfig() {
    const bool lockSoftwareCursor = !config().input.cursor.hardwareCursor;
    if (lockSoftwareCursor == m_softwareCursorLocked) {
      return;
    }
    wlr_output_lock_software_cursors(m_output, lockSoftwareCursor);
    m_softwareCursorLocked = lockSoftwareCursor;
    // Locking drops the plane and unlocking brings it back wherever the cursor
    // happens to be; neither is a transition a recorder should see, so discard
    // the snapshot and let the next sample re-seed it.
    m_lastCursorPlane = {};
    wlr_output_schedule_frame(m_output);
  }

  void Output::handleExternalConfigChange() {
    // Mode changes can drop the DRM gamma LUT; re-apply on the next frame.
    m_gammaDirty = true;
    updateHdrAvailability();
    m_model.ports.color->updatePreferredDescriptions();
    markDirty(Dirty::LayerArrange);
    wlr_output_schedule_frame(m_output);
  }

  void Output::notifySurfaceScaleIter(wlr_surface* surface, int /*sx*/, int /*sy*/, void* data) {
    const auto* self = static_cast<Output*>(data);
    if (surface == nullptr || self == nullptr || self->m_output == nullptr) {
      return;
    }
    wlr_fractional_scale_v1_notify_scale(surface, self->m_output->scale);
    wlr_surface_set_preferred_buffer_scale(surface, static_cast<int32_t>(std::ceil(self->m_output->scale)));
  }

  // One line per rendered frame: monotonic ns at build, output name, CPU build ns, GPU render ns, then effect work
  // (fx_frame_stats): blurs blur_px lens lens_px backdrop_rebuilds backdrop_px fp16_passes, cpu and GPU-exec ns, rects
  // rect_px, then the damage: pixel count, x y width height of its extents; then the last presentation before the
  // build: monotonic ns (0 on a variable refresh rate), vblank sequence, and monotonic ns when its event was handled;
  // then the card bakes rendered for the frame: count and render-target pixels; then the client pixels copied from shm
  // buffers into staging slots since the frame before; then the draws of corner tiles.
  struct Output::FrameTimers {
    static constexpr std::size_t kDepth = 3;
    std::array<wlr_scene_timer, kDepth> timers{};
    std::array<bool, kDepth> used{};
    std::array<int64_t, kDepth> startNs{};
    std::array<std::array<uint64_t, 3>, kDepth> present{};
    std::array<fx_frame_stats, kDepth> stats{};
    // Damaged buffer area of the built frame: pixel count, then the extents box.
    std::array<std::array<int64_t, 5>, kDepth> damage{};
    std::size_t next = 0;
    std::size_t built = kDepth;

    // The ANDROMEDA_FRAME_LOG path, or nullptr when the frame log is off.
    static const char* logPath() {
      static const char* path = [] {
        const char* value = std::getenv("ANDROMEDA_FRAME_LOG");
        return value != nullptr && value[0] != '\0' ? value : nullptr;
      }();
      return path;
    }

    // Appends on the file writer thread, in order: a frame never waits on the disk.
    static void logLine(std::string line) {
      andromeda::runFileOpAsync([line = std::move(line)] {
        static FILE* file = std::fopen(logPath(), "w");
        return file != nullptr && std::fputs(line.c_str(), file) >= 0 && std::fflush(file) == 0;
      });
    }

    // Writes the slot's finished frame, then hands the slot to the next build.
    wlr_scene_timer* take(const char* output, std::array<uint64_t, 3> lastPresent) {
      // The effect work done since the last take belongs to the frame that take built.
      const fx_frame_stats work = fx_frame_stats_take();
      if (built < kDepth) {
        stats[built] = work;
      }
      wlr_scene_timer* timer = &timers[next];
      if (used[next]) {
        const int64_t total = wlr_scene_timer_get_duration_ns(timer);
        const fx_frame_stats& st = stats[next];
        const auto& dmg = damage[next];
        // A frame that drew nothing has no time and no line; one that drew keeps its line when its time is unknown (-1).
        if (total >= 0 || dmg[0] > 0 || st.card_bakes > 0) {
          int64_t cpuNs = -1;
          int64_t gpuExecNs = -1;
          if (total >= 0) {
            (void)fx_render_timer_split(timer->render_timer, &cpuNs, &gpuExecNs);
          }
          char line[512];
          std::snprintf(
              line, sizeof(line),
              "%lld %s %lld %lld %u %llu %u %llu %u %llu %u %lld %lld %u %llu %lld %lld %lld %lld %lld %llu %llu %llu "
              "%u %llu %llu %u\n",
              static_cast<long long>(startNs[next]), output, static_cast<long long>(timer->pre_render_duration),
              total >= 0 ? static_cast<long long>(total - timer->pre_render_duration) : -1LL, st.blurs,
              static_cast<unsigned long long>(st.blur_px), st.lens, static_cast<unsigned long long>(st.lens_px),
              st.backdrop_rebuilds, static_cast<unsigned long long>(st.backdrop_px), st.fp16_passes,
              static_cast<long long>(cpuNs), static_cast<long long>(gpuExecNs), st.rects,
              static_cast<unsigned long long>(st.rect_px), static_cast<long long>(dmg[0]),
              static_cast<long long>(dmg[1]), static_cast<long long>(dmg[2]), static_cast<long long>(dmg[3]),
              static_cast<long long>(dmg[4]), static_cast<unsigned long long>(present[next][0]),
              static_cast<unsigned long long>(present[next][1]), static_cast<unsigned long long>(present[next][2]),
              st.card_bakes, static_cast<unsigned long long>(st.card_bake_px),
              static_cast<unsigned long long>(st.shm_copy_px), st.tile_draws
          );
          logLine(line);
        }
      }
      built = next;
      damage[next] = {};
      timespec now{};
      clock_gettime(CLOCK_MONOTONIC, &now);
      startNs[next] = static_cast<int64_t>(now.tv_sec) * 1000000000LL + now.tv_nsec;
      present[next] = lastPresent;
      used[next] = true;
      next = (next + 1) % kDepth;
      return timer;
    }

    void recordDamage(const wlr_output_state& state) {
      if (built >= kDepth || (state.committed & WLR_OUTPUT_STATE_DAMAGE) == 0) {
        return;
      }
      int64_t px = 0;
      int n = 0;
      const pixman_box32_t* rects = pixman_region32_rectangles(&state.damage, &n);
      for (int i = 0; i < n; ++i) {
        px += static_cast<int64_t>(rects[i].x2 - rects[i].x1) * (rects[i].y2 - rects[i].y1);
      }
      const pixman_box32_t* e = pixman_region32_extents(&state.damage);
      damage[built] = {px, e->x1, e->y1, e->x2 - e->x1, e->y2 - e->y1};
    }

    ~FrameTimers() {
      for (std::size_t i = 0; i < kDepth; ++i) {
        if (used[i]) {
          wlr_scene_timer_finish(&timers[i]);
        }
      }
    }
  };

  void Output::dropFrameTimers() {
    m_frameTimers.reset();
  }

  Output::~Output() {
    m_freeze->abandon();
    fx_renderer_cancel_kick(m_model.device.renderer(), onConfiguredRenderReady, this);
    if (m_frameState == FrameState::WaitingContext) {
      fx_renderer_cancel_kick(m_model.device.renderer(), onRendererHome, this);
    } else if (m_configuredSubmit) {
      fx_renderer_cancel_kick(m_model.device.renderer(), onConfiguredSubmitted, this);
      if (m_configuredSubmit->secureMask != nullptr) {
        wlr_scene_node_destroy(&m_configuredSubmit->secureMask->node);
      }
      wlr_output_state_finish(&m_configuredSubmit->state);
    } else if (m_frameState != FrameState::Idle) {
      fx_renderer_cancel_kick(m_model.device.renderer(), onFrameSubmitted, this);
    }
    if (m_pendingFrame && m_pendingFrame->rendered) {
      wlr_output_state_finish(&m_pendingFrame->state);
    }
    if (m_awaitingFirstFrame) {
      scanout_keeper::firstFrameShown();
    }
    if (m_blackFrame != nullptr) {
      wlr_buffer_unlock(m_blackFrame);
    }
    if (m_mirrorSource != nullptr) {
      m_mirrorSource->detachMirrorTarget();
    }
    forgetFrame();
    m_lateLatchTimer.reset();
    m_lateLatchWait = LateLatchWait::None;
    if (m_frameRetryTimer != nullptr) {
      wl_event_source_remove(m_frameRetryTimer);
      m_frameRetryTimer = nullptr;
    }
    if (m_tickTimer != nullptr) {
      wl_event_source_remove(m_tickTimer);
      m_tickTimer = nullptr;
    }
    if (m_backdropTimer != nullptr) {
      wl_event_source_remove(m_backdropTimer);
      m_backdropTimer = nullptr;
    }
    if (m_effectFrameTimer != nullptr) {
      wl_event_source_remove(m_effectFrameTimer);
      m_effectFrameTimer = nullptr;
    }
    // Whoever removes the output says that its picture left: here it is half gone.
    if (m_heldFrameTimer != nullptr) {
      wl_event_source_remove(m_heldFrameTimer);
      m_heldFrameTimer = nullptr;
    }
    m_heldFrame.reset();
    if (m_directScanoutTimer != nullptr) {
      wl_event_source_remove(m_directScanoutTimer);
      m_directScanoutTimer = nullptr;
    }
    if (m_settleTimer != nullptr) {
      wl_event_source_remove(m_settleTimer);
      m_settleTimer = nullptr;
    }
    if (m_animationRenderLocked) {
      wlr_output_lock_attach_render(m_output, false);
      m_animationRenderLocked = false;
    }
    if (m_softwareCursorLocked) {
      wlr_output_lock_software_cursors(m_output, false);
      m_softwareCursorLocked = false;
    }
    if (m_output != nullptr && m_output->data == this) {
      m_output->data = nullptr;
    }
    m_frame.disconnect();
    m_requestState.disconnect();
    m_present.disconnect();
    m_committed.disconnect();
    m_destroy.disconnect();
    // Workspace destructors reparent leftover views onto the server trees, so the group has to go before the roots it
    // hangs under.
    m_content->closeWorkspaces();
    for (wlr_scene_tree*& layerTree : m_layerTrees) {
      if (layerTree != nullptr) {
        wlr_scene_node_destroy(&layerTree->node);
        layerTree = nullptr;
      }
    }
    if (m_desktopCoverTree != nullptr) {
      wlr_scene_node_destroy(&m_desktopCoverTree->node);
      m_desktopCoverTree = nullptr;
    }
    for (wlr_scene_tree*& popupTree : m_layerPopupTrees) {
      if (popupTree != nullptr) {
        wlr_scene_node_destroy(&popupTree->node);
        popupTree = nullptr;
      }
    }
    if (m_optimizedBlur != nullptr) {
      wlr_scene_node_destroy(&m_optimizedBlur->node);
      m_optimizedBlur = nullptr;
    }
    for (wlr_scene_tree* root : {m_viewRoot, m_fullscreenRoot, m_pinnedRoot}) {
      if (root != nullptr) {
        wlr_scene_node_destroy(&root->node);
      }
    }
    m_viewRoot = nullptr;
    m_fullscreenRoot = nullptr;
    m_pinnedRoot = nullptr;
  }

  wlr_scene_tree* Output::layerTree(uint32_t layer) const {
    if (layer >= kLayerCount) {
      return m_layerTrees[ZWLR_LAYER_SHELL_V1_LAYER_TOP];
    }
    return m_layerTrees[layer];
  }

  wlr_scene_tree* Output::layerPopupTree(uint32_t layer) const {
    assert(layer < kLayerCount);
    return m_layerPopupTrees[layer];
  }

  void Output::arrangeLayer(wlr_scene_tree* tree, const wlr_box* fullArea, wlr_box* usableArea, bool exclusive) {
    m_keyboardZone += m_content->arrangeLayer(tree, fullArea, usableArea, exclusive);
  }

  void Output::arrangeLayers() {
    wlr_box outputArea{};
    wlr_output_effective_resolution(m_output, &outputArea.width, &outputArea.height);
    if (outputArea.width <= 0 || outputArea.height <= 0) {
      return;
    }

    int physicalWidth = 0;
    int physicalHeight = 0;
    wlr_output_transformed_resolution(m_output, &physicalWidth, &physicalHeight);
    const wlr_box layerArea = {
        .x = 0,
        .y = 0,
        .width = static_cast<int>(std::ceil(static_cast<double>(physicalWidth) / m_output->scale)),
        .height = static_cast<int>(std::ceil(static_cast<double>(physicalHeight) / m_output->scale)),
    };
    wlr_box usableArea = outputArea;

    // Exclusive first, overlay down to background so higher layers win the zone.
    static constexpr uint32_t kExclusiveOrder[] = {
        ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
        ZWLR_LAYER_SHELL_V1_LAYER_TOP,
        ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM,
        ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND,
    };
    m_keyboardZone = 0;
    for (uint32_t layer : kExclusiveOrder) {
      arrangeLayer(m_layerTrees[layer], &layerArea, &usableArea, true);
    }
    arrangeLayer(m_desktopCoverTree, &layerArea, &usableArea, true);
    for (uint32_t layer : kExclusiveOrder) {
      arrangeLayer(m_layerTrees[layer], &layerArea, &usableArea, false);
    }
    arrangeLayer(m_desktopCoverTree, &layerArea, &usableArea, false);
    // A still's overlays are lifted out of the layer trees.
    if (wlr_scene_tree* lifted = m_freeze != nullptr ? m_freeze->overlayTree() : nullptr; lifted != nullptr) {
      arrangeLayer(lifted, &layerArea, &usableArea, true);
      arrangeLayer(lifted, &layerArea, &usableArea, false);
    }
    updateOptimizedBlur(outputArea);

    // Layer trees are output-local; pin them to the scene-output origin.
    // The clip keeps a layer surface or its popup that overflows this output off the neighbouring output.
    for (auto& m_layerTree : m_layerTrees) {
      wlr_scene_node_set_position(&m_layerTree->node, m_sceneOutput->x, m_sceneOutput->y);
      wlr_scene_tree_set_clip(m_layerTree, &layerArea);
    }
    wlr_scene_node_set_position(&m_desktopCoverTree->node, m_sceneOutput->x, m_sceneOutput->y);
    wlr_scene_tree_set_clip(m_desktopCoverTree, &layerArea);
    for (auto* popupTree : m_layerPopupTrees) {
      wlr_scene_node_set_position(&popupTree->node, m_sceneOutput->x, m_sceneOutput->y);
      wlr_scene_tree_set_clip(popupTree, &layerArea);
    }

    // Content roots are clipped to this output's layout box, not repositioned: views are laid out in layout
    // coordinates. A disabled output never gets here (outputArea is empty above), and its workspaces have already been
    // evacuated, so the stale clip it keeps has nothing under it.
    const wlr_box outputBox = {
        .x = m_sceneOutput->x,
        .y = m_sceneOutput->y,
        .width = outputArea.width,
        .height = outputArea.height,
    };
    for (wlr_scene_tree* root : {m_viewRoot, m_fullscreenRoot, m_pinnedRoot}) {
      wlr_scene_tree_set_clip(root, &outputBox);
    }

    // Keep the usable area output-local so layout moves take effect immediately,
    // without waiting for the next layer arrangement.
    m_localTilingArea = usableArea;
    const std::optional<wlr_box> keyboard = m_model.ports.overlay->settleKeyboard(*this);
    m_localKeyboard = keyboard ? KeyboardRoom(*keyboard).grown(Tokens::spaceP8) : KeyboardRoom();
    m_localUsableArea = m_localKeyboard.beside(usableArea);
    // An output off the layout keeps its last position: enabling it again places it there.
    if (wlr_output_layout_get(m_model.ports.screens->layout(), m_output) != nullptr) {
      m_arrangedLayoutX = m_sceneOutput->x;
      m_arrangedLayoutY = m_sceneOutput->y;
    }

    m_content->layersArranged();

    // Layer geometry and the usable area settle here.
    m_model.ports.events->layersChanged();
    m_model.ports.events->outputsChanged();
    const wlr_box layoutUsableArea = this->usableArea();
    // Arrangement runs on every layer commit; only a changed usable area re-lays the workspace, so a commit that changes
    // nothing cannot replace a pending animated arrange (a window opening in the same frame) with an instant one.
    const KeyboardRoom keyboardNow = keyboardRoom();
    const bool keyboardMoved = !wlr_box_equal(&keyboardNow.taken(), &m_arrangedKeyboard.taken());
    const wlr_box layoutTilingArea = tilingArea();
    const bool areaChanged = !wlr_box_equal(&layoutTilingArea, &m_arrangedTilingArea)
        || (!keyboardMoved && !wlr_box_equal(&layoutUsableArea, &m_arrangedUsableArea))
        || m_keyboardZone != m_arrangedKeyboardZone;
    if (areaChanged || keyboardMoved) {
      m_arrangedUsableArea = layoutUsableArea;
      m_arrangedTilingArea = layoutTilingArea;
      m_arrangedKeyboard = keyboardNow;
      m_arrangedKeyboardZone = m_keyboardZone;
      kLog.debug(
          "{} usable={}x{}+{}+{}", m_output->name, layoutUsableArea.width, layoutUsableArea.height, layoutUsableArea.x,
          layoutUsableArea.y
      );
      // Windows get out of the keyboard's way in view, also as the dock steps aside for it or comes back after it. For
      // a bar alone that comes or goes they move at once.
      constexpr uint64_t kTogetherMs = 500;
      const uint64_t now = monotonicNowMsec();
      if (keyboardMoved) {
        m_keyboardMovedMs = now;
      }
      m_content->usableAreaChanged(m_keyboardMovedMs != 0 && now - m_keyboardMovedMs <= kTogetherMs);
    }
  }

  void Output::updateOptimizedBlur(const wlr_box& fullArea) {
    const auto& blur = config().appearance.blur;
    // Only on the change: glass still copies its backdrop into one of these buffers with blur off.
    if (std::exchange(m_blurWasOn, blur.enabled) && !blur.enabled) {
      fx_renderer_clear_output_effect_buffers(m_output);
    }
    if (!blur.enabled || !config().optimizedBlurNeeded()) {
      if (m_optimizedBlur != nullptr) {
        wlr_scene_node_destroy(&m_optimizedBlur->node);
        m_optimizedBlur = nullptr;
      }
      return;
    }

    if (m_optimizedBlur == nullptr) {
      m_optimizedBlur = wlr_scene_optimized_blur_create(m_model.layers.blurCache(), fullArea.width, fullArea.height);
      if (m_optimizedBlur == nullptr) {
        return;
      }
      // Everything the cache draws (the scene clips marks outside this output's cache).
      wlr_scene_optimized_blur_add_source(m_optimizedBlur, &m_model.layers.backdrop()->node);
      wlr_scene_optimized_blur_add_source(
          m_optimizedBlur, &m_model.layers.shellLayer(ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND)->node
      );
      wlr_scene_optimized_blur_add_source(
          m_optimizedBlur, &m_model.layers.shellLayer(ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM)->node
      );
    }

    wlr_scene_node_set_enabled(&m_optimizedBlur->node, true);
    wlr_scene_node_set_position(&m_optimizedBlur->node, m_sceneOutput->x, m_sceneOutput->y);
    wlr_scene_optimized_blur_set_size(m_optimizedBlur, fullArea.width, fullArea.height);
  }

  void Output::onGammaChanged(wlr_gamma_control_v1* control) {
    updateSceneHdrWhitePoint(control);
    if (hdrActive()) {
      // The scene applies the requested white point before PQ encoding.
      // Keep the full table for SDR instead of applying it to PQ values.
      m_gammaDirty = false;
      return;
    }
    // DRM gamma LUT upload is expensive; apply once on change, not every frame.
    m_gammaDirty = true;
    wlr_output_schedule_frame(m_output);
  }

  void Output::onFrame(Output* self, void* /*data*/) {
    if (!self->holdForLateLatch()) {
      self->runFrame();
    }
  }

#ifdef ANDROMEDA_TEST_IPC
  bool Output::holdForRecorder() {
    constexpr uint64_t kMostNs = 50'000'000; // one that stands still does not stop the display
    const uint64_t now = monotonicNsec();
    if (!m_frameTimes || !m_recorderReady || m_recorderReady()) {
      m_heldSinceNs = 0;
      return false;
    }
    if (m_heldSinceNs == 0) {
      m_heldSinceNs = now;
    } else if (now - m_heldSinceNs > kMostNs) {
      return false;
    }
    armFrameRetry(1);
    return true;
  }
#endif

  bool Output::frameDoneRoundDue(uint64_t nowNs, bool tearing) {
    return m_frameDoneRounds.send(latestVblankNs(nowNs, m_lastPresentNs, m_refreshNs), m_refreshNs, tearing);
  }

  uint64_t Output::refreshStartNs(uint64_t nowNs) const {
    const uint64_t vblankNs = latestVblankNs(nowNs, m_lastPresentNs, m_refreshNs);
    return vblankNs != 0 ? vblankNs : nowNs;
  }

  void Output::runFrame() {
    m_stallProbe.frameStart();
    handleFrame();
    if (const std::optional<std::string> stall = m_stallProbe.frameEnd(250.0)) {
      kLog.warn("output '{}': {}", m_output->name, *stall);
    }
  }

  wlr_surface* Output::scannedOutSurface() const {
    wlr_scene_buffer* buffer = m_sceneOutput != nullptr ? wlr_scene_output_direct_scanout_buffer(m_sceneOutput) : nullptr;
    wlr_scene_surface* sceneSurface = buffer != nullptr ? wlr_scene_surface_try_from_buffer(buffer) : nullptr;
    return sceneSurface != nullptr ? sceneSurface->surface : nullptr;
  }

  bool Output::holdForLateLatch() {
    // ANDROMEDA_LATE_LATCH=0: never hold, for the with/without measurement.
    static const bool kOff = [] {
      const char* value = std::getenv("ANDROMEDA_LATE_LATCH");
      return value != nullptr && std::string_view(value) == "0";
    }();
    // Only a frame that is a fullscreen client's buffer alone, unrendered: a composited frame needs its own time before
    // the vblank.
    // m_refreshNs is 0 under variable refresh, where a frame shows as soon as it is ready.
    wlr_surface* surface = !kOff && m_refreshNs != 0 && m_builtScanout->active ? scannedOutSurface() : nullptr;
    const std::optional<LatchWindow> window = surface != nullptr ? m_content->latchWindow(surface) : std::nullopt;
    if (!window || !window->ownsSurface) {
      m_lateLatch.reset();
      endLateLatchWait();
      return false;
    }
    const uint64_t nowNs = monotonicNsec();
    // The loop was busy past the timer, and this event came first.
    if (m_lateLatchWait == LateLatchWait::Callbacks && nowNs >= m_lateLatchTimer.at()) {
      sendHeldCallbacks();
    }
    m_lateLatch.observe(surface, window->frames, nowNs, m_refreshNs);
    const bool busy = m_frameState != FrameState::Idle || m_model.session.locked() || m_vrrPending || m_gammaDirty
        || m_mirrorSource != nullptr || m_hdrTransition.pending(m_output->enabled, hdrRequested())
        || m_model.animation.activeFor(this) || externalRenderLocks() > 0 || tearingRequested()
        || !outputFrameAllowed(m_model.session.stopping(), m_model.device.session());
    // A layout that changed on this output since the scanned-out frame, or a buffer of another kind, may need drawing:
    // that frame cannot wait. A change nobody sees here waits: its own commit would take the refresh from the client.
    const wlr_scene_buffer* scanned = wlr_scene_output_direct_scanout_buffer(m_sceneOutput);
    const bool samePlainScanout = m_plainScanout.has_value() && m_plainScanout == plainScanoutOf(scanned);
    const LateLatch::Plan plan =
        m_lateLatch.plan(nowNs, busy || !samePlainScanout ? 0 : m_lastPresentNs, clientWaitsForUs(surface));
    switch (plan.take) {
    case LateLatch::Take::Now:
      endLateLatchWait();
      return false;
    case LateLatch::Take::Early:
      if (armLateLatch(LateLatchWait::Callbacks, plan.atNs)) {
        m_heldRoundVblankNs = latestVblankNs(nowNs, m_lastPresentNs, m_refreshNs);
      }
      return false;
    case LateLatch::Take::Hold:
      return armLateLatch(LateLatchWait::Frame, plan.atNs);
    }
    return false;
  }

  bool Output::armLateLatch(LateLatchWait wait, uint64_t untilNs) {
    const bool set = m_lateLatchTimer.set(wl_display_get_event_loop(m_model.device.display()), untilNs);
    m_lateLatchWait = set ? wait : LateLatchWait::None;
    return set;
  }

  void Output::endLateLatchWait() {
    if (m_lateLatchWait != LateLatchWait::Callbacks) {
      armLateLatch(LateLatchWait::None, 0);
    } else if (m_frameState == FrameState::Idle) {
      sendHeldCallbacks();
    }
  }

  bool Output::clientWaitsForUs(const wlr_surface* surface) const {
    const FifoManager* fifo = m_model.protocols.fifo.get();
    return !wl_list_empty(&surface->current.frame_callback_list) || (fifo != nullptr && fifo->barred(surface));
  }

  void Output::onLateLatch(void* data) {
    auto* self = static_cast<Output*>(data);
    if (self->m_lateLatchWait == LateLatchWait::Callbacks) {
      self->sendHeldCallbacks();
      return;
    }
    self->m_lateLatchWait = LateLatchWait::None;
    ++self->m_lateLatchFrames;
    wlr_surface* surface = self->scannedOutSurface();
    if (const auto window = surface != nullptr ? self->m_content->latchWindow(surface) : std::nullopt) {
      self->m_lateLatch.observe(surface, window->frames, monotonicNsec(), self->m_refreshNs);
    }
    self->runFrame();
  }

  void Output::sendHeldCallbacks() {
    armLateLatch(LateLatchWait::None, 0);
    if (m_frameDoneRounds.send(m_heldRoundVblankNs, m_refreshNs, false)) {
      timespec now{};
      clock_gettime(CLOCK_MONOTONIC, &now);
      const FrameLimit::SkipHeld skipHeld;
      wlr_scene_output_send_frame_done(m_sceneOutput, &now);
      wl_display_flush_clients(m_model.device.display());
    } else {
      requestTick();
    }
    releaseLatched();
  }

  void Output::releaseLatched() {
    if (FifoManager* fifo = m_model.protocols.fifo.get()) {
      fifo->latched(m_output);
    }
    if (CommitTimingManager* commitTiming = m_model.protocols.commitTiming.get()) {
      commitTiming->releaseReady();
    }
  }

  void Output::backgroundMapped() {
    // The wallpaper maps with its first decoded frame (an unmapped surface already updates the background tree): give
    // the bar 300 ms to join, then cross.
    advanceHeldFrame(HeldFrameEvent::WallpaperMapped);
  }

  int Output::onHeldFrameTimer(void* data) {
    auto* self = static_cast<Output*>(data);
    // A desktop that shows nothing yet is a black screen: the login picture waits for the bar or the wallpaper. It ends
    // in the end, because a session whose shell never starts must not look like a login screen that ignores its keys.
    if (!greeterMode() && self->m_content->showsNothing() && self->m_heldFrameLooks < kHeldFrameLooks) {
      ++self->m_heldFrameLooks;
      wl_event_source_timer_update(self->m_heldFrameTimer, kHeldFrameLookMs);
      return 0;
    }
    self->advanceHeldFrame(
        self->greeterShowsNothing() ? HeldFrameEvent::TimerFiredGreeterEmpty : HeldFrameEvent::TimerFired
    );
    return 0;
  }

  bool Output::greeterShowsNothing() const { return greeterMode() && m_content->showsNothing(); }

  void Output::advanceHeldFrame(HeldFrameEvent event) {
    const std::optional<HeldFrameStep> next = heldFrameNext(m_heldFramePhase, event);
    if (!next.has_value()) {
      return;
    }
    const bool covered = holdsLoginPicture();
    m_heldFramePhase = next->phase;
    if (next->timer == HeldFrameTimer::Rearm) {
      wl_event_source_timer_update(m_heldFrameTimer, 300);
    } else if (next->timer == HeldFrameTimer::Remove) {
      wl_event_source_remove(m_heldFrameTimer);
      m_heldFrameTimer = nullptr;
    }
    if (m_heldFramePhase == HeldFramePhase::Crossing) {
      m_heldFrame->release(config().appearance.reduceMotion);
      m_heldFrameStepMs.reset();
      wlr_output_schedule_frame(m_output);
    } else if (m_heldFramePhase == HeldFramePhase::Gone) {
      m_heldFrame.reset();
    }
    // An output that drops its picture while it is made is not one of the screens yet.
    const auto isThis = [this](const auto& screen) { return screen.get() == this; };
    if (covered && !holdsLoginPicture() && std::ranges::any_of(m_model.ports.screens->all(), isThis)) {
      m_model.ports.events->loginPictureLeft();
    }
  }

  bool Output::themeCapturing() const noexcept { return themeFreezeUnanswered(m_freeze->phase()); }

  void Output::onThemeFreeze(uint32_t serial) {
    // A mirror shows its source's committed frame, held frame included. An HDR frame is PQ-encoded, and the scene
    // would encode its copy a second time.
    if (!m_output->enabled || m_mirrorSource != nullptr || hdrActive()) {
      return;
    }
    m_freeze->themeFreeze(serial);
  }

  void Output::onThemeThaw(uint32_t serial) { m_freeze->themeThaw(serial); }

  void Output::stepHeldFrame(double nowMsec) {
    if (m_heldFramePhase != HeldFramePhase::Crossing) {
      return;
    }
    if (m_heldFrame->step(crossStep(m_heldFrameStepMs, nowMsec))) {
      wlr_output_schedule_frame(m_output);
    } else {
      advanceHeldFrame(HeldFrameEvent::CrossSettled);
    }
  }

  void Output::onRequestState(Output* self, void* data) {
    self->handleRequestState(data);
  }

  void Output::onPresent(Output* self, void* data) {
    self->handlePresent(data);
  }

  void Output::onDestroy(Output* self, void* /*data*/) {
    self->handleDestroy();
  }

  int Output::onBackdropTimer(void* data) {
    auto* self = static_cast<Output*>(data);
    self->m_backdropDue.reset();
    self->pollBackdrops();
    return 0;
  }

  void Output::refreshPointerOnHitChange() {
    const uint64_t serial = wlr_scene_hit_serial(m_model.layers.scene());
    if (serial != m_pointerSceneSerial && m_model.ports.pointer->refreshPointerContents(this)) {
      m_pointerSceneSerial = serial;
    }
  }

  void Output::pollBackdropsIn(int ms) {
    const auto due = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    if (m_backdropTimer != nullptr && (!m_backdropDue || due < *m_backdropDue)) {
      wl_event_source_timer_update(m_backdropTimer, ms);
      m_backdropDue = due;
    }
  }

  void Output::pollBackdrops() {
    int recheckMs = 0;
    const auto soonest = [&recheckMs](int ms) { recheckMs = ms > 0 && (recheckMs == 0 || ms < recheckMs) ? ms : recheckMs; };
    soonest(m_content->pollBackdrops());
    soonest(m_model.ports.lock->pollBackdrops(*this));
    if (recheckMs > 0) {
      pollBackdropsIn(recheckMs);
    }
  }

  int Output::onFrameRetryTimer(void* data) {
    auto* self = static_cast<Output*>(data);
    self->m_frameRetryArmed = false;
    if (outputFrameAllowed(self->m_model.session.stopping(), self->m_model.device.session())) {
      wlr_output_schedule_frame(self->m_output);
    }
    return 0;
  }

  void Output::submitEnded(bool dirty) {
    const bool tickWanted = std::exchange(m_tickWanted, false);
    if (dirty) {
      wlr_output_schedule_frame(m_output);
    } else if (tickWanted) {
      requestTick();
    }
  }

  // A page flip, an idle frame or the retry after a failed commit brings the next frame event by itself.
  bool Output::tickDue() const {
    return m_output->enabled
        && !m_output->frame_pending
        && m_output->idle_frame == nullptr
        && !m_frameRetryArmed
        && outputFrameAllowed(m_model.session.stopping(), m_model.device.session());
  }

  void Output::requestTick() {
    m_model.animation.wake();
    if (m_frameState != FrameState::Idle) {
      m_tickWanted = true;
      return;
    }
    if (m_tickArmed || !tickDue()) {
      return;
    }
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    const uint64_t nowNs = static_cast<uint64_t>(now.tv_sec) * 1'000'000'000 + static_cast<uint64_t>(now.tv_nsec);
    constexpr uint64_t kUnknownRefreshNs = 16'666'667;
    const uint64_t refreshNs = m_refreshNs != 0 ? m_refreshNs
        : m_output->refresh > 0                 ? 1'000'000'000'000 / static_cast<uint64_t>(m_output->refresh)
                                                : kUnknownRefreshNs;
    const uint64_t delayNs = tickDelayNs(nowNs, m_lastFrameNs, m_lastPresentNs, refreshNs);
    if (delayNs == 0) {
      m_output->idle_frame = wl_event_loop_add_idle(m_output->event_loop, onTickIdle, m_output);
      return;
    }
    if (m_tickTimer == nullptr) {
      m_tickTimer = wl_event_loop_add_timer(m_output->event_loop, onTickTimer, this);
    }
    // Rounded up: an event before the vblank would sample the motion of the vblank before it again.
    wl_event_source_timer_update(m_tickTimer, static_cast<int>((delayNs + 999'999) / 1'000'000));
    m_tickArmed = true;
  }

  void Output::onTickIdle(void* data) {
    auto* output = static_cast<wlr_output*>(data);
    output->idle_frame = nullptr;
    if (!output->frame_pending) {
      wlr_output_send_frame(output);
    }
  }

  int Output::onTickTimer(void* data) {
    auto* self = static_cast<Output*>(data);
    self->m_tickArmed = false;
    if (self->m_frameState != FrameState::Idle) {
      self->m_tickWanted = true;
    } else if (self->tickDue()) {
      wlr_output_send_frame(self->m_output);
    }
    return 0;
  }

  namespace {
    // Opaque black ARGB8888 pixels in memory: what a capture gets when its redacted copy cannot be drawn.
    struct BlackBuffer {
      wlr_buffer base{};
      std::vector<uint32_t> pixels;
    };

    void blackBufferDestroy(wlr_buffer* buffer) {
      BlackBuffer* self = wl_container_of(buffer, self, base);
      wlr_buffer_finish(buffer);
      delete self;
    }

    bool blackBufferBeginAccess(wlr_buffer* buffer, uint32_t /*flags*/, void** data, uint32_t* format, size_t* stride) {
      BlackBuffer* self = wl_container_of(buffer, self, base);
      *data = self->pixels.data();
      *format = DRM_FORMAT_ARGB8888;
      *stride = static_cast<size_t>(buffer->width) * sizeof(uint32_t);
      return true;
    }

    void blackBufferEndAccess(wlr_buffer* /*buffer*/) {}

    const wlr_buffer_impl kBlackBufferImpl = {
        .destroy = blackBufferDestroy,
        .get_dmabuf = nullptr,
        .get_shm = nullptr,
        .begin_data_ptr_access = blackBufferBeginAccess,
        .end_data_ptr_access = blackBufferEndAccess,
    };

  } // namespace

  wlr_buffer* Output::lockedBlackBuffer(int width, int height) {
    if (m_blackFrame != nullptr && (m_blackFrame->width != width || m_blackFrame->height != height)) {
      wlr_buffer_unlock(std::exchange(m_blackFrame, nullptr));
    }
    if (m_blackFrame == nullptr) {
      constexpr uint32_t kOpaqueBlack = 0xFF000000U;
      auto* buffer = new BlackBuffer{
          .base = {},
          .pixels = std::vector<uint32_t>(static_cast<size_t>(width) * static_cast<size_t>(height), kOpaqueBlack),
      };
      wlr_buffer_init(&buffer->base, &kBlackBufferImpl, width, height);
      wlr_buffer_lock(&buffer->base);
      wlr_buffer_drop(&buffer->base);
      m_blackFrame = &buffer->base;
    }
    return wlr_buffer_lock(m_blackFrame);
  }

  Output::CaptureRedaction::CaptureRedaction(Output& output, const wlr_output_state& state, const ZoomFrame* zoom)
      : m_output(output), m_zoom(zoom) {
    if ((state.committed & WLR_OUTPUT_STATE_BUFFER) == 0 || state.buffer == nullptr) {
      return;
    }
    m_buffer = state.buffer;
    m_first.notify = onFirst;
    wl_list_insert(&output.m_output->events.commit.listener_list, &m_first.link);
    m_last.notify = onLast;
    wl_signal_add(&output.m_output->events.commit, &m_last);
  }

  Output::CaptureRedaction::~CaptureRedaction() {
    if (m_buffer == nullptr) {
      return;
    }
    wl_list_remove(&m_first.link);
    wl_list_remove(&m_last.link);
    if (m_redacted != nullptr) {
      wlr_buffer_unlock(m_redacted);
    }
  }

  // The event's state is wlr_output_commit_state's own copy of the caller's state, read after the signal only to
  // unlock a back buffer wlroots allocated itself; m_buffer equality rules that case out.
  void Output::CaptureRedaction::onFirst(wl_listener* listener, void* data) {
    CaptureRedaction* self = wl_container_of(listener, self, m_first);
    auto* state = const_cast<wlr_output_state*>(static_cast<wlr_output_event_commit*>(data)->state);
    if ((state->committed & WLR_OUTPUT_STATE_BUFFER) == 0 || state->buffer != self->m_buffer
        || self->m_redacted != nullptr) {
      return;
    }
    // The capture copies read the redacted buffer after this draw on the GPU, so main never waits for it. Away, a
    // deferred draw would record GL while the render thread holds the context.
    wlr_renderer* renderer = self->m_output.m_model.device.renderer();
    const bool defer = fx_renderer_context_home(renderer);
    fx_renderer_defer_submits(renderer, defer);
    self->m_redacted = self->m_output.redactedCaptureFrame(state->buffer, self->m_zoom);
    fx_renderer_defer_submits(renderer, false);
    if (self->m_redacted != nullptr) {
      state->buffer = self->m_redacted;
    }
  }

  void Output::CaptureRedaction::onLast(wl_listener* listener, void* data) {
    CaptureRedaction* self = wl_container_of(listener, self, m_last);
    auto* state = const_cast<wlr_output_state*>(static_cast<wlr_output_event_commit*>(data)->state);
    if (self->m_redacted != nullptr && state->buffer == self->m_redacted) {
      state->buffer = self->m_buffer;
      wlr_buffer_unlock(std::exchange(self->m_redacted, nullptr));
    }
  }

  Output::SceneCommit::SceneCommit(
      Output& output, const wlr_output_state& state, bool grouped, const ZoomFrame* zoom
  )
      : m_output(output), m_redaction(output, state, zoom), m_grouped(grouped) {
    if ((state.committed & WLR_OUTPUT_STATE_BUFFER) == 0 || state.buffer == nullptr) {
      return;
    }
    // The submitted state owns the buffer for this scope. Snapshot the decision before commit callbacks can change
    // the scene, and avoid attributing a later cursor or metadata commit to an earlier failed scene build.
    m_buffer = state.buffer;
    m_state = output.builtDirectScanout();
    if (wlr_scene_output_direct_scanout_status(output.m_sceneOutput) == WLR_SCENE_DIRECT_SCANOUT_ACTIVE) {
      m_plain = output.plainScanoutOf(wlr_scene_output_direct_scanout_buffer(output.m_sceneOutput));
    }
    // Unknown until the backend takes this frame.
    output.m_plainScanout.reset();
    m_commit.connect(&output.m_output->events.commit, this, onCommit);
  }

  std::optional<Output::PlainScanout> Output::plainScanoutOf(const wlr_scene_buffer* buffer) const {
    wlr_dmabuf_attributes dmabuf{};
    if (buffer == nullptr || !wlr_scene_buffer_get_plane_dmabuf(buffer, &dmabuf)) {
      return std::nullopt;
    }
    return PlainScanout{
        .layoutSerial = wlr_scene_output_layout_serial(m_sceneOutput),
        .format = dmabuf.format,
        .modifier = dmabuf.modifier,
        .width = dmabuf.width,
        .height = dmabuf.height,
    };
  }

  Output::SceneCommit::~SceneCommit() = default;

  void Output::SceneCommit::onCommit(SceneCommit* self, void* data) {
    const auto* event = static_cast<wlr_output_event_commit*>(data);
    if ((event->state->committed & WLR_OUTPUT_STATE_BUFFER) == 0 || event->state->buffer != self->m_buffer) {
      return;
    }
    if (self->m_counted) {
      self->m_output.absorbGroupedCommit(event->output->commit_seq);
      return;
    }
    self->m_output.recordDirectScanout(*self->m_state, event->output->commit_seq);
    self->m_output.m_plainScanout = self->m_plain;
    self->m_counted = true;
    if (self->m_grouped) {
      return;
    }
    // A synchronous backend attempt can account for this built buffer only once.
    self->m_commit.disconnect();
  }

  namespace {

    // The box around a perspective card, from its node's corner: the scene stores the homography that way.
    wlr_box cardBox(const wlr_scene_buffer_perspective& card) {
      const float* h = card.homography;
      double x0 = std::numeric_limits<double>::max();
      double y0 = x0;
      double x1 = std::numeric_limits<double>::lowest();
      double y1 = x1;
      for (const auto& [u, v] : {std::pair{0, 0}, std::pair{1, 0}, std::pair{1, 1}, std::pair{0, 1}}) {
        const double w = (h[6] * u) + (h[7] * v) + h[8];
        const double x = ((h[0] * u) + (h[1] * v) + h[2]) / w;
        const double y = ((h[3] * u) + (h[4] * v) + h[5]) / w;
        x0 = std::min(x0, x);
        y0 = std::min(y0, y);
        x1 = std::max(x1, x);
        y1 = std::max(y1, y);
      }
      const int left = static_cast<int>(std::floor(x0));
      const int top = static_cast<int>(std::floor(y0));
      return {left, top, static_cast<int>(std::ceil(x1)) - left, static_cast<int>(std::ceil(y1)) - top};
    }

  } // namespace

  std::vector<wlr_box> Output::secureFrameBoxes(const DskSurfaceManager& dsk, const ZoomFrame* zoom) const {
    struct Collect {
      const DskSurfaceManager* dsk;
      int x;
      int y;
      std::vector<wlr_box> boxes;
    };
    Collect collect{.dsk = &dsk, .x = m_sceneOutput->x, .y = m_sceneOutput->y, .boxes = {}};
    wlr_scene_output_for_each_buffer(
        m_sceneOutput,
        [](wlr_scene_buffer* buffer, int lx, int ly, void* data) {
          auto* collect = static_cast<Collect*>(data);
          wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
          const bool secure = sceneSurface != nullptr ? collect->dsk->secureTree(sceneSurface->surface)
                                                      : collect->dsk->secureCopy(buffer);
          if (!secure) {
            return;
          }
          if (buffer->has_perspective) {
            const wlr_box card = cardBox(buffer->perspective);
            collect->boxes.push_back({lx + card.x - collect->x, ly + card.y - collect->y, card.width, card.height});
            return;
          }
          int width = buffer->dst_width;
          int height = buffer->dst_height;
          if (width <= 0 || height <= 0) {
            if (sceneSurface != nullptr) {
              width = sceneSurface->surface->current.width;
              height = sceneSurface->surface->current.height;
            } else if (buffer->buffer != nullptr) {
              const bool swapped = (buffer->transform & WL_OUTPUT_TRANSFORM_90) != 0;
              width = swapped ? buffer->buffer->height : buffer->buffer->width;
              height = swapped ? buffer->buffer->width : buffer->buffer->height;
            }
          }
          collect->boxes.push_back({lx - collect->x, ly - collect->y, width, height});
        },
        &collect
    );
    std::vector<wlr_box> pixels;
    pixels.reserve(collect.boxes.size());
    for (const wlr_box& box : collect.boxes) {
      // A lens leaves the rest of the frame as it is.
      if (zoom == nullptr || zoom->lens) {
        pixels.push_back(framePixels(box, nullptr));
      }
      if (zoom != nullptr) {
        pixels.push_back(framePixels(box, &zoom->placement));
      }
    }
    return pixels;
  }

  wlr_box Output::framePixels(const wlr_box& box, const ZoomPlacement* view) const {
    int transformedWidth = 0;
    int transformedHeight = 0;
    wlr_output_transformed_resolution(m_output, &transformedWidth, &transformedHeight);
    const double scale = m_output->scale;
    // The magnifier draws its source `magnify` times larger into its destination, with bilinear filtering: a pixel up
    // to `magnify` past a box edge still blends the box's content.
    const double magnify = view != nullptr ? view->dest.width / view->source.width : 1.0;
    const int pad = view != nullptr ? static_cast<int>(std::ceil(magnify)) : 0;
    const double x = view != nullptr ? view->dest.x + ((box.x - view->source.x) * magnify) : box.x;
    const double y = view != nullptr ? view->dest.y + ((box.y - view->source.y) * magnify) : box.y;
    const int x0 = static_cast<int>(std::floor(x * scale)) - pad;
    const int y0 = static_cast<int>(std::floor(y * scale)) - pad;
    const wlr_box scaled{
        .x = x0,
        .y = y0,
        .width = static_cast<int>(std::ceil((x + (box.width * magnify)) * scale)) + pad - x0,
        .height = static_cast<int>(std::ceil((y + (box.height * magnify)) * scale)) + pad - y0,
    };
    wlr_box transformed{};
    wlr_box_transform(
        &transformed, &scaled, wlr_output_transform_invert(m_output->transform), transformedWidth, transformedHeight
    );
    return transformed;
  }

  Output::FrameSample Output::sampleLastFrame(fx_backdrop_probe* probe, const wlr_box& box) const {
    // An HDR frame holds PQ values, which do not read as brightness.
    if (m_lastFrame == nullptr || !m_output->enabled || hdrActive()) {
      return FrameSample::None;
    }
    if (!fx_renderer_context_home(m_model.device.renderer())) {
      return FrameSample::Busy;
    }
    const wlr_box pixels = framePixels(
        {box.x - m_sceneOutput->x, box.y - m_sceneOutput->y, box.width, box.height},
        m_lastFrameView ? &*m_lastFrameView : nullptr
    );
    if (!wlr_scene_output_picture_holds(m_sceneOutput, &pixels)) {
      return FrameSample::Busy;
    }
    wlr_texture* texture = fx_texture_from_buffer_as_shown(m_model.device.renderer(), m_lastFrame);
    if (texture == nullptr) {
      return FrameSample::None;
    }
    const bool started = fx_backdrop_probe_sample(probe, texture, &pixels);
    wlr_texture_destroy(texture);
    return started ? FrameSample::Started : FrameSample::None;
  }

  bool Output::paintRedacted(wlr_buffer* frame, wlr_buffer* copy, const std::vector<wlr_box>& boxes) const {
    wlr_texture* texture = wlr_texture_from_buffer(m_model.device.renderer(), frame);
    wlr_render_pass* pass =
        texture != nullptr ? wlr_renderer_begin_buffer_pass(m_model.device.renderer(), copy, nullptr) : nullptr;
    bool ok = pass != nullptr;
    if (ok) {
      wlr_render_texture_options image{};
      image.texture = texture;
      image.dst_box = {.x = 0, .y = 0, .width = frame->width, .height = frame->height};
      image.blend_mode = WLR_RENDER_BLEND_MODE_NONE;
      wlr_render_pass_add_texture(pass, &image);
      for (const wlr_box& box : boxes) {
        wlr_render_rect_options black{};
        black.box = box;
        black.color = {.r = 0.0F, .g = 0.0F, .b = 0.0F, .a = 1.0F};
        black.blend_mode = WLR_RENDER_BLEND_MODE_NONE;
        wlr_render_pass_add_rect(pass, &black);
      }
      ok = wlr_render_pass_submit(pass);
    }
    if (texture != nullptr) {
      wlr_texture_destroy(texture);
    }
    return ok;
  }

  wlr_buffer* Output::redactFrame(wlr_buffer* frame, const std::vector<wlr_box>& boxes) {
    wlr_buffer* copy = fx_renderer_acquire_redact_buffer(m_output, frame->width, frame->height);
    if (copy != nullptr && paintRedacted(frame, copy, boxes)) {
      return copy;
    }
    kLog.error("output '{}': failed to redact a secure surface from a capture; the capture gets black", m_output->name);
    if (copy != nullptr) {
      wlr_buffer_unlock(copy);
    }
    return lockedBlackBuffer(frame->width, frame->height);
  }

  bool Output::captureExclusionWanted() const {
    const DskSurfaceManager* dsk = m_model.protocols.dskSurfaces.get();
    // A locked session's captures are black anyway.
    if (dsk == nullptr || m_model.session.locked()) {
      return false;
    }
    // A client's surface, or a node of our own: the lock screen's last frame as it fades.
    if (dsk->captureExcluded().empty() && !wlr_scene_any_capture_excluded()) {
      return false;
    }
    return stillCapturingPhase(m_freeze->phase())
        || m_model.ports.activity->outputCaptureListening(m_output)
        || std::ranges::any_of(m_model.ports.screens->all(), [this](const auto& output) {
             return output->m_mirrorSource == this && m_model.ports.activity->outputCaptureListening(output->m_output);
           });
  }

  bool Output::prepareCaptureExclusion() {
    const bool wanted = captureExclusionWanted();
    if (wanted) {
      // A surface may have got its scene tree since it asked.
      m_model.ports.activity->syncCaptureExclusion();
    }
    return wanted;
  }

  void Output::noteCaptureExclusion(bool asked) {
    m_exclusion = asked ? std::optional(wlr_scene_output_capture_exclusion(m_sceneOutput)) : std::nullopt;
  }

  wlr_buffer* Output::redactedCaptureFrame(wlr_buffer* frame, const ZoomFrame* zoom) {
    if (!m_model.ports.activity->outputCaptureListening(m_output)) {
      return nullptr;
    }
    // Locked: no capture sees the desktop or the lock surface; running captures get black frames until unlock.
    if (m_model.session.locked()) {
      return lockedBlackBuffer(frame->width, frame->height);
    }
    // Captures show the screen unmagnified.
    wlr_buffer* plain = zoom != nullptr ? zoom->plain.get() : nullptr;
    const auto unredacted = [plain] { return plain != nullptr ? wlr_buffer_lock(plain) : nullptr; };
    const DskSurfaceManager* dsk = m_model.protocols.dskSurfaces.get();
    if (dsk == nullptr) {
      return unredacted();
    }
    const bool secureShown = dsk->anySecure();
    // Surfaces left out of captures show in no mirror's capture either, so ask about the screen that is shown.
    const Output& shown = m_mirrorSource != nullptr ? *m_mirrorSource : *this;
    const bool excluding = shown.captureExclusionWanted();
    if (!secureShown && !excluding) {
      return unredacted();
    }
    if (m_mirrorSource == nullptr) {
      if (excluding && m_exclusion.value_or(WLR_SCENE_CAPTURE_EXCLUSION_FAILED) == WLR_SCENE_CAPTURE_EXCLUSION_FAILED) {
        return lockedBlackBuffer(frame->width, frame->height);
      }
      const std::vector<wlr_box> boxes = secureShown ? secureFrameBoxes(*dsk, nullptr) : std::vector<wlr_box>{};
      // The renderer reads a frame's capture copy for every other capture; an exported buffer needs it drawn.
      const bool drawCopy = excluding
          && m_exclusion == WLR_SCENE_CAPTURE_EXCLUSION_HIDDEN
          && m_model.ports.activity->outputExportPending(m_output);
      return boxes.empty() && !drawCopy ? unredacted() : redactFrame(plain != nullptr ? plain : frame, boxes);
    }
    Output& source = *m_mirrorSource;
    if (source.m_lastFrame == nullptr) {
      return excluding ? lockedBlackBuffer(frame->width, frame->height) : nullptr;
    }
    if ((secureShown && !source.m_lastFrameSecure) || (excluding && !source.m_lastFrameExclusion)) {
      // The source frame came before this capture listened, so it was not prepared for one: redraw the source.
      source.scheduleFullFrame();
      return lockedBlackBuffer(frame->width, frame->height);
    }
    if (excluding && source.m_lastFrameExclusion == WLR_SCENE_CAPTURE_EXCLUSION_FAILED) {
      return lockedBlackBuffer(frame->width, frame->height);
    }
    const std::vector<wlr_box> boxes = secureShown ? *source.m_lastFrameSecure : std::vector<wlr_box>{};
    // Without secure boxes the mirror's own frame will do, unless the source's captures read something else.
    if (boxes.empty() && !fx_buffer_has_capture_copy(m_model.device.renderer(), source.m_lastFrame)) {
      return nullptr;
    }
    // Draw the redacted source frame the way the mirror drew the real one.
    wlr_buffer* redactedSource =
        boxes.empty() ? wlr_buffer_lock(source.m_lastFrame) : source.redactFrame(source.m_lastFrame, boxes);
    wlr_buffer* copy = fx_renderer_acquire_redact_buffer(m_output, frame->width, frame->height);
    wlr_render_pass* pass =
        copy != nullptr ? wlr_renderer_begin_buffer_pass(m_model.device.renderer(), copy, nullptr) : nullptr;
    bool ok = pass != nullptr;
    if (ok) {
      wlr_texture* texture = wlr_texture_from_buffer(m_model.device.renderer(), redactedSource);
      drawMirrorFrame(pass, texture, source.m_output->transform, frame->width, frame->height, m_output->transform);
      ok = wlr_render_pass_submit(pass);
      if (texture != nullptr) {
        wlr_texture_destroy(texture);
      }
    }
    wlr_buffer_unlock(redactedSource);
    if (ok) {
      return copy;
    }
    kLog.error("output '{}': failed to redact a secure surface from a mirror capture; the capture gets black", m_output->name);
    if (copy != nullptr) {
      wlr_buffer_unlock(copy);
    }
    return lockedBlackBuffer(frame->width, frame->height);
  }

  const char* Output::overlayRefusal() const {
    return m_sceneOutput != nullptr ? wlr_scene_output_overlay_refusal(m_sceneOutput) : nullptr;
  }

  std::shared_ptr<const DirectScanoutState> Output::builtDirectScanout() {
    const wlr_scene_direct_scanout_status status = wlr_scene_output_direct_scanout_status(m_sceneOutput);
    // On an overlay plane the window still reaches the display uncopied; only the surfaces above it composite.
    const bool active = status == WLR_SCENE_DIRECT_SCANOUT_ACTIVE || status == WLR_SCENE_DIRECT_SCANOUT_OVERLAY;
    const std::string_view reason = directScanoutReason(status);
    WindowIdentity window;
    if (wlr_scene_buffer* buffer = wlr_scene_output_direct_scanout_buffer(m_sceneOutput)) {
      if (wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer)) {
        window = m_content->identityOf(sceneSurface->surface);
      }
    }
    const DirectScanoutState& last = *m_builtScanout;
    if (last.active != active
        || last.reason != reason
        || last.windowId != window.id
        || last.appId != window.app
        || last.title != window.title) {
      m_builtScanout = std::make_shared<const DirectScanoutState>(DirectScanoutState{
          .active = active,
          .reason = std::string(reason),
          .windowId = std::string(window.id),
          .appId = std::string(window.app),
          .title = std::string(window.title),
      });
    }
    return m_builtScanout;
  }

  void Output::recordDirectScanout(const DirectScanoutState& state, uint32_t commitSeq) {
    // Restarting the wait on every change settles only a state that held for the whole interval.
    const DirectScanoutTracker::Observation observation = m_directScanout.recordCommit(state, commitSeq);
    if (observation != DirectScanoutTracker::Observation::Unchanged && m_directScanoutTimer != nullptr) {
      const bool pending = observation == DirectScanoutTracker::Observation::Pending;
      wl_event_source_timer_update(m_directScanoutTimer, pending ? DirectScanoutTracker::kSettleMs : 0);
    }
  }

  int Output::onDirectScanoutTimer(void* data) {
    auto* self = static_cast<Output*>(data);
    if (!self->m_directScanout.settle()) {
      return 0;
    }
    const DirectScanoutState& state = self->m_directScanout.settled();
    if (self->m_directScanout.settledChangeIsNotable()) {
      if (state.active) {
        kLog.info(
            "output '{}': direct scanout on ({} \"{}\"{})", self->m_output->name,
            state.appId.empty() ? "unknown" : state.appId, Private{state.title},
            state.reason.empty() ? "" : ", overlay plane"
        );
      } else {
        const char* refusal = self->overlayRefusal();
        kLog.info(
            "output '{}': direct scanout off ({}{}{})", self->m_output->name, state.reason,
            refusal != nullptr ? "; overlay plane: " : "", refusal != nullptr ? refusal : ""
        );
      }
    }
    self->m_model.ports.events->outputsChanged();
    return 0;
  }

  void Output::armFrameRetry(int delayMs) {
    if (m_frameRetryTimer != nullptr && outputFrameAllowed(m_model.session.stopping(), m_model.device.session())) {
      wl_event_source_timer_update(m_frameRetryTimer, delayMs);
      m_frameRetryArmed = true;
    }
  }

  int Output::onEffectFrameTimer(void* data) {
    auto* output = static_cast<Output*>(data);
    output->m_effectFrameArmed = false;
    output->m_effectFrameDue = true;
    wlr_output_schedule_frame(output->m_output);
    return 0;
  }

  void Output::armEffectFrame(uint64_t nowMsec) {
    const uint64_t delay = effectFrameDelayMs(config().effects.maxFps, nowMsec, m_lastEffectFrameMsec);
    if (delay == 0) {
      disarmEffectFrame();
      m_effectFrameDue = true;
      wlr_output_schedule_frame(m_output);
      return;
    }
    if (m_effectFrameArmed) {
      return;
    }
    if (m_effectFrameTimer == nullptr) {
      m_effectFrameTimer =
          wl_event_loop_add_timer(wl_display_get_event_loop(m_model.device.display()), onEffectFrameTimer, this);
    }
    wl_event_source_timer_update(m_effectFrameTimer, static_cast<int>(delay));
    m_effectFrameArmed = true;
  }

  void Output::disarmEffectFrame() {
    if (m_effectFrameArmed) {
      wl_event_source_timer_update(m_effectFrameTimer, 0);
      m_effectFrameArmed = false;
    }
  }

  void Output::applyMode(int width, int height, int refreshMHz) {
    if (width <= 0 || height <= 0) {
      return;
    }
    // A commit in flight would fail this one (a new output is not enabled until its configured state commits).
    if (m_configuredCommit.requestMode({.width = width, .height = height, .refreshMHz = refreshMHz})) {
      return;
    }

    wlr_output_state state{};
    wlr_output_state_init(&state);
    wlr_output_state_set_custom_mode(&state, width, height, refreshMHz);
    if (!wlr_output_commit_state(m_output, &state)) {
      wlr_log(WLR_ERROR, "failed to commit output mode %dx%d for '%s'", width, height, m_output->name);
    } else {
      // Mode changes can drop the DRM gamma LUT; re-apply on the next frame.
      m_gammaDirty = true;
      updateHdrAvailability();
      m_model.ports.color->updatePreferredDescriptions();
    }
    wlr_output_state_finish(&state);
    m_mirrorDirty = true;
    markDirty(Dirty::LayerArrange | Dirty::Banner | Dirty::Backdrop);
    if (m_model.session.locked()) {
      m_model.layers.updateLockBlank();
    }
    m_model.ports.lock->handleOutputStateChanged(*this);
    wlr_output_schedule_frame(m_output);
  }

  void Output::requestFrame() {
    m_model.animation.wake();
    if (m_output->enabled && outputFrameAllowed(m_model.session.stopping(), m_model.device.session())) {
      wlr_output_schedule_frame(m_output);
    }
  }

  void Output::requestFrameOn(wlr_output* output) {
    if (auto* owner = static_cast<Output*>(output->data)) {
      owner->requestFrame();
    } else {
      wlr_output_schedule_frame(output);
    }
  }

  void Output::requestTickOn(wlr_output* output) {
    if (auto* owner = static_cast<Output*>(output->data)) {
      owner->requestTick();
    } else {
      wlr_output_schedule_frame(output);
    }
  }

  uint64_t Output::frameForTargetOf(const wlr_surface* surface, uint64_t targetNs, uint64_t nowNs) {
    const Output* owner = nullptr;
    int outputs = 0;
    const wlr_surface_output* entry;
    wl_list_for_each(entry, &surface->current_outputs, link) {
      ++outputs;
      if (owner == nullptr) {
        owner = static_cast<const Output*>(entry->output->data);
      }
    }
    if (outputs > 1 && owner != nullptr && owner->m_sceneOutput != nullptr) {
      const wlr_output* pacing = surfacePacingOutput(owner->m_sceneOutput->scene, surface);
      owner = pacing != nullptr ? static_cast<const Output*>(pacing->data) : nullptr;
    }
    if (owner == nullptr) {
      return targetNs;
    }
    return frameForTargetNs(
        targetNs, nowNs, owner->m_lastPresentNs, owner->m_refreshNs, LateLatch::kStale, owner->m_flipNs
    );
  }

  void Output::scheduleFullFrame() {
    m_mirrorDirty = true;
    wlr_damage_ring_add_whole(&m_sceneOutput->damage_ring);
    wlr_output_schedule_frame(m_output);
  }

  void Output::noteResume() {
    m_presentsAtResume = m_presentCount;
    if (m_output->enabled && !m_dpmsOff) {
      scheduleFullFrame();
    }
  }

  std::optional<std::string> Output::resumeStall() const {
    if (!m_output->enabled || m_dpmsOff || m_presentCount != m_presentsAtResume) {
      return std::nullopt;
    }
    constexpr std::array<std::string_view, 4> kStates{"idle", "waiting-context", "submitting", "submitting-dirty"};
    return std::format(
        "frame_state={} frame_pending={} needs_frame={}", kStates[static_cast<size_t>(m_frameState)],
        m_output->frame_pending, m_output->needs_frame
    );
  }

  bool Output::restartFlips() {
    // A frame in the render thread has no flip to lose, and its context may be held: it ends by itself or not at all.
    if (!m_output->enabled || dpmsOff() || m_frameState != FrameState::Idle || !m_output->frame_pending) {
      return false;
    }
    // Off and on: the driver drops the flip that never came with the pipe, and the modeset brings a new one.
    return setSleepDark(true) && setSleepDark(false);
  }

  void Output::markDirty(Dirty what) {
    m_dirty |= what;
    m_model.animation.wake();
    wlr_output_schedule_frame(m_output);
  }

  void Output::flushLayerArrange() {
    if (desktopEnabled() && m_output->enabled && has(m_dirty, Dirty::LayerArrange)) {
      m_dirty = static_cast<Dirty>(static_cast<uint32_t>(m_dirty) & ~static_cast<uint32_t>(Dirty::LayerArrange));
      arrangeLayers();
    }
  }

  void Output::flushDirty() {
    ANDROMEDA_ZONE("Output::flushDirty");
    // Server-wide chrome is recorded on the Server and flushed by whichever
    // output frames first; each of these is idempotent and cheap.
    Dirty pending = m_dirty | m_model.ports.overlay->takeDirty();
    m_dirty = Dirty::None;
    // Order matters: exclusive zones define the usable area, the layout fills
    // it, and the chrome sits over the result.
    if (has(pending, Dirty::LayerArrange)) {
      arrangeLayers();
      // Changing the usable area makes the layout stale, so arrangeLayers marks it, after this set was taken. Take
      // again rather than let that wait a frame; the same holds for anything a later step records for a step further
      // down.
      pending |= m_dirty;
      m_dirty = Dirty::None;
    }
    if (has(pending, Dirty::Layout) && workspaceGroup() != nullptr) {
      m_content->flushArrange();
      m_model.ports.pointer->resumeSceneRefocus();
    }
    if (has(pending, Dirty::Banner)) {
      m_model.ports.overlay->relayoutBanner();
    }
    if (has(pending, Dirty::Backdrop)) {
      m_model.layers.updateBackdrop();
    }
    if (has(pending, Dirty::QuitConfirm)) {
      m_model.ports.overlay->relayoutQuitConfirm();
    }
  }

  void Output::handleFrame() {
    ANDROMEDA_ZONE("Output::handleFrame");
    // A failed DRM commit can immediately queue another frame after logind revokes device access. Stop before that
    // retry loop can keep the final event-loop dispatch alive. A null session belongs to a nested or headless backend
    // and remains renderable.
    if (!outputFrameAllowed(m_model.session.stopping(), m_model.device.session())) {
      return;
    }
    // The login screen is the greeter client alone. Its surfaces vanish the moment it exits, before the compositor
    // sees the child exit: a frame without them is black with a cursor, and the next session would hold that frame.
    // Keep the last greeter frame on screen instead.
    // A held frame covers the output, so it stays too and starts its cross only once the greeter shows something.
    if (m_heldFramePhase != HeldFramePhase::Crossing && greeterShowsNothing()) {
      return;
    }
    if (m_frameState == FrameState::Submitting || m_frameState == FrameState::SubmittingDirty) {
      m_frameState = FrameState::SubmittingDirty;
      return;
    }
    if (m_frameState == FrameState::WaitingContext) {
      return;
    }
    if (!fx_renderer_context_home(m_model.device.renderer())) {
      m_frameState = FrameState::WaitingContext;
      fx_renderer_kick(m_model.device.renderer(), onRendererHome, this);
      return;
    }
#ifdef ANDROMEDA_TEST_IPC
    if (holdForRecorder()) {
      return;
    }
#endif
    m_lateLatch.taking();
    advanceHeldFrame(HeldFrameEvent::GreeterShown);
    const OutputFrameScope frameScope(m_model.animation);
    // A disarm is a timerfd_settime syscall: only when armed.
    if (m_frameRetryArmed) {
      wl_event_source_timer_update(m_frameRetryTimer, 0);
      m_frameRetryArmed = false;
    }
    if (m_tickArmed) {
      wl_event_source_timer_update(m_tickTimer, 0);
      m_tickArmed = false;
    }
    if (CommitTimingManager* commitTiming = m_model.protocols.commitTiming.get()) {
      commitTiming->releaseReady();
    }
    m_handlingFrame = true;

    restoreCursorPlane();
    m_model.ports.pointer->flushMotion();
    flushDirty();
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    const uint64_t nowMsec = static_cast<uint64_t>(now.tv_sec) * 1000 + static_cast<uint64_t>(now.tv_nsec) / 1'000'000;
    // A frame is an effect frame when one was asked for, or when an instance here is eligible or an audio change is
    // pending and the max_fps interval has elapsed (a delay of 1 ms is the helper's "due now"), whichever timeline
    // scheduled the frame. The output's own timer supplies the frames nothing else asks for.
    const bool effectFrame = m_effectFrameDue
        || (!m_model.session.locked()
            && (effectEligible() > 0 || audioPending())
            && effectFrameDelayMs(config().effects.maxFps, nowMsec, m_lastEffectFrameMsec) <= 1);
    m_effectFrameDue = false;
    if (effectFrame) {
      m_lastEffectFrameMsec = nowMsec;
      disarmEffectFrame();
    }
    // Effect time moves only on effect frames, which caps them at max_fps. It follows the clock while nothing here
    // needs frames of its own, so a new instance starts from now, and while the clock is frozen, so the first frozen
    // frame draws the frozen instant.
    const EffectRegistry& effects = m_model.effects;
    bool stampEffectTime =
        effectFrame || (effectEligible() == 0 && (effects.persistentReferenced() || effects.active()));
#ifdef ANDROMEDA_TEST_IPC
    stampEffectTime = stampEffectTime || m_model.animation.frozen();
#endif
    if (stampEffectTime) {
      m_effectSeconds = effects.clockSeconds();
      // Views hand the new time to their effects in the pass.
      m_model.animation.wake();
    }
    if (effectFrame) {
      m_effectAudio = effects.audio();
      wlr_scene_output_set_effect_audio(m_sceneOutput, m_effectAudio.data());
    }
    // Sample animations on this output's vblank cadence rather than when the frame event got dispatched, so event-loop
    // latency and other outputs' rendering do not make motion steps uneven.
    const uint64_t nowNs = static_cast<uint64_t>(now.tv_sec) * 1'000'000'000 + static_cast<uint64_t>(now.tv_nsec);
    m_lastFrameNs = nowNs;
    const uint64_t vblankNs = latestVblankNs(nowNs, m_lastPresentNs, m_refreshNs);
    const uint64_t sampleNs = vblankNs != 0 ? vblankNs : nowNs;
    bool clockFrozen = false;
#ifdef ANDROMEDA_TEST_IPC
    clockFrozen = m_model.animation.frozen();
#endif
    AnimatedValue::setStallClamp(!clockFrozen);
    // The frozen test clock steps whole.
    AnimatedValue::setFirstStep(clockFrozen ? 0.0 : firstFrameStepMs(m_refreshNs, m_output->refresh));
    const double sampleMsec = m_model.animation.frameClockMsec(static_cast<double>(sampleNs) / 1e6);
    stepHeldFrame(sampleMsec);
    m_freeze->stepTheme(sampleMsec);
    m_model.ports.events->tickAnimations(sampleMsec);
    m_model.ports.overview->drawDeckFrame(this);
    if (stampEffectTime && m_outputEffectsTimed) {
      applyOutputEffects();
    }

    m_content->refreshReveal();

    if (config().screenCorners.enabled) {
      // Over a fullscreen window the corners would keep its buffer off direct scanout.
      const bool overviewActive = m_model.ports.overview->active();
      m_model.ports.overlay->showScreenCorners(
          m_output, m_model.session.locked() || overviewActive || fullscreenViewShowing() == nullptr
      );
    }

    // A direct-scanned fullscreen client may stop submitting as soon as it loses focus. On VRR outputs that can leave
    // the first workspace-switch frame waiting on the old client, so the compositor never gets a vblank to advance the
    // slide. Keep animated outputs on the render path until their final composed frame has settled.
    const bool animationsActive = m_model.animation.activeFor(this);
    // Persistent effects reading time keep an output drawing on their own timer, never through the animation
    // registry: settle, tearing, and the render lock keep their meanings.
    const bool effectsEligible = !m_model.session.locked() && effectEligible() > 0;
    if (animationsActive != m_animationRenderLocked) {
      wlr_output_lock_attach_render(m_output, animationsActive);
      m_animationRenderLocked = animationsActive;
    }

    // Keep preferred color descriptions current as output membership and policy change.
    m_model.ports.color->updatePreferredDescriptions();

    const int externalLocks = externalRenderLocks();
    const bool captureActive = externalLocks > 0;
    const TearingWindow tearing = m_content->tearing();
    const bool tearingPolicyRequested = tearingAllowed(tearing);

    bool tearingFrameEligible = tearingPolicyRequested;
    if (!tearingPolicyRequested) {
      m_tearingFallbackReason.clear();
    } else if (m_model.session.locked()) {
      tearingFrameEligible = false;
      m_tearingFallbackReason = "session locked";
    } else if (m_model.ports.overview->active()) {
      tearingFrameEligible = false;
      m_tearingFallbackReason = "overview active";
    } else if (const std::string_view blocker = m_model.ports.overlay->tearingBlocker(); !blocker.empty()) {
      tearingFrameEligible = false;
      m_tearingFallbackReason = blocker;
    } else if (animationsActive) {
      tearingFrameEligible = false;
      m_tearingFallbackReason = "output animation active";
    } else if (captureActive) {
      tearingFrameEligible = false;
      m_tearingFallbackReason = "output capture active";
    } else if (m_tearingRecovery.regularCommitPending()) {
      tearingFrameEligible = false;
      m_tearingFallbackReason = "recovering from failed async commit";
    } else {
      m_tearingFallbackReason.clear();
    }
    const bool requestTearing = m_tearingRecovery.requestTearing(tearingFrameEligible);

    if (m_output->width <= 0 || m_output->height <= 0) {
      // Output not configured yet; no clients can be presenting on it either.
      m_handlingFrame = false;
      return;
    }
    if (m_mirrorSource != nullptr) {
      (void)m_configuredCommit.beginFrame();
      if (const std::optional<ConfiguredRun> dueApply = m_configuredCommit.takeDue()) {
        const CommitResult result = runConfiguredState(*dueApply, ConfiguredOrigin::MirrorFrame);
        if (result == CommitResult::Submitted) {
          m_handlingFrame = false;
          return;
        }
        if (result == CommitResult::Applied) {
          m_model.ports.outputPolicy->updateOutputManagerConfig();
        }
      } else if ((m_mirrorDirty || m_output->needs_frame) && m_mirrorSource->m_lastFrame != nullptr) {
        // needs_frame: a capture that missed the last mirror commit asks for that frame again.
        PendingFrame& frame = m_pendingFrame.emplace();
        frame.mirror = true;
        frame.rendered = true;
        wlr_output_state_init(&frame.state);
        // The commit waits for the flush in completeMirrorFrame, so main never waits for the GPU.
        fx_renderer_defer_submits(m_model.device.renderer(), true);
        const bool drawn = renderMirrorFrame(
            m_output, m_model.device.renderer(), m_mirrorSource->m_lastFrame, m_mirrorSource->m_output->transform,
            frame.state, displayTransform(hdrActive())
        );
        fx_renderer_defer_submits(m_model.device.renderer(), false);
        m_frameState = FrameState::Submitting;
        if (drawn) {
          fx_renderer_kick(m_model.device.renderer(), onFrameSubmitted, this);
        } else {
          completeMirrorFrame(false);
        }
        return;
      }
      m_handlingFrame = false;
      m_model.ports.events->outputFrameEnded(*this);
      if (const std::optional<RequestedMode> mode = m_configuredCommit.endFrame()) {
        applyMode(mode->width, mode->height, mode->refreshMHz);
      }
      return;
    }

    // Render + commit only if the scene actually changed or a gamma upload is pending. All exit paths below MUST send
    // the frame's wlr_scene_output_send_frame_done, before the render or at the bottom: mailbox/FIFO clients (games via DXVK,
    // video players) block on wl_surface.frame before submitting their next buffer. If we skip frame_done on the
    // "nothing to render" path, they never commit again, damage stays clean, and the output stops producing frames.
    PendingFrame& frame = m_pendingFrame.emplace();
    frame.now = now;
    frame.callbacksHeld = m_lateLatchWait == LateLatchWait::Callbacks;
    frame.nowMsec = nowMsec;
    frame.requestTearing = requestTearing;
    frame.effectsEligible = effectsEligible;
    frame.animationsActive = animationsActive;
    frame.effectFrame = effectFrame;
    bool& commitFailed = frame.commitFailed;
    // Sample the plane before the needs_frame test below: a cursor-only move
    // damages nothing else, so this frame is the only commit that can carry
    // the damage. wlroots clears needs_frame on commit, so every mutation
    // since the last commit is diffed here exactly once; the andromedafx scene's
    // own needs_frame listener is what scheduled this frame for them.
    paceCursorPlaneTransition();
    const bool sceneChanged = wlr_scene_output_needs_frame(m_sceneOutput);
    if (sceneChanged) {
      // Scene motion under a stationary cursor must reach the client before its next press. A frame that only
      // carries new buffer content (video) moves nothing, so it skips the hit test.
      refreshPointerOnHitChange();
    }
    (void)m_configuredCommit.beginFrame();
    const std::optional<ConfiguredRun> dueApply = m_configuredCommit.takeDue();
    const bool hdrTransitionPending =
        dueApply.has_value() || m_hdrTransition.pending(m_output->enabled, hdrRequested());
    if (hdrTransitionPending) {
      // Run at the frame boundary, after the previous page flip completed. The
      // configured-state commit builds the scene into the same state as the
      // image-description and render-format switch.
      const CommitResult result = dueApply.has_value()
          ? runConfiguredState(*dueApply, ConfiguredOrigin::SceneFrame)
          : applyConfiguredState(powerState(), false, ConfiguredOrigin::SceneFrame);
      if (result == CommitResult::Submitted) {
        return;
      }
      commitFailed = result != CommitResult::Applied;
      if (result == CommitResult::Applied) {
        if (effectFrame) {
          ++m_effectFrames;
        }
        m_model.ports.outputPolicy->updateOutputManagerConfig();
      }
    }
    if (!hdrTransitionPending && (sceneChanged || m_gammaDirty || m_vrrPending)) {
      if (effectFrame) {
        ++m_effectFrames;
      }
      ANDROMEDA_ZONE("Output::render");

      frame.rendered = true;
      wlr_output_state& state = frame.state;
      wlr_output_state_init(&state);

      const int captureLocks = captureRenderLocks(externalLocks);
      wlr_scene_output_state_options sceneOptions{};
      sceneOptions.color_transform = displayTransform(hdrActive());
      sceneOptions.capture_sdr = sceneOptions.color_transform != nullptr || (hdrActive() && captureLocks > 0);
      sceneOptions.effect_capture_pending = effectCapturePending(captureLocks);
      m_effectCaptureBuilt = sceneOptions.effect_capture_pending;
      sceneOptions.hide_capture_excluded = prepareCaptureExclusion();
      const std::optional<WorkspaceReveal> reveal = m_content->reveal();
      sceneOptions.require_animation_success = reveal.has_value();
      sceneOptions.animation_render_locks = m_animationRenderLocked ? 1 : 0;
      if (reveal) {
        sceneOptions.workspace_from = reveal->from;
        sceneOptions.workspace_to = reveal->to;
      }
      if (FrameTimers::logPath() != nullptr) {
        if (m_frameTimers == nullptr) {
          m_frameTimers = std::make_unique<FrameTimers>();
        }
        sceneOptions.timer = m_frameTimers->take(m_output->name, {m_lastPresentNs, m_lastPresentSeq, m_lastPresentHandledNs});
      }
      // Before the render, so clients draw their next frame while we composite (1-3 ms more per period). The render
      // thread runs while clients are served, so the call at the bottom is skipped for this frame: it would answer the
      // callbacks they ask for meanwhile a few milliseconds after these, in the same refresh. A frame that a commit
      // starts in a refresh whose callbacks already went out sends none either: the next refresh's frame event does.
      // A tearing frame is shown when it is ready, so each one has its own round.
      if (frame.callbacksHeld) {
        // The late latch sends them.
      } else if (frameDoneRoundDue(nowNs, requestTearing)) {
        {
          const FrameLimit::SkipHeld skipHeld;
          wlr_scene_output_send_frame_done(m_sceneOutput, &now);
        }
        // Sent now, not when this handler returns 1 to 2 ms later: a video player waits only 1.05 refreshes for it.
        wl_display_flush_clients(m_model.device.display());
      } else {
        m_tickWanted = true;
      }
      frame.frameDoneSettled = true;
      bool& built = frame.built;
      frame.showsStill = stillPhase(m_freeze->phase()) && !stillCapturingPhase(m_freeze->phase());
      // Before the deferral: the still's window and pointer pictures draw now.
      if (stillCapturingPhase(m_freeze->phase())) {
        frame.still = m_model.ports.still->prepare(*this);
        if (frame.still != nullptr) {
          sceneOptions.still = frame.still->frame.get();
          sceneOptions.still_written = &frame.still->written;
          if (const DskSurfaceManager* dsk = m_model.protocols.dskSurfaces.get();
              !sceneOptions.hide_capture_excluded && dsk != nullptr
              && (!dsk->captureExcluded().empty() || wlr_scene_any_capture_excluded())) {
            m_model.ports.activity->syncCaptureExclusion();
            sceneOptions.hide_capture_excluded = true;
          }
        }
      }
      {
        ANDROMEDA_ZONE("Output::buildState");
        m_stallProbe.mark(StallProbe::Mark::BuildStart);
        fx_renderer_defer_submits(m_model.device.renderer(), true);
        built = wlr_scene_output_build_state(m_sceneOutput, &state, &sceneOptions);
        // Inside the deferral: its submit queues behind the scene's, so main never waits for the frame's flush.
        if (built) {
          frame.zoom = m_zoom.draw(state);
        }
        fx_renderer_defer_submits(m_model.device.renderer(), false);
        noteCaptureExclusion(sceneOptions.hide_capture_excluded);
        m_stallProbe.mark(StallProbe::Mark::BuildEnd);
      }
      if (built && m_frameTimers != nullptr) {
        m_frameTimers->recordDamage(state);
      }
      if (!built && sceneOptions.require_animation_success) {
        // Reject the incomplete frame and resume native slide at the same progress.
        m_content->abandonReveal();
      }
      if (built) {
        // Hardware gamma only (DRM). Nested Wayland has no gamma LUT; leave that alone.
        // Apply only when dirty: uploading the LUT every frame stalls the compositor.
        bool& gammaPending = frame.gammaPending;
        if (m_gammaDirty) {
          if (hdrActive()) {
            m_gammaDirty = false;
          } else if (wlr_output_get_gamma_size(m_output) > 0) {
            wlr_gamma_control_v1* control = wlr_gamma_control_manager_v1_get_control(m_model.protocols.gamma, m_output);
            if (!wlr_gamma_control_v1_apply(control, &state)) {
              if (control != nullptr) {
                wlr_gamma_control_v1_send_failed_and_destroy(control);
              }
              m_gammaDirty = false;
            } else {
              gammaPending = true;
            }
          } else {
            m_gammaDirty = false;
          }
        }
      }
    }

    m_frameState = FrameState::Submitting;
    if (frame.built) {
      // A frame requested while this one was built (its own animation tick damage) is in it: without the thread the
      // commit's frame_pending made wlroots drop that idle frame, and with the commit deferred it would loop.
      if (m_output->idle_frame != nullptr) {
        wl_event_source_remove(std::exchange(m_output->idle_frame, nullptr));
      }
      fx_renderer_kick(m_model.device.renderer(), onFrameSubmitted, this);
    } else {
      completeFrame(true);
    }
  }

  void Output::onFrameSubmitted(void* data, bool ok) {
    auto* self = static_cast<Output*>(data);
    if (self->m_pendingFrame->mirror) {
      self->completeMirrorFrame(ok);
    } else {
      self->completeFrame(ok);
    }
  }

  void Output::completeMirrorFrame(bool submitted) {
    wlr_output_state& state = m_pendingFrame->state;
    bool committed = false;
    if (submitted) {
      CaptureRedaction redaction(*this, state);
      committed = wlr_output_commit_state(m_output, &state);
    }
    m_mirrorDirty = !committed;
    if (m_mirrorDirty) {
      armFrameRetry(kFrameRetryDelayMs);
    }
    m_handlingFrame = false;
    m_model.ports.events->outputFrameEnded(*this);
    const bool dirty = m_frameState == FrameState::SubmittingDirty;
    m_frameState = FrameState::Idle;
    wlr_output_state_finish(&state);
    m_pendingFrame.reset();
    if (const std::optional<RequestedMode> mode = m_configuredCommit.endFrame()) {
      applyMode(mode->width, mode->height, mode->refreshMHz);
    }
    resumeConfiguredRun();
    submitEnded(dirty);
  }

  void Output::onRendererHome(void* data, bool /*ok*/) {
    auto* self = static_cast<Output*>(data);
    self->m_frameState = FrameState::Idle;
    // Replays the frame event that found the context Away. wlr_output_schedule_frame would set needs_frame and force
    // a commit without damage; with a mirror, that commit makes the next frame find the context Away again.
    self->handleFrame();
  }

  void Output::completeFrame(bool submitted) {
    ANDROMEDA_ZONE("Output::completeFrame");
    PendingFrame& frame = *m_pendingFrame;
    timespec now = frame.now;
    const uint64_t nowMsec = frame.nowMsec;
    const bool requestTearing = frame.requestTearing;
    const bool effectsEligible = frame.effectsEligible;
    const bool animationsActive = frame.animationsActive;
    const bool gammaPending = frame.gammaPending;
    const ZoomFrame* zoom = frame.zoom ? &*frame.zoom : nullptr;
    bool& commitFailed = frame.commitFailed;
    bool& busyRetry = frame.busyRetry;
    if (frame.rendered) {
      wlr_output_state& state = frame.state;
      const bool drawn = submitted;
      // A capture that began while the frame was drawn would copy effects it must not show: draw the frame again.
      if ((!m_effectCaptureBuilt && effectCapturePending(captureRenderLocks(externalRenderLocks())))
          || (!m_exclusion && captureExclusionWanted())) {
        submitted = false;
        busyRetry = true;
      }
      // So would one that began since a window got a plane of its own: the output's buffer lacks that window, or holds
      // nothing else.
      if (frame.built
          && frameLacksWindow(wlr_scene_output_planes_active(m_sceneOutput), externalRenderLocks(), frameRead())) {
        submitted = false;
        busyRetry = true;
      }
      bool discard = frame.built && !submitted;
      bool commitOk = false;
      // A failed submit leaves the buffer unfinished: no commit, and the retry redraws it.
      if (frame.built && submitted) {
        const bool hasBuffer = (state.committed & WLR_OUTPUT_STATE_BUFFER) != 0;
        std::optional<bool> vrrChange;
        if (m_vrrPending && hasBuffer) {
          m_vrrPending = false;
          vrrChange = addVrrChange(state);
        }
        // Async page flips cannot change VRR_ENABLED.
        bool commitTearing = requestTearing && hasBuffer && !vrrChange;
        const bool recoveringFromFailedCommit = m_tearingRecovery.regularCommitPending();
        bool backendRejectedTearing = false;
        if (commitTearing) {
          state.tearing_page_flip = true;
          TearingTest key{
              .width = state.buffer->width,
              .height = state.buffer->height,
              .committed = state.committed,
              .layers = (state.committed & WLR_OUTPUT_STATE_LAYERS) != 0 ? state.layers_len : 0,
          };
          if (wlr_dmabuf_attributes dmabuf{}; wlr_buffer_get_dmabuf(state.buffer, &dmabuf)) {
            key.format = dmabuf.format;
            key.modifier = dmabuf.modifier;
          }
          // Only a pass is kept: a failure can depend on the previous commit's planes, so it is tested again.
          if (m_tearingTest != key) {
            m_tearingTest.reset();
            if (wlr_output_test_state(m_output, &state)) {
              m_tearingTest = key;
            }
          }
          if (!m_tearingTest) {
            state.tearing_page_flip = false;
            commitTearing = false;
            backendRejectedTearing = true;
            m_tearingRecovery.forceRegularCommit();
            m_tearingFallbackReason = "backend rejected async page flip";
          }
        }

        {
          ANDROMEDA_ZONE("Output::commitState");
          SceneCommit observation(*this, state, false, zoom);
          errno = 0;
#ifdef ANDROMEDA_TEST_IPC
          if (std::exchange(s_failNextFrameCommit, false)) {
            kLog.info("output '{}': a frame commit fails as the harness asked", m_output->name);
          } else {
            commitOk = wlr_output_commit_state(m_output, &state);
          }
#else
          commitOk = wlr_output_commit_state(m_output, &state);
#endif
          if (commitOk) {
            // A modeset moves the vblanks, and a tearing flip waits for none.
            const uint64_t vblankNs = latestVblankNs(monotonicNsec(), m_lastPresentNs, m_refreshNs);
            const bool paced = m_output->frame_pending && !state.allow_reconfiguration && !state.tearing_page_flip;
            m_flipNs = paced && vblankNs != 0 ? vblankNs + m_refreshNs : 0;
          }
          // A held frame that had to be drawn after all says nothing about the margin.
          if (commitOk && observation.plainScanout()) {
            m_lateLatch.committed();
            m_earlyFrames += frame.callbacksHeld ? 1 : 0;
          }
          m_stallProbe.mark(StallProbe::Mark::CommitEnd);
          if (!commitOk && hasBuffer && errno == EBUSY) {
            ++m_busyStats.busy;
            busyRetry = m_busyRetries < kBusyCommitRetries;
            if (busyRetry) {
              ++m_busyRetries;
            } else {
              m_busyRetries = 0;
              ++m_busyStats.gaveUp;
            }
          } else if (m_busyRetries > 0) {
            if (commitOk) {
              ++m_busyStats.retriedOk;
            }
            m_busyRetries = 0;
          }
          discard = !commitOk && !busyRetry;
          const auto now = std::chrono::steady_clock::now();
          if (m_busyStats.busy > 0 && now - m_busyStats.since >= std::chrono::seconds(1)) {
            // A retried busy commit still made its frame; only a commit that gave up dropped one.
            if (m_busyStats.gaveUp > 0) {
              kLog.info(
                  "output '{}': busy commits {}, retried ok {}, gave up {}", m_output->name, m_busyStats.busy,
                  m_busyStats.retriedOk, m_busyStats.gaveUp
              );
            }
            m_busyStats = {.since = now};
          }
        }
        if (hasBuffer) {
          m_tearingRecovery.recordCommit(commitTearing, commitOk);
        }
        if (vrrChange) {
          if (commitOk) {
            kLog.info("output '{}': VRR {}", m_output->name, *vrrChange ? "enabled" : "disabled");
            m_vrrRejected.reset();
            m_model.ports.outputPolicy->updateOutputManagerConfig();
          } else {
            m_vrrPending = true;
          }
        }
        if (commitOk && gammaPending) {
          m_gammaDirty = false;
        }
        if (commitOk && hasBuffer) {
          wlr_buffer* picture = wlr_scene_output_picture(m_sceneOutput);
          noteFrame(picture != nullptr ? picture : state.buffer, zoom);
          if (!frame.showsStill) {
            // The theme fade draws its picture into the scene, so a magnified one would be magnified twice.
            m_freeze->frameCommitted(zoom != nullptr ? zoom->plain.get() : state.buffer);
          }
          if (frame.still != nullptr && frame.still->written) {
            m_model.ports.still->taken(*this, std::move(frame.still));
          }
          m_lastCommitTearing = commitTearing;
          m_trackingPresentation = true;
          m_trackedPresentationCommitSeq = m_output->commit_seq;
          m_lastPresentationPresented.reset();
          m_lastPresentationFlags.reset();
          if (commitTearing) {
            m_tearingFallbackReason.clear();
          } else if (
              recoveringFromFailedCommit && !backendRejectedTearing && !m_tearingRecovery.regularCommitPending()
          ) {
            m_tearingFallbackReason = "recovered with regular page flip";
          }
          m_model.ports.lock->handleOutputCommit(*this, m_output->commit_seq);
        } else if (commitTearing) {
          m_tearingTest.reset();
          m_tearingFallbackReason = "async page flip commit failed";
        } else if (hasBuffer && m_tearingRecovery.regularCommitPending()) {
          m_tearingFallbackReason = "regular recovery commit failed";
        }
      }

      wlr_output_state_finish(&state);
      if (discard) {
        // A frame that was drawn and only needs another picture for a capture says nothing against its planes.
        wlr_scene_output_discard_frame(m_sceneOutput, submitted || !drawn);
      }
      commitFailed = !commitOk;
    }

    // Screencopy drops its lock inside the commit; image-copy sessions ask for the release frame when they end.
    if (m_effectCaptureBuilt && !effectCapturePending(captureRenderLocks(externalRenderLocks()))) {
      scheduleEffectCaptureRelease();
    }

    // A request_state that arrived mid-commit is applied now that we're out of it.
    if (const std::optional<RequestedMode> mode = m_configuredCommit.endFrame()) {
      applyMode(mode->width, mode->height, mode->refreshMHz);
    }

    if (commitFailed && m_output->idle_frame != nullptr) {
      // Damage, animation, or deferred output work can schedule another idle frame while this frame callback is still
      // running. Remove it before arming the timer, otherwise the idle dispatcher can still recurse without returning
      // to signals.
      wl_event_source_remove(m_output->idle_frame);
      m_output->idle_frame = nullptr;
    }

    // A failed commit has no vblank to pace an immediate retry. Defer it so event-loop signal and session sources get
    // dispatched first. This also replaces animation scheduling for the failed frame, otherwise the animation path
    // would recreate the same immediate retry loop.
    switch (outputFrameFollowup(m_model.session.stopping(), m_model.device.session(), commitFailed, animationsActive)) {
    case OutputFrameFollowup::Schedule:
      requestTick();
      break;
    case OutputFrameFollowup::RetryDelayed:
      armFrameRetry(busyRetry ? kBusyRetryDelayMs : kFrameRetryDelayMs);
      break;
    case OutputFrameFollowup::None:
      break;
    }

    if ((effectsEligible || audioPending()) && !commitFailed) {
      armEffectFrame(nowMsec);
    } else {
      disarmEffectFrame();
    }
    m_handlingFrame = false;

    m_model.ports.events->outputFrameEnded(*this);

    // After the commit, so an update a barrier held is latched no earlier than the next frame.
    if (!frame.callbacksHeld) {
      releaseLatched();
    }

    pollBackdrops();

    // Once per refresh whatever became of the frame: see comment above. Never gate this on commit success. A second
    // frame in one refresh leaves the callbacks to the next refresh's frame event, which the tick brings when nothing
    // else does. A game with a frame limit gets its callback from the limit's own timer.
    if (!frame.frameDoneSettled && !frame.callbacksHeld) {
      if (frameDoneRoundDue(
              static_cast<uint64_t>(now.tv_sec) * 1'000'000'000 + static_cast<uint64_t>(now.tv_nsec), frame.requestTearing
          )) {
        const FrameLimit::SkipHeld skipHeld;
        wlr_scene_output_send_frame_done(m_sceneOutput, &now);
      } else {
        m_tickWanted = true;
      }
    }
    m_content->sendSlideFrameDone(&now);

    const bool dirty = m_frameState == FrameState::SubmittingDirty;
    m_frameState = FrameState::Idle;
    m_pendingFrame.reset();
    resumeConfiguredRun();
    submitEnded(dirty);
  }

  void Output::handleRequestState(void* data) {
    auto* event = static_cast<wlr_output_event_request_state*>(data);

    // Parent configure can arrive while we are flushing a frame commit. Applying a
    // mode change mid-frame makes the wayland backend reject the primary buffer.
    if ((event->state->committed & WLR_OUTPUT_STATE_MODE) != 0
        && event->state->mode_type == WLR_OUTPUT_STATE_MODE_CUSTOM
        && m_configuredCommit.requestMode(
            {.width = event->state->custom_mode.width, .height = event->state->custom_mode.height,
             .refreshMHz = event->state->custom_mode.refresh}
        )) {
      return;
    }

    if (!wlr_output_commit_state(m_output, event->state)) {
      wlr_log(WLR_ERROR, "failed to commit requested output state for '%s'", m_output->name);
      return;
    }
    if ((event->state->committed & (WLR_OUTPUT_STATE_MODE | WLR_OUTPUT_STATE_ENABLED)) != 0) {
      markDirty(Dirty::LayerArrange | Dirty::Banner | Dirty::Backdrop);
      m_gammaDirty = true;
      updateHdrAvailability();
      m_model.ports.color->updatePreferredDescriptions();
      m_model.ports.lock->handleOutputStateChanged(*this);
    }
    wlr_output_schedule_frame(m_output);
  }

  void Output::handlePresent(void* data) {
    const auto* event = static_cast<const wlr_output_event_present*>(data);
    if (event->presented) {
      ++m_presentCount;
    }
    if (event->presented && !m_foreignPlanes.empty()) {
      if (const int count = disableForeignPlanes(m_output, m_foreignPlanes); count > 0) {
        kLog.info("output '{}': turned off {} planes left by the previous master", m_output->name, count);
      }
      m_foreignPlanes.clear();
    }
    if (event->presented && m_awaitingFirstFrame) {
      m_awaitingFirstFrame = false;
      scanout_keeper::firstFrameShown();
      m_model.ports.events->firstPictureShown();
    }
#ifdef TRACY_ENABLE
    if (event->presented) {
      if (m_tracyIntervalPlot == nullptr) {
        m_tracyIntervalPlot = tracyPlotName(std::format("{} present interval ms", m_output->name));
        m_tracyVblankPlot = tracyPlotName(std::format("{} vblanks per present", m_output->name));
      }
      const int64_t whenNs = static_cast<int64_t>(event->when.tv_sec) * 1'000'000'000 + event->when.tv_nsec;
      if (m_tracyLastPresentNs != 0) {
        TracyPlot(m_tracyIntervalPlot, static_cast<double>(whenNs - m_tracyLastPresentNs) / 1e6);
      }
      // Above 1 while frames keep coming, the output repeated a vblank: a missed frame.
      if (event->seq != 0 && m_tracyLastPresentSeq != 0) {
        TracyPlot(m_tracyVblankPlot, static_cast<int64_t>(event->seq - m_tracyLastPresentSeq));
      }
      m_tracyLastPresentNs = whenNs;
      m_tracyLastPresentSeq = event->seq;
    }
#endif
    if (event->presented) {
      int refresh = event->refresh;
#ifdef ANDROMEDA_TEST_IPC
      if (s_headlessRefreshNs != 0 && wlr_output_is_headless(m_output)) {
        refresh = s_headlessRefreshNs;
      }
#endif
      const bool fixedRefresh = refresh > 0 && m_output->adaptive_sync_status != WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED;
      m_lastPresentNs = fixedRefresh
          ? static_cast<uint64_t>(event->when.tv_sec) * 1'000'000'000 + static_cast<uint64_t>(event->when.tv_nsec)
          : 0;
      m_refreshNs = fixedRefresh ? static_cast<uint64_t>(refresh) : 0;
      m_lastPresentSeq = event->seq;
      m_lateLatch.presented(m_lastPresentNs);
      timespec handled{};
      clock_gettime(CLOCK_MONOTONIC, &handled);
      m_lastPresentHandledNs = static_cast<uint64_t>(handled.tv_sec) * 1'000'000'000 + static_cast<uint64_t>(handled.tv_nsec);
    }
    m_model.ports.lock->handleOutputPresent(*this, event->commit_seq, event->presented);
    m_model.ports.overlay->outputPresented(m_output, *event);
    if (!m_trackingPresentation || event->commit_seq != m_trackedPresentationCommitSeq) {
      return;
    }
    m_trackingPresentation = false;
    m_lastPresentationPresented = event->presented;
    if (event->presented) {
      m_lastPresentationFlags = event->flags;
    } else {
      m_lastPresentationFlags.reset();
      if (m_lastCommitTearing) {
        m_tearingRecovery.forceRegularCommit();
        m_tearingFallbackReason = "async page flip was not presented";
        wlr_damage_ring_add_whole(&m_sceneOutput->damage_ring);
        if (outputFrameAllowed(m_model.session.stopping(), m_model.device.session())) {
          wlr_output_schedule_frame(m_output);
        }
      }
    }
  }

  void Output::handleDestroy() {
    if (m_output->data == this) {
      m_output->data = nullptr;
    }
    m_frame.disconnect();
    m_requestState.disconnect();
    m_present.disconnect();
    m_committed.disconnect();
    m_destroy.disconnect();
    if (FifoManager* fifo = m_model.protocols.fifo.get()) {
      fifo->outputGone();
    }
    if (m_optimizedBlur != nullptr && m_model.layers.scene() != nullptr) {
      wlr_scene_node_destroy(&m_optimizedBlur->node);
    }
    m_optimizedBlur = nullptr;
    m_model.ports.outputPolicy->removeOutput(this);
  }

  bool Output::onDesktop() const { return m_desktopEnabled && m_output->enabled; }

  void Output::setMirrorSource(Output* source, bool applyState) {
    if (source == m_mirrorSource) {
      return;
    }
    if (m_mirrorSource != nullptr) {
      m_mirrorSource->detachMirrorTarget();
    }
    m_mirrorSource = source;
    m_mirrorDirty = true;
    m_model.ports.activity->updatePresenting();
    if (source != nullptr) {
      source->attachMirrorTarget();
      kLog.info("output '{}': mirroring '{}'", m_output->name, source->m_output->name);
    } else {
      kLog.info("output '{}': stopped mirroring", m_output->name);
    }
    // Everything drawn for this output's own desktop would otherwise land at its last layout origin.
    const bool ownContent = source == nullptr;
    for (wlr_scene_tree* tree : m_layerTrees) {
      wlr_scene_node_set_enabled(&tree->node, ownContent);
    }
    for (wlr_scene_tree* tree : m_layerPopupTrees) {
      wlr_scene_node_set_enabled(&tree->node, ownContent);
    }
    for (wlr_scene_tree* tree : {m_desktopCoverTree, m_viewRoot, m_fullscreenRoot, m_pinnedRoot}) {
      wlr_scene_node_set_enabled(&tree->node, ownContent);
    }
    // Leaving the layout also withdraws the wl_output global, so no client can place surfaces on a mirror.
    if (applyState) {
      (void)applyOutputState();
    }
    // Hidden layer surfaces would keep keyboard focus they were given as exclusive. Closed once off the layout, so
    // focus falls back to an output still on the desktop.
    if (source != nullptr) {
      m_model.ports.outputPolicy->closeLayerSurfaces(m_output);
    }
    m_model.ports.outputPolicy->updateOutputManagerConfig();
    m_model.ports.outputPolicy->broadcastOutput(*this);
    m_model.ports.magnifier->outputsChanged();
  }

  void Output::dropMirrorSource() {
    if (m_mirrorSource != nullptr) {
      m_mirrorSource->detachMirrorTarget();
      m_mirrorSource = nullptr;
    }
  }

  void Output::attachMirrorTarget() {
    if (m_mirrorTargets++ == 0) {
      // The next frame is the first one a mirror may copy: it is held for it.
      forgetFrame();
      // Hardware cursor planes are not part of the committed frame a mirror copies.
      wlr_output_lock_software_cursors(m_output, true);
      applyDirectScanoutConfig();
    }
    scheduleFullFrame();
  }

  void Output::detachMirrorTarget() {
    if (--m_mirrorTargets > 0) {
      return;
    }
    wlr_output_lock_software_cursors(m_output, false);
    applyDirectScanoutConfig();
    forgetFrame();
  }

  void Output::onCommitted(Output* self, void* data) {
    const wlr_output_state& state = *static_cast<wlr_output_event_commit*>(data)->state;
#ifdef ANDROMEDA_TEST_IPC
    if (self->m_frameTimes && (state.committed & WLR_OUTPUT_STATE_BUFFER) != 0
        && ((state.committed & WLR_OUTPUT_STATE_DAMAGE) == 0 || !pixman_region32_empty(&state.damage))) {
      const timespec& when = static_cast<wlr_output_event_commit*>(data)->when;
      self->m_frameTimes->push_back(static_cast<std::int64_t>(when.tv_sec) * 1000000000 + when.tv_nsec);
    }
#endif
    if ((state.committed & WLR_OUTPUT_STATE_ENABLED) != 0 && !state.enabled) {
      self->forgetFrame();
      if (FifoManager* fifo = self->m_model.protocols.fifo.get()) {
        fifo->outputGone();
      }
    }
    self->m_lastCommit = std::chrono::steady_clock::now();
    constexpr uint32_t kGeometry = WLR_OUTPUT_STATE_ENABLED | WLR_OUTPUT_STATE_MODE | WLR_OUTPUT_STATE_SCALE
        | WLR_OUTPUT_STATE_TRANSFORM;
    if ((state.committed & kGeometry) != 0) {
      self->m_model.ports.still->outputsChanged();
    }
    const bool unsettled =
        (self->m_optimizedBlur != nullptr && wlr_scene_optimized_blur_unsettled(self->m_optimizedBlur))
        || (self->m_sceneOutput != nullptr && wlr_scene_output_planes_active(self->m_sceneOutput));
    if (!self->m_settleArmed && self->m_settleTimer != nullptr && unsettled) {
      self->m_settleArmed = true;
      wl_event_source_timer_update(self->m_settleTimer, static_cast<int>(kSettleQuiet.count()));
    }
  }

  int Output::onSettleTimer(void* data) {
    auto* self = static_cast<Output*>(data);
    self->m_settleArmed = false;
    if (!self->m_output->enabled) {
      return 0;
    }
    const auto still =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - self->m_lastCommit);
    if (still < kSettleQuiet) {
      self->m_settleArmed = true;
      wl_event_source_timer_update(self->m_settleTimer, static_cast<int>((kSettleQuiet - still).count()) + 1);
      return 0;
    }
    if (self->m_optimizedBlur != nullptr) {
      wlr_scene_optimized_blur_settle(self->m_optimizedBlur);
    }
    if (self->m_sceneOutput != nullptr) {
      wlr_scene_output_settle_planes(self->m_sceneOutput);
    }
    return 0;
  }

  void Output::forgetFrame() {
    m_lastFrameGone.disconnect();
    wlr_buffer* frame = std::exchange(m_lastFrame, nullptr);
    if (std::exchange(m_lastFrameHeld, false)) {
      wlr_buffer_unlock(frame);
    }
    m_lastFrameSecure.reset();
    m_lastFrameExclusion.reset();
  }

  void Output::noteFrame(wlr_buffer* frame, const ZoomFrame* zoom) {
    const bool held = m_mirrorTargets > 0;
    if (held) {
      wlr_buffer_lock(frame);
    }
    if (frame != m_lastFrame || held != m_lastFrameHeld) {
      forgetFrame();
      m_lastFrame = frame;
      m_lastFrameHeld = held;
      m_lastFrameGone.connect(&frame->events.destroy, [this](void*) { forgetFrame(); });
    } else {
      m_lastFrameSecure.reset();
      if (held) {
        wlr_buffer_unlock(frame);
      }
    }
    m_lastFrameView = zoom != nullptr && !zoom->lens ? std::optional(zoom->placement) : std::nullopt;
    m_lastFrameExclusion = m_exclusion;
    // A magnified frame whose capture copy could not be carried over shows the excluded surfaces to whoever reads it.
    if (m_exclusion == WLR_SCENE_CAPTURE_EXCLUSION_HIDDEN
        && !fx_buffer_has_capture_copy(m_model.device.renderer(), frame)) {
      m_lastFrameExclusion = WLR_SCENE_CAPTURE_EXCLUSION_FAILED;
    }
    bool captured = false;
    for (const auto& output : m_model.ports.screens->all()) {
      if (output->m_mirrorSource == this) {
        output->m_mirrorDirty = true;
        wlr_output_schedule_frame(output->m_output);
        captured = captured || m_model.ports.activity->outputCaptureListening(output->m_output);
      }
    }
    if (const DskSurfaceManager* dsk = m_model.protocols.dskSurfaces.get();
        captured && dsk != nullptr && dsk->anySecure()) {
      m_lastFrameSecure = secureFrameBoxes(*dsk, zoom);
    }
  }

} // namespace andromeda
