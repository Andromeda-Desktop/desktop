#include "input/cursor.h"

#include "assist/hover_clicker.h"
#include "assist/magnifier.h"
#include "assist/text_input.h"
#include "chrome/hint_rect.h"
#include "chrome/quit_confirm.h"
#include "chrome/ssd_frame.h"
#include "core/animation_loop.h"
#include "core/event_time.h"
#include "core/render_device.h"
#include "core/session_state.h"
#include "input/assist_keyboard.h"
#include "input/cursor_internal.h"
#include "input/gestures.h"
#include "input/input_capture.h"
#include "input/large_text_reader.h"
#include "input/toplevel_drag.h"
#include "input/xcursor_matcher.h"
#include "lock/session_lock.h"
#include "model/activity_port.h"
#include "model/model_events.h"
#include "model/pointer_port.h"
#include "output/screens.h"
#include "overview/overview.h"
#include "overview/snap_assist.h"
#include "overview/snap_flyout.h"
#include "policy/seat_part.h"
#include "policy/server_requests.h"
#include "protocols/glass_material.h"
#include "scene/effect_registry.h"
#include "scene/scene_layers.h"
#include "seat/focus.h"
#include "seat/focus_grab.h"
#include "seat/keybinds.h"
#include "seat/keyboards.h"
#include "settings/animation_settings.h"
#include "settings/input_settings.h"
#include "settings/keybind_parse.h"
#include "settings/overview_settings.h"
#include "shell_link/area_scroller.h"
#include "shell_link/desktop_shell.h"
#include "surface/client_protocols.h"
#include "surface/dsk_surface.h"
#include "util/surface_client.h"
#include "view/view.h"
#include "view/windows.h"
#include "xwayland/xwayland.h"
// clang-format off
extern "C" {
#include <andromedafx/render/effect.h>
}
#include <drm_fourcc.h>
#include <linux/input-event-codes.h>
// clang-format on
#include "workspace/scratchpad.h"

#include <string_view>

namespace andromeda {

  using namespace cursor_detail;

  namespace {
    // Mod+right-click pairing and the motion threshold that promotes its
    // deferred resize grab share one boundary: inside it a press may still
    // pair up, so no grab may run and drop the layout's maximize bookkeeping.
    constexpr uint32_t kDoubleClickMsec = 300;
    constexpr double kDoubleClickSlop = 8.0;

    bool isTouchpad(wlr_pointer* pointer) {
      if (pointer == nullptr || !wlr_input_device_is_libinput(&pointer->base)) {
        return false;
      }
      libinput_device* device = wlr_libinput_get_device_handle(&pointer->base);
      return device != nullptr && libinput_device_config_tap_get_finger_count(device) > 0;
    }

    // `[input.touchpad] scroll_factor` (overridden per direction by `horizontal`/`vertical`) scales a touchpad's smooth
    // scroll delta, never the discrete value120 notches. Read per event so a reload applies on the next axis.
    double configuredScrollFactor(bool vertical) {
      const std::optional<InputSettings::Touchpad::ScrollFactor>& factor = inputSettings().touchpad.scrollFactor;
      return factor ? (vertical ? factor->vertical : factor->horizontal).value_or(1.0) : 1.0;
    }

  } // namespace

  Cursor::Cursor(const PolicyContext& context, PointerProtocols protocols)
      : m_context(context), m_protocols(protocols), m_largePointer(context, [this] { showImage(); }) {
    m_cursor = wlr_cursor_create();
    m_fingerScroll = std::make_unique<FingerScroll>(wl_display_get_event_loop(m_context.model.device.display()));
    wlr_cursor_attach_output_layout(m_cursor, m_context.model.screens.layout());
    const InputSettings::Cursor& configured = inputSettings().cursor;
    m_xcursorTheme = configured.theme;
    m_xcursorSize = configured.size;
    m_xcursorManager =
        wlr_xcursor_manager_create(m_xcursorTheme.empty() ? nullptr : m_xcursorTheme.c_str(), m_xcursorSize);

    m_motion.connect(&m_cursor->events.motion, this, onMotion);
    m_motionAbsolute.connect(&m_cursor->events.motion_absolute, this, onMotionAbsolute);
    m_button.connect(&m_cursor->events.button, this, onButton);
    m_axis.connect(&m_cursor->events.axis, this, onAxis);
    m_frame.connect(&m_cursor->events.frame, this, onFrame);

    m_touchDown.connect(&m_cursor->events.touch_down, this, onTouchDown);
    m_touchUp.connect(&m_cursor->events.touch_up, this, onTouchUp);
    m_touchMotion.connect(&m_cursor->events.touch_motion, this, onTouchMotion);
    m_touchCancel.connect(&m_cursor->events.touch_cancel, this, onTouchCancel);
    m_touchFrame.connect(&m_cursor->events.touch_frame, this, onTouchFrame);

    m_tabletToolAxis.connect(&m_cursor->events.tablet_tool_axis, this, onTabletToolAxis);
    m_tabletToolProximity.connect(&m_cursor->events.tablet_tool_proximity, this, onTabletToolProximity);
    m_tabletToolTip.connect(&m_cursor->events.tablet_tool_tip, this, onTabletToolTip);
    m_tabletToolButton.connect(&m_cursor->events.tablet_tool_button, this, onTabletToolButton);

    updateHideTimer();
    m_context.ports.pointer = this;
  }

  Cursor::~Cursor() {
    if (m_maximizeDwellTimer != nullptr) {
      wl_event_source_remove(m_maximizeDwellTimer);
    }
    if (m_snapDwellTimer != nullptr) {
      wl_event_source_remove(m_snapDwellTimer);
    }
    if (m_dataDragEdgeScrollTimer != nullptr) {
      wl_event_source_remove(m_dataDragEdgeScrollTimer);
    }
    if (m_hotCornerTimer != nullptr) {
      wl_event_source_remove(m_hotCornerTimer);
    }
    if (m_hideTimer != nullptr) {
      wl_event_source_remove(m_hideTimer);
    }
    setSceneRefocus(SceneRefocus::Idle);
    if (m_hitRefreshIdle != nullptr) {
      wl_event_source_remove(m_hitRefreshIdle);
    }
    // These listen on m_cursor, which wlr_cursor_destroy frees before the members die.
    for (Listener* listener : {&m_motion, &m_motionAbsolute, &m_button, &m_axis, &m_frame, &m_touchDown, &m_touchUp,
                               &m_touchMotion, &m_touchCancel, &m_touchFrame, &m_tabletToolAxis, &m_tabletToolProximity,
                               &m_tabletToolTip, &m_tabletToolButton}) {
      listener->disconnect();
    }
    m_context.ports.pointer = &noPointer();
    wlr_cursor_destroy(m_cursor);
    wlr_xcursor_manager_destroy(m_xcursorManager);
  }

  std::optional<PointerPosition> Cursor::position() const { return PointerPosition{.x = m_cursor->x, .y = m_cursor->y}; }

  void Cursor::attachInputDevice(wlr_input_device* device) {
    wlr_cursor_attach_input_device(m_cursor, device);
    if (device->type == WLR_INPUT_DEVICE_POINTER && isTouchpad(wlr_pointer_from_input_device(device))) {
      m_fingerScroll->expectTouchpad();
    }
  }

  void Cursor::windowOpened(View& view) { m_fingerScroll->windowOpened(view.pid()); }

  void Cursor::inputDeviceGone(const wlr_input_device* device) {
    std::erase_if(m_heldButtons, [device](const HeldButton& held) { return held.device == device; });
  }
  void Cursor::mapInputToOutput(wlr_input_device* device, wlr_output* output) {
    wlr_cursor_map_input_to_output(m_cursor, device, output);
  }
  void Cursor::resetWheelAccumulation() { m_wheelAccum[0] = m_wheelAccum[1] = 0; }

  void Cursor::handleDataDragStarted() {
    if (DesktopShell* shell = m_context.parts.desktopShell.get()) {
      shell->areaScroller().end();
    }
    updateDataDragEdgeScroll();
  }
  void Cursor::handleDataDragEnded() { cancelDataDragEdgeScroll(); }

  void Cursor::applyConfig() {
    const InputSettings::Cursor& configured = inputSettings().cursor;
    updateHideTimer();
    cancelHotCorner();
    updateHotCorner();
    if (configured.theme == m_xcursorTheme && configured.size == m_xcursorSize) {
      return;
    }

    wlr_xcursor_manager* manager =
        wlr_xcursor_manager_create(configured.theme.empty() ? nullptr : configured.theme.c_str(), configured.size);
    if (manager == nullptr) {
      return;
    }

    wlr_xcursor_manager* oldManager = m_xcursorManager;
    m_xcursorManager = manager;
    m_xcursorTheme = configured.theme;
    m_xcursorSize = configured.size;

    const bool hasXwaylandClientCursor = m_clientCursorFromXwayland && m_clientCursorSurface != nullptr;
    if (hasXwaylandClientCursor) {
      if (const std::optional<std::string> match = matchXwaylandCursor()) {
        m_clientCursorShape = *match;
      } else {
        m_clientCursorShape.clear();
      }
    }

    if (m_compositorOwnsCursor) {
      setXcursor(m_compositorCursorName.c_str());
    } else if (hasXwaylandClientCursor) {
      applyClientCursor();
    } else if (m_activeXcursorManager == oldManager) {
      setXcursor(m_activeXcursorName.c_str());
    } else if (m_context.above.seat->wlr()->pointer_state.focused_surface == nullptr) {
      setXcursor("default");
    }
    if (hasXwaylandClientCursor && !m_clientCursorShape.empty()) {
      finishClientCursorFrame();
    }
    // Xwayland's default cursor is a buffer of the manager's image, so it moves over before the old manager dies.
    if (Xwayland* xwayland = m_context.parts.xwayland.get()) {
      xwayland->applyCursor(manager);
    }
    wlr_xcursor_manager_destroy(oldManager);
  }

  void Cursor::noteActivity() {
    if (InputCapture* capture = m_context.parts.inputCapture.get();
        capture != nullptr && (capture->capabilities() & 2U) != 0) {
      return;
    }
    if (m_cursorHidden) {
      m_cursorHidden = false;
      forwardEffectPointer();
      if (m_compositorOwnsCursor) {
        setXcursor(m_compositorCursorName.c_str());
      } else {
        restoreClientCursor();
      }
    }
    updateHideTimer();
  }

  void Cursor::noteTyping() {
    if (inputSettings().cursor.hideWhenTyping) {
      hideCursor();
    }
  }

  void Cursor::updateHideTimer() {
    const int timeoutMs = inputSettings().cursor.hideTimeoutMs;
    if (timeoutMs == 0) {
      if (m_hideTimer != nullptr) {
        wl_event_source_timer_update(m_hideTimer, 0);
      }
      m_hideArmedMs = 0;
      if (m_cursorHidden) {
        m_cursorHidden = false;
        forwardEffectPointer();
        if (m_compositorOwnsCursor) {
          setXcursor(m_compositorCursorName.c_str());
        } else {
          restoreClientCursor();
        }
      }
      return;
    }
    if (m_hideTimer == nullptr) {
      m_hideTimer =
          wl_event_loop_add_timer(wl_display_get_event_loop(m_context.model.device.display()), onHideTimer, this);
      if (m_hideTimer == nullptr) {
        return;
      }
    }
    if (!m_cursorHidden) {
      m_lastActivity = std::chrono::steady_clock::now();
      if (m_hideArmedMs != timeoutMs) {
        wl_event_source_timer_update(m_hideTimer, timeoutMs);
        m_hideArmedMs = timeoutMs;
      }
    }
  }

  void Cursor::hideCursor() {
    // Detaching the cursor surface in the middle of an implicit pointer grab
    // disrupts simultaneous mouse and keyboard input in games and other
    // interactive clients. The release restarts the inactivity timer, and a
    // later keypress can hide the cursor normally.
    if (m_cursorHidden || m_context.above.seat->wlr()->pointer_state.button_count != 0) {
      return;
    }
    m_cursorHidden = true;
    m_shake.reset();
    m_largePointer.drop();
    forwardEffectPointer();
    wlr_cursor_set_surface(m_cursor, nullptr, 0, 0);
  }

  void Cursor::showImage() {
    if (m_compositorOwnsCursor) {
      setXcursor(m_compositorCursorName.c_str());
    } else {
      applyClientCursor();
    }
  }

  void Cursor::endShake() {
    m_shake.reset();
    if (m_largePointer.shown()) {
      m_largePointer.drop();
      showImage();
    }
  }

  void Cursor::followShake(uint32_t timeMsec) {
    // A held button is work under way, a constraint is a game's, and an app that hides the cursor may draw its own.
    const bool clientHides = !m_compositorOwnsCursor
        && m_clientCursorKnown
        && m_clientCursorShape.empty()
        && m_clientCursorSurface == nullptr;
    if (!inputSettings().cursor.shakeToFind
        || clientHides
        || m_activeConstraint != nullptr
        || !isPassthrough()
        || m_context.above.seat->wlr()->pointer_state.button_count > 0) {
      endShake();
      return;
    }
    const bool shaking = m_shake.move(timeMsec, m_cursor->x, m_cursor->y);
    if (m_shake.restless()) {
      m_largePointer.prepare(m_xcursorTheme, m_xcursorSize);
    }
    if (!shaking) {
      return;
    }
    if (m_largePointer.shown()) {
      m_largePointer.stay();
      return;
    }
    const Output* output = m_context.model.screens.at(m_cursor->x, m_cursor->y);
    const float scale = output != nullptr ? output->wlr()->scale : 1.0F;
    if (!wlr_xcursor_manager_load(m_xcursorManager, scale)) {
      return;
    }
    const wlr_xcursor* arrow = wlr_xcursor_manager_get_xcursor(m_xcursorManager, "default", scale);
    if (arrow == nullptr || arrow->image_count == 0) {
      return;
    }
    m_largePointer.show(*arrow->images[0], m_xcursorSize, scale);
    if (m_largePointer.shown()) {
      wlr_cursor_set_surface(m_cursor, nullptr, 0, 0);
    }
  }

  void Cursor::forwardEffectPointer() {
    m_largePointer.moveTo(m_cursor->x, m_cursor->y);
    if (m_context.model.effects.cursorEffectActive()) {
      m_context.model.effects.pointerMoved(m_cursor->x, m_cursor->y, !m_cursorHidden);
    }
    m_glassGlint.update();
  }

  Cursor::GlassGlint::GlassGlint(Cursor& cursor) : m_cursor(cursor) { m_cursor.m_context.model.animation.add(*this); }

  Cursor::GlassGlint::~GlassGlint() { m_cursor.m_context.model.animation.remove(*this); }

  void Cursor::GlassGlint::update() {
    const double target = m_cursor.m_cursorHidden ? 0.0 : 1.0;
    if (m_strength.target() != target) {
      if (animationSettings().enabled) {
        m_strength.settleSpring(target, motionSpring(target > 0.0 ? Tokens::springFade : Tokens::springFadeOut));
        for (const auto& output : m_cursor.m_context.model.screens.all()) {
          output->requestFrame();
        }
      } else {
        m_strength.snap(target);
      }
    }
    apply();
  }

  bool Cursor::GlassGlint::tickAnimations(double nowMsec) {
    if (!m_strength.tick(nowMsec)) {
      return false;
    }
    apply();
    return m_strength.animating();
  }

  void Cursor::GlassGlint::apply() const {
    const wlr_cursor* cursor = m_cursor.m_cursor;
    const auto strength = static_cast<float>(std::clamp(m_strength.current(), 0.0, 1.0));
    for (const auto& output : m_cursor.m_context.model.screens.all()) {
      wlr_scene_output_set_glass_light(output->sceneOutput(), cursor->x, cursor->y, glass::kPointerLightReach, strength);
    }
  }

  void Cursor::handleOutputLayoutChange() {
    followLoginPlace();
    hoverWarped();
    m_context.model.effects.forgetPointerOutput();
    forwardEffectPointer();
  }

  int Cursor::onHideTimer(void* data) {
    auto* self = static_cast<Cursor*>(data);
    const int timeoutMs = self->m_hideArmedMs;
    self->m_hideArmedMs = 0;
    const auto idle = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - self->m_lastActivity
    );
    if (timeoutMs > 0 && idle.count() < timeoutMs) {
      self->m_hideArmedMs = timeoutMs;
      wl_event_source_timer_update(self->m_hideTimer, static_cast<int>(timeoutMs - idle.count()));
      return 0;
    }
    self->hideCursor();
    return 0;
  }

  bool Cursor::tiledMoveDragActive() const {
    const auto* grab = std::get_if<MoveGrab>(&m_grab);
    return grab != nullptr && grab->view != nullptr && !grab->pending && grab->target == DragTarget::Tiled;
  }

  void Cursor::setCursorSurface(wlr_surface* surface, int32_t hotspotX, int32_t hotspotY, wl_client* owner) {
    const bool sameSurface = m_clientCursorKnown && surface != nullptr && surface == m_clientCursorSurface;
    const bool sameHotspot = sameSurface && hotspotX == m_clientCursorHotspotX && hotspotY == m_clientCursorHotspotY;
    const bool keepPromotion = sameHotspot && m_clientCursorFromXwayland && !m_clientCursorShape.empty();
    if (!sameSurface) {
      forgetClientCursor();
      m_clientCursorKnown = true;
      m_clientCursorOwner = owner;
      if (owner != nullptr) {
        m_clientCursorOwnerDestroy.connectClient(owner, [this](void* data) { onClientCursorOwnerDestroy(this, data); });
      }
      m_clientCursorSurface = surface;
      if (surface != nullptr) {
        Xwayland* xwayland = m_context.parts.xwayland.get();
        m_clientCursorFromXwayland = xwayland != nullptr && xwayland->ownsSurface(surface);
        m_clientCursorDestroy.connect(&surface->events.destroy, this, onClientCursorDestroy);
        if (m_clientCursorFromXwayland) {
          m_clientCursorClientCommit.connect(&surface->events.client_commit, this, onClientCursorClientCommit);
          m_clientCursorCommit.connect(&surface->events.commit, this, onClientCursorCommit);
          if (surface->buffer != nullptr) {
            captureXwaylandCursorImage(&surface->buffer->base);
          }
        }
      }
    }
    m_clientCursorHotspotX = hotspotX;
    m_clientCursorHotspotY = hotspotY;
    // Xwayland may commit a static cursor before assigning it to the pointer.
    // Inspect that already-current buffer now; later animation and cursor
    // changes arrive through m_clientCursorCommit.
    if ((!sameSurface || !sameHotspot) && m_clientCursorFromXwayland && !m_clientCursorPixels.empty()) {
      handleClientCursorCommit();
      if (m_compositorOwnsCursor || !m_clientCursorShape.empty()) {
        return;
      }
    } else if (!sameHotspot) {
      m_clientCursorShape.clear();
    }
    if (m_compositorOwnsCursor) {
      // Replayed when the override ends.
      return;
    }
    if (keepPromotion) {
      setXcursor(m_clientCursorShape.c_str());
      return;
    }
    if (!imageWithheld()) {
      wlr_cursor_set_surface(m_cursor, surface, hotspotX, hotspotY);
    }
    m_activeXcursorManager = nullptr;
    m_activeXcursorName.clear();
  }

  void Cursor::setCursorShape(const char* name, wl_client* owner) {
    forgetClientCursor();
    m_clientCursorKnown = true;
    m_clientCursorOwner = owner;
    if (owner != nullptr) {
      m_clientCursorOwnerDestroy.connectClient(owner, [this](void* data) { onClientCursorOwnerDestroy(this, data); });
    }
    m_clientCursorShape = name;
    if (m_compositorOwnsCursor) {
      return;
    }
    setXcursor(name);
  }

  void Cursor::applyClientCursor() {
    if (!m_clientCursorKnown) {
      setXcursor("default");
      return;
    }
    if (!m_clientCursorShape.empty()) {
      setXcursor(m_clientCursorShape.c_str());
      return;
    }
    if (!imageWithheld()) {
      wlr_cursor_set_surface(m_cursor, m_clientCursorSurface, m_clientCursorHotspotX, m_clientCursorHotspotY);
    }
    m_activeXcursorManager = nullptr;
    m_activeXcursorName.clear();
  }

  void Cursor::captureXwaylandCursorImage(wlr_buffer* buffer) {
    m_clientCursorPixels.clear();
    m_clientCursorImageWidth = 0;
    m_clientCursorImageHeight = 0;
    if (buffer == nullptr || buffer->width <= 0 || buffer->height <= 0) {
      return;
    }

    void* pixels = nullptr;
    uint32_t format = DRM_FORMAT_INVALID;
    size_t stride = 0;
    if (!wlr_buffer_begin_data_ptr_access(buffer, WLR_BUFFER_DATA_PTR_ACCESS_READ, &pixels, &format, &stride)) {
      return;
    }

    constexpr size_t kBytesPerPixel = sizeof(uint32_t);
    const auto width = static_cast<uint32_t>(buffer->width);
    const auto height = static_cast<uint32_t>(buffer->height);
    const bool widthOverflows = width > std::numeric_limits<size_t>::max() / kBytesPerPixel;
    const size_t rowBytes = widthOverflows ? 0 : static_cast<size_t>(width) * kBytesPerPixel;
    const bool sizeOverflows = rowBytes == 0 || height > std::numeric_limits<size_t>::max() / rowBytes;
    if (format == DRM_FORMAT_ARGB8888 && pixels != nullptr && stride >= rowBytes && !sizeOverflows) {
      m_clientCursorPixels.resize(rowBytes * height);
      const auto* source = static_cast<const uint8_t*>(pixels);
      for (uint32_t y = 0; y < height; ++y) {
        std::memcpy(
            m_clientCursorPixels.data() + static_cast<size_t>(y) * rowBytes, source + static_cast<size_t>(y) * stride,
            rowBytes
        );
      }
      m_clientCursorImageWidth = width;
      m_clientCursorImageHeight = height;
    }
    wlr_buffer_end_data_ptr_access(buffer);
  }

  std::optional<std::string> Cursor::matchXwaylandCursor() const {
    if (!m_clientCursorFromXwayland
        || m_clientCursorSurface == nullptr
        || m_clientCursorSurface->current.scale != 1
        || m_clientCursorSurface->current.transform != WL_OUTPUT_TRANSFORM_NORMAL
        || m_clientCursorSurface->current.viewport.has_src
        || m_clientCursorSurface->current.viewport.has_dst
        || m_clientCursorPixels.empty()
        || m_clientCursorSurface->current.width != static_cast<int>(m_clientCursorImageWidth)
        || m_clientCursorSurface->current.height != static_cast<int>(m_clientCursorImageHeight)
        || m_clientCursorHotspotX < 0
        || m_clientCursorHotspotY < 0) {
      return std::nullopt;
    }

    return matchXcursorManagerImage(
        m_xcursorManager,
        {
            .width = m_clientCursorImageWidth,
            .height = m_clientCursorImageHeight,
            .hotspotX = static_cast<uint32_t>(m_clientCursorHotspotX),
            .hotspotY = static_cast<uint32_t>(m_clientCursorHotspotY),
            .pixels = m_clientCursorPixels.data(),
            .stride = static_cast<size_t>(m_clientCursorImageWidth) * sizeof(uint32_t),
        },
        m_clientCursorShape
    );
  }

  void Cursor::finishClientCursorFrame() const {
    if (m_clientCursorSurface == nullptr) {
      return;
    }
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    wlr_surface_send_frame_done(m_clientCursorSurface, &now);
  }

  void Cursor::handleClientCursorCommit() {
    const bool wasPromoted = !m_clientCursorShape.empty();
    if (const std::optional<std::string> match = matchXwaylandCursor()) {
      m_clientCursorShape = *match;
      if (!m_compositorOwnsCursor) {
        setXcursor(m_clientCursorShape.c_str());
      }
      // Xwayland waits for this callback before committing an animated cursor's
      // next frame. wlroots no longer owns the source surface after promotion.
      finishClientCursorFrame();
      return;
    }

    m_clientCursorShape.clear();
    if (!m_compositorOwnsCursor) {
      if (wasPromoted && !imageWithheld()) {
        wlr_cursor_set_surface(m_cursor, m_clientCursorSurface, m_clientCursorHotspotX, m_clientCursorHotspotY);
      }
      m_activeXcursorManager = nullptr;
      m_activeXcursorName.clear();
    }
    // wlroots paces a visible raw surface. When Andromeda has detached it for a
    // compositor override, cursor hiding or the large arrow, complete Xwayland's
    // callback here.
    if (m_compositorOwnsCursor || imageWithheld()) {
      finishClientCursorFrame();
    }
  }

  void Cursor::forgetClientCursor() {
    m_clientCursorOwnerDestroy.disconnect();
    m_clientCursorDestroy.disconnect();
    m_clientCursorClientCommit.disconnect();
    m_clientCursorCommit.disconnect();
    m_clientCursorKnown = false;
    m_clientCursorOwner = nullptr;
    m_clientCursorSurface = nullptr;
    m_clientCursorHotspotX = 0;
    m_clientCursorHotspotY = 0;
    m_clientCursorShape.clear();
    m_clientCursorFromXwayland = false;
    m_clientCursorPixels.clear();
    m_clientCursorImageWidth = 0;
    m_clientCursorImageHeight = 0;
  }

  void Cursor::onClientCursorOwnerDestroy(Cursor* self, void* /*data*/) {
    self->forgetClientCursor();
    if (!self->m_compositorOwnsCursor) {
      self->setXcursor("default");
    }
  }

  void Cursor::onClientCursorDestroy(Cursor* self, void* /*data*/) {
    const bool promoted = self->m_clientCursorSurface != nullptr && !self->m_clientCursorShape.empty();
    self->forgetClientCursor();
    if (promoted && !self->m_compositorOwnsCursor) {
      self->setXcursor("default");
    }
  }

  void Cursor::onClientCursorClientCommit(Cursor* self, void* /*data*/) {
    wlr_surface_state& pending = self->m_clientCursorSurface->pending;
    if ((pending.committed & WLR_SURFACE_STATE_BUFFER) != 0) {
      self->captureXwaylandCursorImage(pending.buffer);
    }
  }

  void Cursor::onClientCursorCommit(Cursor* self, void* /*data*/) {
    self->m_clientCursorHotspotX -= self->m_clientCursorSurface->current.dx;
    self->m_clientCursorHotspotY -= self->m_clientCursorSurface->current.dy;
    self->handleClientCursorCommit();
  }

  void Cursor::notePointerFocusChange(wlr_surface* newSurface) {
    if (newSurface != nullptr
        && m_clientCursorOwner != nullptr
        && wl_resource_get_client(newSurface->resource) == m_clientCursorOwner) {
      return;
    }
    forgetClientCursor();
    if (newSurface == nullptr && !m_compositorOwnsCursor) {
      setXcursor("default");
    }
  }

  const char* Cursor::effectiveXcursor(const char* name) const {
    return m_launchBusy && std::string_view(name) == "default" ? "progress" : name;
  }

  void Cursor::setLaunchBusy(bool busy) {
    if (m_launchBusy == busy) {
      return;
    }
    m_launchBusy = busy;
    if (!imageWithheld() && m_activeXcursorManager != nullptr && m_activeXcursorName == "default") {
      wlr_cursor_set_xcursor(m_cursor, m_activeXcursorManager, effectiveXcursor("default"));
    }
  }

  void Cursor::setXcursor(const char* name) {
    if (!imageWithheld()) {
      wlr_cursor_set_xcursor(m_cursor, m_xcursorManager, effectiveXcursor(name));
    }
    m_activeXcursorManager = m_xcursorManager;
    m_activeXcursorName = name;
  }

#ifdef ANDROMEDA_TEST_IPC
  std::string Cursor::clientCursorSourceForTest() const {
    if (!m_clientCursorKnown) {
      return "none";
    }
    if (!m_clientCursorShape.empty()) {
      return "xcursor";
    }
    return m_clientCursorSurface != nullptr ? "surface" : "hidden";
  }

  std::optional<Cursor::RenderedCursorStateForTest> Cursor::renderedCursorStateForTest() const {
    const Output* under = m_context.model.screens.at(m_cursor->x, m_cursor->y);
    if (under == nullptr) {
      return std::nullopt;
    }
    wlr_output* output = under->wlr();

    wlr_output_cursor* outputCursor = nullptr;
    wl_list_for_each(outputCursor, &output->cursors, link) {
      if (outputCursor->enabled && outputCursor->visible && outputCursor->texture != nullptr) {
        return RenderedCursorStateForTest{
            .textureWidth = outputCursor->texture->width,
            .textureHeight = outputCursor->texture->height,
            .renderWidth = outputCursor->width,
            .renderHeight = outputCursor->height,
        };
      }
    }
    return std::nullopt;
  }
#endif

  bool Cursor::isPassthrough() const { return std::holds_alternative<PassthroughGrab>(m_grab); }

  View* Cursor::grabbedView() const {
    if (const auto* grab = std::get_if<MoveGrab>(&m_grab)) {
      return grab->view;
    }
    if (const auto* grab = std::get_if<FloatingResizeGrab>(&m_grab)) {
      return grab->view;
    }
    if (const auto* grab = std::get_if<TiledResizeGrab>(&m_grab)) {
      return grab->view;
    }
    if (const auto* grab = std::get_if<PendingResizeGrab>(&m_grab)) {
      return grab->view;
    }
    return nullptr;
  }

  bool Cursor::grabDependsOn(const View* view) const {
    if (view == nullptr) {
      return false;
    }
    const Workspace* workspace = view->workspace();
    const auto onWorkspace = [workspace](const Workspace* other) { return other != nullptr && other == workspace; };
    if (const auto* grab = std::get_if<MoveGrab>(&m_grab)) {
      return grab->view == view
          || grab->drop.view == view
          || onWorkspace(grab->sourceWorkspace.get())
          || onWorkspace(grab->drop.workspace.get())
          || (grab->view != nullptr && onWorkspace(grab->view->workspace()));
    }
    if (const auto* grab = std::get_if<FloatingResizeGrab>(&m_grab)) {
      return grab->view == view;
    }
    if (const auto* grab = std::get_if<TiledResizeGrab>(&m_grab)) {
      return grab->view == view
          || onWorkspace(grab->workspace.get())
          || (grab->view != nullptr && onWorkspace(grab->view->workspace()));
    }
    if (const auto* grab = std::get_if<PendingResizeGrab>(&m_grab)) {
      return grab->view == view
          || onWorkspace(grab->workspace.get())
          || (grab->view != nullptr && onWorkspace(grab->view->workspace()));
    }
    // A scroll drag names no workspace of its own: any unmap may change the strip under it.
    return std::holds_alternative<ScrollDragGrab>(m_grab);
  }

  wlr_surface* Cursor::pointedSurface() const { return m_context.above.seat->wlr()->pointer_state.focused_surface; }

  bool Cursor::dataDragCarries(const wlr_xdg_toplevel* toplevel) const {
    return m_context.above.seat->toplevelDrags().attached(toplevel);
  }

  void Cursor::viewMapped(View* view, bool tileOnDrop) {
    m_context.above.seat->toplevelDrags().mapped(view, tileOnDrop);
  }

  void Cursor::viewUnmapped(View* view) { m_context.above.seat->toplevelDrags().unmapped(view); }

  bool Cursor::isDraggingView(const View* view) const {
    if (view == nullptr) {
      return false;
    }
    const auto* grab = std::get_if<MoveGrab>(&m_grab);
    return grab != nullptr && grab->view == view && !grab->pending;
  }

  bool Cursor::isDraggingIntoLayout() const {
    const auto* grab = std::get_if<MoveGrab>(&m_grab);
    return grab != nullptr && !grab->pending && grab->target == DragTarget::Tiled;
  }

  bool Cursor::isResizingView(const View* view) const {
    if (view == nullptr) {
      return false;
    }
    if (const auto* grab = std::get_if<FloatingResizeGrab>(&m_grab)) {
      return grab->view == view;
    }
    const auto* grab = std::get_if<TiledResizeGrab>(&m_grab);
    return grab != nullptr && grab->view == view;
  }

  bool Cursor::isResizingWorkspace(const Workspace* workspace) const {
    const auto* grab = std::get_if<TiledResizeGrab>(&m_grab);
    return workspace != nullptr && grab != nullptr && grab->workspace == workspace;
  }

  void Cursor::beginToplevelDrag(View* view, int x, int y, bool tileOnDrop) {
    const uint32_t button = m_context.above.seat->wlr()->pointer_state.grab_button;
    if (!beginMove(view, button)) {
      return;
    }
    m_toplevelDrag = true;
    auto& grab = std::get<MoveGrab>(m_grab);
    // Before the client's offset is set, so the drag does not add the lift to it.
    view->adoptLift();
    grab.offsetX = x;
    grab.offsetY = y;
    if (tileOnDrop && !view->pinned()) {
      grab.target = DragTarget::Tiled;
      grab.sourceWorkspace = view->workspace();
    }
    if (grab.pending) {
      beginDrag(grab);
    }
    processMotion(monotonicMsec(), m_cursor->x, m_cursor->y, false);
    flushGrabMotion();
  }

  void Cursor::finishToplevelDrag(bool place) {
    if (!m_toplevelDrag) {
      return;
    }
    flushGrabMotion();
    if (place && !m_context.model.session.locked()) {
      finishMove();
    } else {
      resetMode();
    }
  }

  std::optional<uint32_t>
  Cursor::clientPointerGrabButton(const View* view, wlr_seat_client* seatClient, uint32_t serial) const {
    if (view == nullptr || !isPassthrough()) {
      return std::nullopt;
    }
    wlr_seat* seat = m_context.above.seat->wlr();
    wlr_surface* focused = seat->pointer_state.focused_surface;
    if (seat->drag != nullptr
        || wlr_seat_pointer_has_grab(seat)
        || focused == nullptr
        || wlr_surface_get_root_surface(focused) != view->rootSurface()
        || seat->pointer_state.button_count != 1) {
      return std::nullopt;
    }
    // X11 requests carry no seat client or serial; the pressed pointer on the window is their only credential.
    if (seatClient == nullptr) {
      return view->xwayland() ? std::optional(seat->pointer_state.grab_button) : std::nullopt;
    }
    if (seatClient->seat != seat || !wlr_seat_validate_pointer_grab_serial(seat, focused, serial)) {
      return std::nullopt;
    }
    return seat->pointer_state.grab_button;
  }

  bool Cursor::titleBarDoubleClick(View* target, uint32_t timeMsec, double x, double y) {
    const double dx = x - m_lastTitleBarClick.x;
    const double dy = y - m_lastTitleBarClick.y;
    if (m_lastTitleBarClick.view != target
        || timeMsec - m_lastTitleBarClick.timeMsec > kDoubleClickMsec
        || dx * dx + dy * dy > kDoubleClickSlop * kDoubleClickSlop) {
      m_lastTitleBarClick = {timeMsec, x, y, target};
      return false;
    }
    m_lastTitleBarClick = {};
    if (target->scheduledFullscreen()) {
      target->toggleFullscreen();
      return true;
    }
    const bool maximized = target->maximizedToEdges() || target->scheduledMaximized() || target->floatingMaximized();
    target->setMaximizedLikeClientRequest(!maximized);
    return true;
  }

  void Cursor::beginClientMove(View* view, wlr_seat_client* seatClient, uint32_t serial) {
    // Client-drawn headers ask for a move on each press: two in a row are a title-bar double-click. The request can
    // arrive after the release, so the press counts by its serial before the grab checks below.
    if (m_lastClientPress
        && m_lastClientPress->serial == serial
        && titleBarDoubleClick(view, m_lastClientPress->timeMsec, m_lastClientPress->x, m_lastClientPress->y)) {
      return;
    }
    const std::optional<uint32_t> button = clientPointerGrabButton(view, seatClient, serial);
    if (!button.has_value()
        || *button == 0
        || !m_clientPointerPress
        || m_clientPointerPress->button != *button
        || m_clientPointerPress->serial != m_context.above.seat->wlr()->pointer_state.grab_serial
        || !beginMove(view, *button, true)) {
      return;
    }
    auto& grab = std::get<MoveGrab>(m_grab);
    grab.startX = m_clientPointerPress->x;
    grab.startY = m_clientPointerPress->y;
    // xdg-shell transfers this device away from the client for an accepted
    // interactive operation. The notify variant also retires wlroots' implicit
    // button grab; m_grabButton keeps the raw release needed to finish ours.
    wlr_seat_pointer_notify_clear_focus(m_context.above.seat->wlr());
    // The client may already have crossed the threshold before requesting the move. Promote it now without another
    // motion event, keeping the current pointer grip instead of jumping back to the press position.
    processMotion(monotonicMsec(), m_cursor->x, m_cursor->y, false);
    flushGrabMotion();
  }

  void Cursor::beginClientResize(View* view, wlr_seat_client* seatClient, uint32_t serial, uint32_t edges) {
    const std::optional<uint32_t> button = clientPointerGrabButton(view, seatClient, serial);
    if (!button.has_value() || *button == 0 || !beginResize(view, edges, *button)) {
      return;
    }
    wlr_seat_pointer_notify_clear_focus(m_context.above.seat->wlr());
  }

  void Cursor::warpToPreservingFocus(double lx, double ly) { warpTo(lx, ly, false); }

  wlr_box Cursor::viewTargetBox(View& view) {
    Output* output = view.currentOutput();
    if (output == nullptr) {
      return {};
    }
    wlr_box outputBox{};
    wlr_output_layout_get_box(m_context.model.screens.layout(), output->wlr(), &outputBox);
    if (outputBox.width <= 0 || outputBox.height <= 0) {
      return {};
    }

    wlr_box target = view.presentedBox();
    Workspace* workspace = view.workspace();
    if (view.layoutFullscreen()) {
      target = outputBox;
    } else if (view.maximizedToEdges()) {
      target = output->usableArea();
    } else if (view.tiled() && workspace != nullptr) {
      // A focus or move may have updated the scrolling offset and marked the layout stale. Flush it before reading the
      // final logical target, while leaving its visual transition animated.
      workspace->flushArrange();
      target = workspace->layout().targetBox(&view);
    } else {
      target.x = view.layoutTargetX();
      target.y = view.layoutTargetY() - view.lift();
    }
    if (target.width <= 0 || target.height <= 0) {
      target = outputBox;
    }
    return target;
  }

  namespace {
    // The part of `target` on the view's output, where the cursor can land; the whole output when none of it is.
    wlr_box visibleWarpBox(wlr_output_layout* layout, View& view, const wlr_box& target) {
      wlr_box outputBox{};
      if (const Output* output = view.currentOutput(); output != nullptr) {
        wlr_output_layout_get_box(layout, output->wlr(), &outputBox);
      }
      wlr_box visible{};
      if (!wlr_box_intersection(&visible, &target, &outputBox)) {
        return outputBox;
      }
      return visible;
    }
  } // namespace

  bool Cursor::warpToView(View& view) {
    const wlr_box target = viewTargetBox(view);
    if (wlr_box_empty(&target)) {
      return false;
    }
    const wlr_box visible = visibleWarpBox(m_context.model.screens.layout(), view, target);
    warpToPreservingFocus(visible.x + visible.width / 2.0, visible.y + visible.height / 2.0);
    return true;
  }

  void Cursor::followLoginPlace() {
    if (!m_followsLoginPlace) {
      return;
    }
    std::optional<LoginPointerPlace> best;
    for (const auto& output : m_context.model.screens.all()) {
      const std::optional<Output::HandedPointer> handed = output->loginPointer();
      wlr_box box{};
      wlr_output_layout_get_box(m_context.model.screens.layout(), output->wlr(), &box);
      const auto scale = static_cast<float>(handed ? handed->scale : 1.0);
      if (!handed || wlr_box_empty(&box) || !wlr_xcursor_manager_load(m_xcursorManager, scale)) {
        continue;
      }
      // The plane says where the picture is, not where it points: the login screen's pointer is taken for this arrow.
      const wlr_xcursor* arrow = wlr_xcursor_manager_get_xcursor(m_xcursorManager, "default", scale);
      if (arrow == nullptr || arrow->image_count == 0) {
        continue;
      }
      std::optional<LoginPointerPlace> place = loginPointerPlace(
          handed->pointer, static_cast<int>(arrow->images[0]->hotspot_x),
          static_cast<int>(arrow->images[0]->hotspot_y), handed->scale, handed->transform
      );
      // Beside an edge the picture shows on two outputs; the hot spot is on one.
      if (place && (!best || (place->inside && !best->inside))) {
        place->x += box.x;
        place->y += box.y;
        best = place;
      }
    }
    if (!best) {
      return;
    }
    m_hasLoginPlace = true;
    wlr_cursor_warp_closest(m_cursor, nullptr, best->x, best->y);
    setXcursor("default");
    forwardEffectPointer();
  }

  void Cursor::warpTo(double lx, double ly, bool allowFocusChange) {
    leaveLoginPlace();
    // A compositor warp is not pointer activity: a cursor hidden by typing or inactivity stays hidden.
    if (!m_cursorHidden) {
      noteActivity();
    }
    const double oldX = m_cursor->x;
    const double oldY = m_cursor->y;
    wlr_cursor_warp(m_cursor, nullptr, lx, ly);
    hoverWarped();
    m_context.requests.notifyIdleActivity();
    processMotion(monotonicMsec(), oldX, oldY, allowFocusChange);
    if (!allowFocusChange) {
      // The cursor was carried to a window rather than moved onto it, so the window it lands on counts as already seen.
      wlr_surface* surface = nullptr;
      double sx = 0;
      double sy = 0;
      LayerSurface* layer = nullptr;
      View* view = m_context.focus.viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, &layer);
      if (layer == nullptr && view != nullptr) {
        m_hoverView = view;
      }
    }
  }

  void Cursor::cancelStaleTiledResize() {
    if (const auto* pending = std::get_if<PendingResizeGrab>(&m_grab); pending != nullptr) {
      // The deferred press carries press-time edges; a layout swap since then
      // makes them mean something else.
      if (pending->view == nullptr
          || (pending->layout != nullptr
              && (pending->workspace == nullptr
                  || pending->view->workspace() != pending->workspace
                  || &pending->workspace->layout() != pending->layout))) {
        resetMode();
      }
      return;
    }
    const auto* grab = std::get_if<TiledResizeGrab>(&m_grab);
    if (grab != nullptr
        && (grab->workspace == nullptr
            || grab->session == nullptr
            || grab->session->ownerLayout() != &grab->workspace->layout())) {
      resetMode();
    }
  }

  void Cursor::cancelLayoutInteraction() {
    // An axis change keeps the same layout object, so cancelStaleTiledResize()
    // cannot see it; the session's edges would still mean the old orientation.
    // A deferred resize press stores the same kind of press-time edges.
    if (std::holds_alternative<ScrollDragGrab>(m_grab)
        || std::holds_alternative<TiledResizeGrab>(m_grab)
        || std::holds_alternative<PendingResizeGrab>(m_grab)) {
      resetMode();
    }
  }

  void Cursor::onMotion(Cursor* self, void* data) {
    self->handleMotion(data);
  }

  void Cursor::onMotionAbsolute(Cursor* self, void* data) {
    self->handleMotionAbsolute(data);
  }

  void Cursor::onButton(Cursor* self, void* data) {
    const auto* event = static_cast<const wlr_pointer_button_event*>(data);
    const uint32_t button = event->button;
    const bool pressed = event->state == WL_POINTER_BUTTON_STATE_PRESSED;
    if (self->m_context.requests.desktopCovered()) {
      const bool swallowed = std::erase(self->m_swallowedButtons, button) > 0;
      if (pressed) {
        self->m_swallowedButtons.push_back(button);
      }
      if (pressed || swallowed) {
        return;
      }
    }
    // Before the button is delivered, so a drag of hover to click has let go when a real button arrives.
    if (HoverClicker* hover = self->m_context.parts.hoverClicker.get(); hover != nullptr) {
      hover->button(event->pointer, button, pressed);
    }
    if (LargeTextReader* largeText = self->m_context.parts.largeText.get(); largeText != nullptr) {
      largeText->button(event->pointer, button, pressed);
    }
    self->handleButton(data);
    if (AssistKeyboard* assist = self->m_context.parts.assistKeyboard.get(); assist != nullptr) {
      assist->pointerButton(button, pressed);
    }
  }

  void Cursor::hoverMoved(bool absolute) {
    if (HoverClicker* hover = m_context.parts.hoverClicker.get(); hover != nullptr) {
      hover->pointerMoved();
    }
    if (LargeTextReader* largeText = m_context.parts.largeText.get(); largeText != nullptr) {
      largeText->pointerMoved();
    }
    m_context.parts.magnifier->pointerMoved(absolute);
  }

  void Cursor::hoverWarped() {
    if (HoverClicker* hover = m_context.parts.hoverClicker.get(); hover != nullptr) {
      hover->pointerWarped();
    }
    if (LargeTextReader* largeText = m_context.parts.largeText.get(); largeText != nullptr) {
      largeText->pointerMoved();
    }
    m_context.parts.magnifier->pointerWarped();
  }

  void Cursor::onAxis(Cursor* self, void* data) {
    if (!self->m_context.requests.desktopCovered()) {
      self->handleAxis(data);
    }
  }

  void Cursor::moveOverLoginPicture(wlr_input_device* device, double dx, double dy) {
    noteActivity();
    m_context.requests.notifyMotionActivity();
    if (m_activeXcursorName.empty()) {
      setXcursor("default");
    }
    wlr_cursor_move(m_cursor, device, dx, dy);
    m_context.parts.magnifier->pointerMoved(false);
    forwardEffectPointer();
  }

  void Cursor::onFrame(Cursor* self, void* /*data*/) {
    self->handleFrame();
  }

  void Cursor::handleMotion(void* data) {
    auto* event = static_cast<wlr_pointer_motion_event*>(data);
    leaveLoginPlace();
    if (m_context.requests.desktopCovered()) {
      moveOverLoginPicture(&event->pointer->base, event->delta_x, event->delta_y);
      return;
    }
    noteActivity();
    m_context.requests.notifyMotionActivity();

    if (InputCapture* capture = m_context.parts.inputCapture.get(); capture != nullptr) {
      if (m_context.requests.physicalInputDevice(&event->pointer->base)) {
        if (capture->captureMotion(
                event->time_msec, m_cursor->x, m_cursor->y, event->delta_x, event->delta_y, canCaptureInput()
            )) {
          return;
        }
      } else if ((capture->capabilities() & 2U) != 0) {
        return;
      }
    }

    wlr_relative_pointer_manager_v1_send_relative_motion(
        m_protocols.relativePointers, m_context.above.seat->wlr(), static_cast<uint64_t>(event->time_msec) * 1000,
        event->delta_x, event->delta_y, event->unaccel_dx, event->unaccel_dy
    );

    if (m_activeConstraint != nullptr && !constraintSurfaceActive()) {
      clearConstraint();
    }
    if (m_activeConstraint != nullptr && m_activeConstraint->type == WLR_POINTER_CONSTRAINT_V1_LOCKED) {
      return;
    }

    double dx = event->delta_x;
    double dy = event->delta_y;
    if (m_activeConstraint != nullptr && m_activeConstraint->type == WLR_POINTER_CONSTRAINT_V1_CONFINED) {
      if (!confineDelta(&dx, &dy)) {
        return;
      }
    }

    confineRuleDelta(&dx, &dy);
    promotePendingModRightResize(m_cursor->x + dx, m_cursor->y + dy);
    const double oldX = m_cursor->x;
    const double oldY = m_cursor->y;
    wlr_cursor_move(m_cursor, &event->pointer->base, dx, dy);
    hoverMoved();
    queueMotion(event->time_msec, oldX, oldY);
    followShake(event->time_msec);
  }

  void Cursor::handleMotionAbsolute(void* data) {
    auto* event = static_cast<wlr_pointer_motion_absolute_event*>(data);
    leaveLoginPlace();
    if (m_context.requests.desktopCovered()) {
      double lx = 0;
      double ly = 0;
      wlr_cursor_absolute_to_layout_coords(m_cursor, &event->pointer->base, event->x, event->y, &lx, &ly);
      moveOverLoginPicture(&event->pointer->base, lx - m_cursor->x, ly - m_cursor->y);
      return;
    }
    noteActivity();
    m_context.requests.notifyMotionActivity();
    if (m_activeConstraint != nullptr && !constraintSurfaceActive()) {
      clearConstraint();
    }
    if (m_activeConstraint != nullptr && m_activeConstraint->type == WLR_POINTER_CONSTRAINT_V1_LOCKED) {
      return;
    }

    double lx = 0;
    double ly = 0;
    wlr_cursor_absolute_to_layout_coords(m_cursor, &event->pointer->base, event->x, event->y, &lx, &ly);

    if (InputCapture* capture = m_context.parts.inputCapture.get(); capture != nullptr) {
      if (m_context.requests.physicalInputDevice(&event->pointer->base)) {
        if (capture->captureAbsoluteMotion(
                event->time_msec, m_cursor->x, m_cursor->y, lx, ly, canCaptureInput(), &event->pointer->base
            )) {
          return;
        }
      } else if ((capture->capabilities() & 2U) != 0) {
        return;
      }
    }

    const double oldX = m_cursor->x;
    const double oldY = m_cursor->y;
    double dx = lx - m_cursor->x;
    double dy = ly - m_cursor->y;
    if (m_activeConstraint != nullptr
        && m_activeConstraint->type == WLR_POINTER_CONSTRAINT_V1_CONFINED
        && !confineDelta(&dx, &dy)) {
      return;
    }
    confineRuleDelta(&dx, &dy);
    promotePendingModRightResize(m_cursor->x + dx, m_cursor->y + dy);
    wlr_cursor_move(m_cursor, &event->pointer->base, dx, dy);
    // A remote pointer's coordinates refer to the unmagnified picture it sees, so only a local one points at the screen.
    hoverMoved(m_context.requests.physicalInputDevice(&event->pointer->base));
    queueMotion(event->time_msec, oldX, oldY);
    followShake(event->time_msec);
  }

  void Cursor::handleButton(void* data) {
    auto* event = static_cast<wlr_pointer_button_event*>(data);
    const HeldButton held{.device = &event->pointer->base, .button = event->button};
    std::erase(m_heldButtons, held);
    if (event->state == WL_POINTER_BUTTON_STATE_PRESSED) {
      m_heldButtons.push_back(held);
    }
    if (InputCapture* capture = m_context.parts.inputCapture.get();
        capture != nullptr && (capture->capabilities() & 2U) != 0) {
      m_context.requests.notifyIdleActivity();
      if (m_context.requests.physicalInputDevice(&event->pointer->base)) {
        capture->captureButton(event->time_msec, event->button, event->state == WL_POINTER_BUTTON_STATE_PRESSED);
      }
      // The capture took the release a swallowed press waited for.
      if (event->state == WL_POINTER_BUTTON_STATE_RELEASED) {
        std::erase(m_swallowedButtons, event->button);
      }
      return;
    }
    m_buttonFromTouchpad = isTouchpad(event->pointer);
    processButton(event->time_msec, event->button, event->state);
    m_buttonFromTouchpad = false;
  }

  bool Cursor::canCaptureInput() const {
    const wlr_seat* seat = m_context.above.seat->wlr();
    return isPassthrough()
        && m_activeConstraint == nullptr
        && !m_context.parts.gestures->movingContent()
        && seat->pointer_state.button_count == 0
        && seat->drag == nullptr
        && seat->keyboard_state.grab == seat->keyboard_state.default_grab
        && wl_list_empty(&seat->touch_state.touch_points)
        && !m_context.model.session.locked()
        && m_context.parts.sessionLock == nullptr
        && (m_context.model.device.session() == nullptr || m_context.model.device.session()->active)
        && (m_context.parts.quitConfirm == nullptr || !m_context.parts.quitConfirm->visible())
        && (m_context.parts.overview == nullptr || !m_context.parts.overview->active());
  }

  void Cursor::endReleaseBinds() {
    while (!m_releaseBinds.empty()) {
      const Keybind release = std::move(m_releaseBinds.begin()->second);
      m_releaseBinds.erase(m_releaseBinds.begin());
      m_context.keybinds.runReleasePhase(release);
    }
  }

  void Cursor::setInputCaptured(bool captured) {
    if (captured) {
      cancelHotCorner();
      m_context.keybinds.cancelModifierTap();
      // The capture client receives the releases, so held release actions end now.
      endReleaseBinds();
      clearPointerFocus();
      hideCursor();
    } else {
      noteActivity();
      refreshPointerFocus();
    }
  }

  bool Cursor::isModRightDoubleClick(uint32_t timeMsec, const View* view) const {
    return m_lastModRightClick.view == view
        && timeMsec - m_lastModRightClick.timeMsec <= kDoubleClickMsec
        && std::abs(m_cursor->x - m_lastModRightClick.x) <= kDoubleClickSlop
        && std::abs(m_cursor->y - m_lastModRightClick.y) <= kDoubleClickSlop;
  }

  void Cursor::recordModRightClick(uint32_t timeMsec, View* view) {
    m_lastModRightClick = ModRightClick{timeMsec, m_cursor->x, m_cursor->y, view};
  }

  void Cursor::promotePendingModRightResize(double nextX, double nextY) {
    const auto* pending = std::get_if<PendingResizeGrab>(&m_grab);
    if (pending == nullptr) {
      return;
    }
    if (m_context.model.session.locked()) {
      resetMode();
      return;
    }
    if (std::abs(nextX - pending->startX) <= kDoubleClickSlop
        && std::abs(nextY - pending->startY) <= kDoubleClickSlop) {
      return;
    }
    const PendingResizeGrab grab = *pending;
    // A drag is not a double-click's first press.
    m_lastModRightClick = ModRightClick{};
    beginResize(grab.view, grab.edges, grab.button);
  }

  void Cursor::processButton(uint32_t timeMsec, uint32_t button, wl_pointer_button_state state) {
    endShake();
    flushMotion();
    std::optional<Keybind> release;
    if (state == WL_POINTER_BUTTON_STATE_RELEASED) {
      if (const auto it = m_releaseBinds.find(button); it != m_releaseBinds.end()) {
        release = std::move(it->second);
        m_releaseBinds.erase(it);
      }
    }
    dispatchButton(timeMsec, button, state);
    // A release that no client got, taken by a grab or a drag, ends no tap.
    if (button == BTN_LEFT && state == WL_POINTER_BUTTON_STATE_RELEASED) {
      endTapPress(false);
    }
    // A mouse bind's release action runs after the release has ended any grab it held.
    if (release) {
      m_context.keybinds.runReleasePhase(*release);
    }
  }

  void Cursor::beginTapPress(wlr_surface* surface, bool pen) {
    endTapPress(false);
    InputMethodRelay* relay = m_context.parts.inputMethodRelay.get();
    if (relay == nullptr || surface == nullptr) {
      return;
    }
    const auto contact = pen ? TextFieldTap::Contact::Pen : TextFieldTap::Contact::Pointer;
    const int32_t id = pen ? TextFieldTap::kPenId : TextFieldTap::kPointerId;
    if (relay->tapDown(contact, surface, id, m_cursor->x, m_cursor->y)) {
      m_tapPress = id;
    }
  }

  void Cursor::followTapPress() {
    if (!m_tapPress) {
      return;
    }
    if (InputMethodRelay* relay = m_context.parts.inputMethodRelay.get()) {
      relay->tapMotion(*m_tapPress, m_cursor->x, m_cursor->y);
    }
  }

  void Cursor::endTapPress(bool lifted) {
    if (!m_tapPress) {
      return;
    }
    const int32_t id = *std::exchange(m_tapPress, std::nullopt);
    if (InputMethodRelay* relay = m_context.parts.inputMethodRelay.get()) {
      if (lifted) {
        relay->tapUp(id);
      } else {
        relay->tapDrop(id);
      }
    }
  }

  void Cursor::dispatchButton(uint32_t timeMsec, uint32_t button, wl_pointer_button_state state) {
    if (m_trackerDrag && m_trackerDrag->claimed) {
      // The claimed drag swallows every button until the left one comes up. A release it takes is the one a
      // swallowed press waited for; left on the list it would swallow the next, unrelated release.
      if (state == WL_POINTER_BUTTON_STATE_RELEASED) {
        std::erase(m_swallowedButtons, button);
      }
      if (state == WL_POINTER_BUTTON_STATE_RELEASED && button == BTN_LEFT) {
        m_context.model.protocols.dskSurfaces->endSwipe(timeMsec);
        m_trackerDrag.reset();
        refreshPointerFocus();
      }
      // Counts as activity like any other button event: a hide timer that fired while the button was held has
      // disarmed itself, and only activity arms it again.
      noteActivity();
      return;
    }
    if (state == WL_POINTER_BUTTON_STATE_RELEASED) {
      m_trackerDrag.reset();
    } else if (
        button == BTN_LEFT && m_context.model.protocols.dskSurfaces != nullptr && !m_context.model.session.locked()
    ) {
      const wlr_seat_pointer_state& pointer = m_context.above.seat->wlr()->pointer_state;
      if (pointer.focused_surface != nullptr) {
        if (const std::optional<bool> horizontal = m_context.model.protocols.dskSurfaces->dragAxisHorizontal(
                pointer.focused_surface, pointer.sx, pointer.sy
            )) {
          m_trackerDrag = TrackerDrag{
              .surface = pointer.focused_surface,
              .sx = pointer.sx,
              .sy = pointer.sy,
              .startX = m_cursor->x,
              .startY = m_cursor->y,
              .horizontal = *horizontal,
          };
        }
      }
    }
    if (state == WL_POINTER_BUTTON_STATE_RELEASED && m_clientPointerPress && m_clientPointerPress->button == button) {
      m_clientPointerPress.reset();
    }
    noteActivity();
    if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
      m_context.requests.notifyInputActivity();
    } else {
      m_context.requests.notifyIdleActivity();
    }
    if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
      cancelHotCorner();
      m_context.keybinds.cancelModifierTap();
      // Any pointer press cancels the confirmation without being consumed; the
      // click still reaches whatever it hit.
      if (QuitConfirm* confirm = m_context.parts.quitConfirm.get(); confirm != nullptr && confirm->visible()) {
        m_context.requests.dismissConfirmation();
      }
      // A press outside an open shell panel closes it and still reaches what it hit.
      const wlr_seat_pointer_state& pointer = m_context.above.seat->wlr()->pointer_state;
      if (m_context.parts.focusGrabs != nullptr && pointer.button_count == 0) {
        m_context.parts.focusGrabs->press(pointer.focused_surface);
      }
    }

    // Config mouse binds win over the overview and the built-in Mod+drag / Mod+resize grabs. Presses consumed here
    // swallow their paired release so clients never see an unmatched release.
    if (state == WL_POINTER_BUTTON_STATE_PRESSED && isPassthrough()) {
      const uint32_t modifiers = m_context.keyboards.modifiers();
      bool mouseBindExecuted = false;
      const std::optional<Keybind> bound = m_context.keybinds.handleMouseBind(button, modifiers, &mouseBindExecuted);
      if (bound.has_value()) {
        if (mouseBindExecuted
            && bound->action == KeybindAction::LayoutScrollDrag
            && m_context.parts.gestures->beginPointerScroll(m_cursor->x, m_cursor->y)) {
          setActiveConstraint(nullptr);
          m_grab = ScrollDragGrab{
              .button = button,
              .lastX = m_cursor->x,
              .lastY = m_cursor->y,
          };
          m_grabButton = button;
          setCompositorCursor("grabbing");
          clearPointerFocus();
          return;
        }
        if (std::optional<Keybind> phase = m_context.keybinds.releasePhase(*bound)) {
          m_releaseBinds.insert_or_assign(button, std::move(*phase));
        }
        m_swallowedButtons.push_back(button);
        return;
      }
    }
    if (state == WL_POINTER_BUTTON_STATE_RELEASED && button == BTN_LEFT && m_ssdButtonPress.view != nullptr) {
      const SsdButtonPress press = m_ssdButtonPress;
      m_ssdButtonPress = {};
      if (press.view->ssdFrame() != nullptr)
        press.view->ssdFrame()->setPressed(SsdFramePart::None);
      const auto hit = m_context.focus.ssdFrameAt(m_cursor->x, m_cursor->y);
      if (hit
          && hit->view == press.view
          && hit->part == press.part
          && m_context.focus.exclusiveKeyboardLayer() == nullptr
          && !press.view->blocked()) {
        if (press.part == SsdFramePart::Close) {
          press.view->requestClose();
        } else if (press.part == SsdFramePart::Maximize && press.view->ssdFrame()->maximizeEnabled()) {
          const bool maximized =
              press.view->maximizedToEdges() || press.view->scheduledMaximized() || press.view->floatingMaximized();
          press.view->setMaximizedLikeClientRequest(!maximized);
        } else if (press.part == SsdFramePart::Minimize) {
          press.view->requestMinimize();
        }
      }
    }
    if (state == WL_POINTER_BUTTON_STATE_RELEASED && std::erase(m_swallowedButtons, button) > 0) {
      return;
    }

    // A client data-device drag owns the seat grab. Its initiating release must reach wlroots even when the drag began
    // from a panel over the overview. Otherwise the drag icon and both input grabs remain active indefinitely.
    if (wlr_seat* seat = m_context.above.seat->wlr(); seat->drag != nullptr) {
      m_context.above.seat->notifyPointerModifiers();
      if (state == WL_POINTER_BUTTON_STATE_RELEASED) {
        m_context.above.seat->toplevelDrags().dropWithoutTarget(button);
      }
      wlr_seat_pointer_notify_button(seat, timeMsec, button, state);
      if (seat->drag == nullptr) {
        // The drag grab suppressed normal pointer motion. Re-run hit testing at
        // the unchanged position so the client can restore its hover cursor.
        processMotion(timeMsec, m_cursor->x, m_cursor->y);
      }
      return;
    }

    // An interactive pointer operation ends only when its initiating button is released.
    if (m_grabButton != 0 && button != m_grabButton) {
      if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
        m_swallowedButtons.push_back(button);
        toggleDragTarget(button);
      }
      return;
    }

    if (state == WL_POINTER_BUTTON_STATE_RELEASED) {
      if (auto* grab = std::get_if<ScrollDragGrab>(&m_grab)) {
        if (button == grab->button) {
          m_context.parts.gestures->endPointerScroll(m_context.model.session.locked(), timeMsec);
          resetMode();
          // The grab cleared client focus on press and consumed every motion. Restore pointer delivery at the final
          // position without letting this synthetic pass override the column selected by the gesture.
          processMotion(timeMsec, m_cursor->x, m_cursor->y, false);
        }
        return;
      }
    }

    // A client that received the press owns the implicit grab, so its release
    // reaches it even though the overview now owns the pointer. Otherwise the
    // button stays down in that client for good.
    const bool releasesClientGrab = state == WL_POINTER_BUTTON_STATE_RELEASED && pointerFocusPinned();

    // The Snap Layouts flyout takes a press on itself; a press elsewhere closes it and goes on as usual.
    if (SnapFlyout* flyout = m_context.parts.snapFlyout.get(); flyout != nullptr
        && flyout->active()
        && state == WL_POINTER_BUTTON_STATE_PRESSED
        && !m_context.model.session.locked()
        && flyout->press(m_cursor->x, m_cursor->y)) {
      m_swallowedButtons.push_back(button);
      return;
    }
    if (SnapAssist* assist = m_context.parts.snapAssist.get(); assist != nullptr
        && assist->active()
        && state == WL_POINTER_BUTTON_STATE_PRESSED
        && !m_context.model.session.locked()
        && assist->press(m_cursor->x, m_cursor->y)) {
      m_swallowedButtons.push_back(button);
      return;
    }

    // Overview owns the pointer while it is up: cards are its own hit-test surface and the desktop underneath is inert.
    // Top/overlay layer surfaces (panels) stay fully interactive.
    if (Overview* overview = m_context.parts.overview.get();
        overview != nullptr && overview->active() && !m_context.model.session.locked() && !releasesClientGrab) {
      const bool pressed = state == WL_POINTER_BUTTON_STATE_PRESSED;
      double sx = 0;
      double sy = 0;
      wlr_surface* surface = nullptr;
      LayerSurface* layer = nullptr;
      m_context.focus.viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, &layer);
      wlr_seat* seat = m_context.above.seat->wlr();
      if (overviewPassthroughLayer(layer) && !overview->dragging()) {
        // A press the overview took and released over a panel does nothing there: it ends the overview's hold.
        if (!pressed && button == BTN_LEFT) {
          overview->cancelDrag(ov::HoldSource::pointer());
        }
        if (surface != nullptr) {
          setPointerFocus(surface, sx, sy, timeMsec);
        }
        m_context.above.seat->notifyPointerModifiers();
        wlr_seat_pointer_notify_button(seat, timeMsec, button, state);
        if (pressed && button == BTN_LEFT) {
          beginTapPress(surface, m_buttonFromPen);
        }
        // The popup's xdg-shell grab already owns focus. Refocusing its parent layer would end the keyboard grab, whose
        // wlroots cancel handler also ends the pointer grab before the menu receives the matching release.
        if (pressed && !isXdgPopupSurface(surface)) {
          layer->focus();
        }
        return;
      }
      // A touchpad's middle button is a 3-finger tap, too easy to make by accident to close a window with.
      if (button == BTN_MIDDLE && m_buttonFromTouchpad) {
        return;
      }
      if (!overview->interactive()) {
        holdCloseButton(button, pressed);
      }
      overview->handleButton(button, pressed, m_cursor->x, m_cursor->y, timeMsec, ov::HoldSource::pointer());
      return;
    }

    if (state == WL_POINTER_BUTTON_STATE_RELEASED) {
      if (auto* grab = std::get_if<MoveGrab>(&m_grab)) {
        if (grab->pending) {
          resetMode();
        } else {
          finishMove();
        }
        return;
      }
      if (auto* grab = std::get_if<TiledResizeGrab>(&m_grab)) {
        if (grab->deferred && grab->session != nullptr && grab->workspace != nullptr) {
          grab->session->applyDelta(
              m_cursor->x - grab->startX, m_cursor->y - grab->startY, grab->workspace->tiledArea()
          );
        }
        if (grab->workspace != nullptr) {
          if (grab->workspace->focusedView() == grab->view) {
            grab->workspace->reevaluateFocusedColumn();
          }
          grab->workspace->markArrange(true);
        }
        resetMode();
        return;
      }
      if (std::holds_alternative<FloatingResizeGrab>(m_grab)) {
        resetMode();
        return;
      }
      if (const auto* pending = std::get_if<PendingResizeGrab>(&m_grab)) {
        revealClickedTile(pending->view);
        // A deferred Mod+right resize that never left the click's slop ends as
        // a plain click. Its press reached no client, so swallow the release
        // too rather than deliver an unmatched one; the click pair stays
        // recorded for the double-click.
        resetMode();
        return;
      }
      m_context.above.seat->notifyPointerModifiers();
      wlr_seat_pointer_notify_button(m_context.above.seat->wlr(), timeMsec, button, state);
      if (button == BTN_LEFT) {
        endTapPress(true);
      }

      // After the final release, realign pointer focus (pinned by the implicit grab) with the surface under the cursor,
      // retaining panel focus in overview so release-driven menus keep their pointer anchor.
      if (m_context.above.seat->wlr()->pointer_state.button_count == 0) {
        refreshPointerFocus();
      }

      resetMode();
      return;
    }

    // An implicit grab belongs to the surface that received the first press.
    // Route additional presses there until every button has been released.
    if (wlr_seat* seat = m_context.above.seat->wlr(); seat->drag == nullptr
        && seat->pointer_state.button_count > 0
        && seat->pointer_state.focused_surface != nullptr) {
      m_context.above.seat->notifyPointerModifiers();
      wlr_seat_pointer_notify_button(seat, timeMsec, button, state);
      return;
    }

    double sx = 0;
    double sy = 0;
    wlr_surface* surface = nullptr;
    LayerSurface* layer = nullptr;
    View* view = m_context.focus.viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, &layer);

    if (m_context.model.session.locked()) {
      m_context.above.seat->notifyPointerModifiers();
      wlr_seat_pointer_notify_button(m_context.above.seat->wlr(), timeMsec, button, state);
      if (button == BTN_LEFT && state == WL_POINTER_BUTTON_STATE_PRESSED) {
        beginTapPress(surface, m_buttonFromPen);
      }
      if (surface != nullptr) {
        if (wlr_session_lock_surface_v1* lockSurface = wlr_session_lock_surface_v1_try_from_wlr_surface(surface)) {
          if (auto* node = static_cast<LockSurface*>(lockSurface->data)) {
            node->focus();
          }
        }
      }
      return;
    }

    // Scene hit testing lets covered chrome stay covered by windows and panels. Mod+left and Mod+right on the frame
    // grab the window as they do on its content.
    const bool modHeld = (m_context.keyboards.modifiers() & m_context.keybinds.modKey()) != 0;
    const bool modGrab = modHeld && (button == BTN_LEFT || button == BTN_RIGHT);
    if (m_context.focus.exclusiveKeyboardLayer() == nullptr
        && isPassthrough()
        && !wlr_seat_pointer_has_grab(m_context.above.seat->wlr())) {
      if (const auto hit = m_context.focus.ssdFrameAt(m_cursor->x, m_cursor->y); hit && modGrab) {
        view = hit->view;
      } else if (hit) {
        View* target = hit->view;
        clearPointerFocus();
        if (button == BTN_LEFT && hit->part == SsdFramePart::Resize) {
          m_context.focus.focusView(target, FocusReason::Grab);
          if (beginResize(target, hit->edges, button))
            return;
        } else if (button == BTN_LEFT && hit->part == SsdFramePart::TitleBar) {
          m_context.focus.focusView(target, FocusReason::PointerPress);
          if (!titleBarDoubleClick(target, timeMsec, m_cursor->x, m_cursor->y) && beginMove(target, button, true))
            return;
        } else if (
            button == BTN_LEFT
            && !target->blocked()
            && (hit->part == SsdFramePart::Close
                || hit->part == SsdFramePart::Minimize
                || (hit->part == SsdFramePart::Maximize && target->ssdFrame()->maximizeEnabled()))
        ) {
          m_context.focus.focusView(target, FocusReason::PointerPress);
          m_ssdButtonPress = {target, hit->part};
          target->ssdFrame()->setPressed(hit->part);
        } else if (button == BTN_RIGHT && hit->part != SsdFramePart::Resize) {
          m_context.focus.focusView(target, FocusReason::PointerPress);
          if (DesktopShell* shell = m_context.parts.desktopShell.get()) {
            shell->showWindowMenu(*target, m_cursor->x, m_cursor->y);
          }
        }
        m_swallowedButtons.push_back(button);
        return;
      }
    }

    // A press on a tab bar is the compositor's: no client sees it or its release. The left button selects the tab and
    // holds it, so dragging it past the threshold pulls it out of its column like any tiled window.
    if (const std::optional<TabHit> hit = tabBarHitAt(m_context, m_cursor->x, m_cursor->y, surface, view, layer)) {
      const bool keyboardFree = m_context.focus.exclusiveKeyboardLayer() == nullptr;
      Workspace* home = hit->tab->workspace();
      if (hit->part != TabBarPart::Tab) {
        // A cycle button selects the tab before or after the one on show, wrapping at the ends.
        if (button == BTN_LEFT && keyboardFree && home != nullptr) {
          if (View* target = home->tabs().cycleFrom(hit->tab, hit->part == TabBarPart::PreviousTab ? -1 : 1)) {
            m_context.focus.focusView(target, FocusReason::PointerPress);
          }
        }
      } else if (button == BTN_LEFT && keyboardFree) {
        m_context.focus.focusView(hit->tab, FocusReason::PointerPress);
        if (beginMove(hit->tab, button)) {
          return;
        }
      } else if (
          button == BTN_MIDDLE && keyboardFree && home != nullptr && home->layoutConfig().tabs.middleClickCloses
      ) {
        hit->tab->requestClose();
      } else if (button == BTN_RIGHT && keyboardFree) {
        m_context.focus.focusView(hit->tab, FocusReason::PointerPress);
        if (DesktopShell* shell = m_context.parts.desktopShell.get()) {
          shell->showWindowMenu(*hit->tab, m_cursor->x, m_cursor->y);
        }
      }
      m_swallowedButtons.push_back(button);
      return;
    }

    if (button == BTN_LEFT && modHeld && view != nullptr) {
      m_context.focus.focusView(view, FocusReason::Grab);
      beginMove(view, button);
      return;
    }
    if (button == BTN_RIGHT && modHeld && view != nullptr) {
      m_context.focus.focusView(view, FocusReason::Grab);
      if (inputSettings().modRightDoubleClick == ModRightDoubleClick::None) {
        beginResize(view, view->tiled() ? 0 : floatResizeEdges(view), button);
        return;
      }
      // A second Mod+right-click on the same window within the double-click
      // window applies the opposite maximize state with a titlebar
      // double-click's semantics. The direction is read at this press: the
      // first press only holds a deferred grab (below), so no grab has
      // perturbed the maximize state in between.
      if (isModRightDoubleClick(timeMsec, view)) {
        // Completing a pair clears the record so a third rapid click starts a
        // fresh window. No grab owns this press, so its release would reach the
        // client unmatched; swallow both like the tab-bar path does.
        m_lastModRightClick = ModRightClick{};
        m_swallowedButtons.push_back(button);
        const bool wasMaximized = view->maximizedToEdges() || view->scheduledMaximized() || view->floatingMaximized();
        view->setMaximizedLikeClientRequest(!wasMaximized);
        return;
      }
      recordModRightClick(timeMsec, view);
      // Defer the grab until the pointer leaves the slop: a grab would drop the
      // maximize state the second click reads. Edges are snapshotted at the
      // press point; a press proposing none is a plain click.
      const uint32_t edges = view->tiled() ? tiledResizeEdges(view, m_cursor->x, m_cursor->y) : floatResizeEdges(view);
      if (edges != 0) {
        m_grab = PendingResizeGrab{
            .view = view,
            .button = button,
            .startX = m_cursor->x,
            .startY = m_cursor->y,
            .edges = edges,
            .workspace = view->tiled() ? view->workspace() : nullptr,
            .layout = view->tiled() && view->workspace() != nullptr ? &view->workspace()->layout() : nullptr,
        };
        m_grabButton = button;
        updateInteractiveCursor(view);
      } else if (view->tiled()) {
        revealClickedTile(view);
      }
      return;
    }

    // Pointer focus must match the surface under the cursor before the button
    // event so wl_data_device drag serial validation succeeds.
    wlr_seat* seat = m_context.above.seat->wlr();
    if (surface != nullptr) {
      setPointerFocus(surface, sx, sy, timeMsec);
    } else {
      clearPointerFocus();
    }

    m_context.above.seat->notifyPointerModifiers();
    const uint32_t serial = wlr_seat_pointer_notify_button(seat, timeMsec, button, state);
    // Before the focus moves, which the tap has to see.
    if (state == WL_POINTER_BUTTON_STATE_PRESSED && serial != 0 && button == BTN_LEFT) {
      beginTapPress(surface, m_buttonFromPen);
    }
    if (state == WL_POINTER_BUTTON_STATE_PRESSED && serial != 0 && seat->pointer_state.button_count == 1) {
      m_clientPointerPress =
          ClientPointerPress{.button = button, .serial = serial, .timeMsec = timeMsec, .x = m_cursor->x, .y = m_cursor->y};
      m_lastClientPress = m_clientPointerPress;
      if (view != nullptr) {
        view->ping();
      }
    }
    if (layer != nullptr) {
      if (!isXdgPopupSurface(surface)) {
        layer->focus();
      }
    } else if (m_context.focus.exclusiveKeyboardLayer() == nullptr) {
      if (view != nullptr) {
        if (!isXdgPopupSurface(surface)) {
          m_context.focus.focusView(view, FocusReason::PointerPress);
        }
      } else if (surface == nullptr || wlr_xwayland_surface_try_from_wlr_surface(surface) == nullptr) {
        // A press on an override-redirect X11 menu leaves the keyboard with the menu.
        m_context.focus.refocusExplicit(m_context.model.screens.at(m_cursor->x, m_cursor->y));
      }
    }
  }

  void Cursor::holdCloseButton(uint32_t button, bool pressed) {
    if (pressed) {
      m_closeHeldPresses.push_back(CloseHeldPress{.button = button});
      return;
    }
    const auto held = std::ranges::find_if(m_closeHeldPresses, [button](const CloseHeldPress& press) {
      return press.button == button && !press.released;
    });
    if (held != m_closeHeldPresses.end()) {
      held->released = true;
    }
  }

  void Cursor::dropCloseHeldInput() {
    m_closeHeldPresses.clear();
    m_closeHeldTouch.reset();
  }

  void Cursor::deliverCloseHeldInput() {
    const std::vector<CloseHeldPress> presses = std::exchange(m_closeHeldPresses, {});
    const std::optional<CloseHeldTouch> touch = std::exchange(m_closeHeldTouch, std::nullopt);
    if (m_context.model.session.locked()) {
      return;
    }
    const uint32_t timeMsec = monotonicMsec();
    for (const CloseHeldPress& press : presses) {
      processButton(timeMsec, press.button, WL_POINTER_BUTTON_STATE_PRESSED);
      if (press.released) {
        processButton(timeMsec, press.button, WL_POINTER_BUTTON_STATE_RELEASED);
      }
    }
    if (touch) {
      touchDown(timeMsec, touch->touchId, touch->lastX, touch->lastY);
      if (touch->up) {
        touchUp(timeMsec, touch->touchId);
      }
      handleTouchFrame();
    }
  }

  void Cursor::handleAxis(void* data) {
    flushMotion();
    auto* event = static_cast<wlr_pointer_axis_event*>(data);
    if (InputCapture* capture = m_context.parts.inputCapture.get();
        capture != nullptr && (capture->capabilities() & 2U) != 0) {
      m_context.requests.notifyIdleActivity();
      if (m_context.requests.physicalInputDevice(&event->pointer->base)) {
        capture->captureAxis(event->time_msec, event->orientation, event->delta, event->delta_discrete);
      }
      return;
    }
    noteActivity();
    if (event->delta == 0 && event->delta_discrete == 0) {
      m_context.requests.notifyIdleActivity();
      // The end of a scroll is no new input.
      m_context.keybinds.cancelModifierTap();
    } else {
      m_context.requests.notifyInputActivity();
      m_context.requests.otherInputUsed();
    }
    cancelHotCorner();

    const uint32_t modifiers = m_context.keyboards.modifiers();
    const uint32_t effective = modifiers & ~(WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2);

    // Determine this event's signed wheel direction from delta and orientation.
    const bool isVertical = event->orientation == WL_POINTER_AXIS_VERTICAL_SCROLL;
    const double rawDelta = event->delta_discrete != 0 ? static_cast<double>(event->delta_discrete) : event->delta;
    WheelDirection eventDir;
    if (isVertical) {
      eventDir = rawDelta < 0 ? WheelDirection::Up : WheelDirection::Down;
    } else {
      eventDir = rawDelta < 0 ? WheelDirection::Left : WheelDirection::Right;
    }

    const bool shiftWheel = effective == WLR_MODIFIER_SHIFT && event->source != WL_POINTER_AXIS_SOURCE_FINGER;
    const bool boundShiftWheel =
        shiftWheel && std::ranges::any_of(keybindSettings(), [&](const Keybind& bind) {
          return bind.submap == m_context.keybinds.activeSubmap()
              && bind.wheel == eventDir
              && effective == (bind.modifiers | (bind.useMod ? m_context.keybinds.modKey() : 0));
        });
    // Shift maps vertical wheel travel onto the horizontal axis. Explicit bindings and panels keep their input.
    if (Overview* overview = m_context.parts.overview.get();
        overview != nullptr && overview->active() && (effective == 0 || (shiftWheel && !boundShiftWheel))) {
      double sx = 0;
      double sy = 0;
      wlr_surface* surface = nullptr;
      LayerSurface* layer = nullptr;
      m_context.focus.viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, &layer);
      if (!overviewPassthroughLayer(layer)) {
        if (!overview->interactive()) {
          return;
        }
        if (event->source == WL_POINTER_AXIS_SOURCE_FINGER) {
          resetWheelAccumulation();
          // libinput already applies natural scrolling to axis events.
          overview->handleTouchpadAxis(
              event->pointer, isVertical, event->delta, event->time_msec, m_cursor->x, m_cursor->y
          );
          return;
        }
        const bool overviewVertical = isVertical && !shiftWheel;
        const int axis = overviewVertical ? 0 : 1;
        const double factor =
            overviewVertical ? overviewSettings().scrollFactorVertical : overviewSettings().scrollFactorHorizontal;
        m_wheelAccum[axis] +=
            (event->delta_discrete != 0 ? static_cast<double>(event->delta_discrete) / 120.0 : event->delta / 15.0)
            * factor;
        double& accumulated = m_wheelAccum[axis];
        while (std::abs(accumulated) >= 1.0) {
          overview->handleAxisNotch(overviewVertical, accumulated, m_cursor->x, m_cursor->y);
          accumulated -= std::copysign(1.0, accumulated);
        }
        return;
      }
    }

    // The axis is not going to the filmstrip: a modifier chord, a panel underneath, or no overview at all. Whatever
    // gesture was in flight has lost its input stream.
    if (Overview* overview = m_context.parts.overview.get()) {
      overview->cancelNavigation();
    }
    // A stop carries no direction: it ends the client's scroll stream (axis_stop), whatever modifiers are held now.
    if (event->delta == 0 && event->delta_discrete == 0) {
      m_fingerRemainder[isVertical ? 0 : 1].reset();
      wlr_seat_pointer_notify_axis(
          m_context.above.seat->wlr(), event->time_msec, event->orientation, 0, 0, event->source,
          event->relative_direction
      );
      return;
    }
    // Arm only when a bind matches this exact direction and modifier set.
    bool armed = false;
    for (const Keybind& bind : keybindSettings()) {
      if (bind.wheel != eventDir) {
        continue;
      }
      const uint32_t expected = bind.modifiers | (bind.useMod ? m_context.keybinds.modKey() : 0);
      if (effective == expected) {
        armed = true;
        break;
      }
    }

    const int orientation = isVertical ? 0 : 1;
    // An unmodified wheel over a tab bar steps through its tabs.
    if (!armed && effective == 0 && scrollTabBar(event, orientation)) {
      return;
    }
    if (!armed) {
      m_wheelAccum[orientation] = 0;
      sendAxis(*event, isVertical);
      return;
    }

    // Accumulate normalized notches.
    const double notches =
        event->delta_discrete != 0 ? static_cast<double>(event->delta_discrete) / 120.0 : event->delta / 15.0;
    m_wheelAccum[orientation] += notches;

    double& acc = m_wheelAccum[orientation];
    while (std::abs(acc) >= 1.0) {
      WheelDirection direction;
      if (isVertical) {
        direction = acc < 0 ? WheelDirection::Up : WheelDirection::Down;
      } else {
        direction = acc < 0 ? WheelDirection::Left : WheelDirection::Right;
      }
      if (m_context.keybinds.handleWheelBind(direction, modifiers)) {
        // A wheel action can move the strip without pointer motion. Recompute
        // the active target so release drops where the pointer now points.
        updateDropTarget();
      }
      acc -= std::copysign(1.0, acc);
    }
  }

  void Cursor::sendAxis(const wlr_pointer_axis_event& event, bool isVertical) {
    wlr_surface* focused = m_context.above.seat->wlr()->pointer_state.focused_surface;
    wlr_surface* root = focused != nullptr ? wlr_surface_get_root_surface(focused) : nullptr;
    View* view = root != nullptr ? View::fromSurface(root) : nullptr;
    const std::optional<double> rule = view != nullptr ? view->touchpadScrollFactor() : std::nullopt;
    double delta =
        event.delta * (isTouchpad(event.pointer) ? configuredScrollFactor(isVertical) * rule.value_or(1.0) : 1.0);
    // A window rule is the user's own choice for the app.
    if (!rule && event.source == WL_POINTER_AXIS_SOURCE_FINGER && event.delta_discrete == 0 && root != nullptr) {
      // An X11 menu is a window without a view.
      const wlr_xwayland_surface* x11 = wlr_xwayland_surface_try_from_wlr_surface(root);
      const double scale = m_fingerScroll->scale(x11 != nullptr ? x11->pid : surfaceClientPid(root), x11 != nullptr);
      if (scale != 1.0) {
        delta = m_fingerRemainder[isVertical ? 0 : 1].take(delta * scale, x11 != nullptr);
        if (delta == 0.0) {
          return;
        }
      }
    }
    wlr_seat_pointer_notify_axis(
        m_context.above.seat->wlr(), event.time_msec, event.orientation, delta, event.delta_discrete, event.source,
        event.relative_direction
    );
  }

  bool Cursor::scrollTabBar(const wlr_pointer_axis_event* event, int orientation) {
    double sx = 0;
    double sy = 0;
    wlr_surface* surface = nullptr;
    LayerSurface* layer = nullptr;
    View* view = m_context.focus.viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, &layer);
    const std::optional<TabHit> hit = tabBarHitAt(m_context, m_cursor->x, m_cursor->y, surface, view, layer);
    Workspace* workspace = hit ? hit->tab->workspace() : nullptr;
    if (workspace == nullptr || !workspace->layoutConfig().tabs.scrollSwitchesTabs) {
      return false;
    }
    double& accumulated = m_wheelAccum[orientation];
    accumulated +=
        event->delta_discrete != 0 ? static_cast<double>(event->delta_discrete) / 120.0 : event->delta / 15.0;
    while (std::abs(accumulated) >= 1.0) {
      const int direction = accumulated < 0 ? -1 : 1;
      accumulated -= direction;
      if (View* target = workspace->tabs().stepFrom(hit->tab, direction)) {
        m_context.focus.focusView(target, FocusReason::PointerPress);
      }
    }
    return true;
  }

  void Cursor::handleFrame() {
    if (InputCapture* capture = m_context.parts.inputCapture.get();
        capture != nullptr && capture->captureFrame(monotonicMsec())) {
      return;
    }
    if (Overview* overview = m_context.parts.overview.get()) {
      overview->handleTouchpadFrame();
    }
    // The move this frame event closes is still waiting: its own frame event follows it.
    if (!m_waitingMotion) {
      wlr_seat_pointer_notify_frame(m_context.above.seat->wlr());
    }
  }

  bool Cursor::motionWaits() const {
    const wlr_seat* seat = m_context.above.seat->wlr();
    if (!isPassthrough()
        || m_trackerDrag
        || m_activeConstraint != nullptr
        || seat->drag != nullptr
        || !m_heldButtons.empty()) {
      return false;
    }
    wlr_surface* surface = seat->pointer_state.focused_surface;
    if (surface == nullptr) {
      return true;
    }
    const wl_client* client = wl_resource_get_client(surface->resource);
    wlr_relative_pointer_v1* relative = nullptr;
    wl_list_for_each(relative, &m_protocols.relativePointers->relative_pointers, link) {
      if (wl_resource_get_client(relative->resource) == client) {
        return false;
      }
    }
    // Most games say nothing about themselves, but they fill the screen.
    const View* view = View::fromSurface(surface);
    return m_context.model.ports.activity->surfaceContentType(surface) != ContentType::Game
        && m_context.model.ports.activity->surfaceContentType(wlr_surface_get_root_surface(surface))
        != ContentType::Game
        && (view == nullptr || !view->currentFullscreen());
  }

  void Cursor::queueMotion(uint32_t timeMsec, double oldX, double oldY) {
    if (m_waitingMotion) {
      oldX = m_waitingMotion->oldX;
      oldY = m_waitingMotion->oldY;
    }
    Output* output = motionWaits() ? m_context.model.screens.at(m_cursor->x, m_cursor->y) : nullptr;
    // Headless and nested outputs report no refresh: 60 Hz.
    const uint64_t refreshMhz = output != nullptr && output->wlr()->refresh > 0 ? output->wlr()->refresh : 60'000;
    if (output != nullptr
        && output->wlr()->enabled
        && (monotonicNsec() - m_motionShownNs) * refreshMhz < 1'000'000'000'000) {
      m_waitingMotion = {.timeMsec = timeMsec, .oldX = oldX, .oldY = oldY};
      output->requestFrame();
      // Its action can turn this output off, which its own frame must not do.
      updateHotCorner();
      return;
    }
    processMotion(timeMsec, oldX, oldY);
  }

  void Cursor::flushMotion() {
    flushGrabMotion();
    if (const auto waiting = std::exchange(m_waitingMotion, std::nullopt)) {
      processMotion(waiting->timeMsec, waiting->oldX, waiting->oldY);
      wlr_seat_pointer_notify_frame(m_context.above.seat->wlr());
    }
  }

  void Cursor::deferGrabMotion() {
    m_grabMotionPending = true;
    const View* view = grabbedView();
    bool drawn = false;
    for (const auto& output : m_context.model.screens.all()) {
      const wlr_box screen = output->layoutBox();
      wlr_box common{};
      if (output->wlr()->enabled
          && (wlr_box_contains_point(&screen, m_cursor->x, m_cursor->y)
              || (view != nullptr && wlr_box_intersection(&common, &screen, &view->presentedBox())))) {
        output->requestFrame();
        drawn = true;
      }
    }
    if (!drawn) {
      flushGrabMotion();
    }
  }

  void Cursor::flushGrabMotion() {
    if (!std::exchange(m_grabMotionPending, false)) {
      return;
    }
    if (m_context.model.session.locked()) {
      resetMode();
    } else if (std::holds_alternative<MoveGrab>(m_grab)) {
      processMove();
      updateDropTarget();
      const auto* grab = std::get_if<MoveGrab>(&m_grab);
      if (inputSettings().windowSnapping && grab != nullptr && grab->target == DragTarget::Floating && !m_toplevelDrag) {
        updateSnapPreview();
      } else {
        clearSnapPreview();
      }
    } else if (std::holds_alternative<FloatingResizeGrab>(m_grab)) {
      processResize();
    } else if (std::holds_alternative<TiledResizeGrab>(m_grab)) {
      processResizeTile();
    }
  }

  void Cursor::processMotion(uint32_t timeMsec, double oldX, double oldY, bool allowFocusChange) {
    m_waitingMotion.reset();
    m_motionShownNs = monotonicNsec();
    followTapPress();
    if (processTrackerDragMotion(timeMsec, oldX, oldY)) {
      return;
    }
    updateHotCorner();
    forwardEffectPointer();
    if (SnapFlyout* flyout = m_context.parts.snapFlyout.get(); flyout != nullptr && flyout->active()) {
      flyout->hover(m_cursor->x, m_cursor->y);
    }
    if (SnapAssist* assist = m_context.parts.snapAssist.get(); assist != nullptr && assist->active()) {
      assist->hover(m_cursor->x, m_cursor->y);
    }
    if (const wlr_drag* drag = m_context.above.seat->wlr()->drag; drag != nullptr && drag->dropped) {
      return;
    }
    if (auto* grab = std::get_if<ScrollDragGrab>(&m_grab)) {
      if (m_context.model.session.locked()) {
        m_context.parts.gestures->endPointerScroll(true, timeMsec);
        resetMode();
      } else {
        m_context.parts.gestures->updatePointerScroll(m_cursor->x - grab->lastX, m_cursor->y - grab->lastY, timeMsec);
        grab->lastX = m_cursor->x;
        grab->lastY = m_cursor->y;
      }
      return;
    }
    // Overview owns motion: cards follow a drag, panels keep passthrough, and
    // the inert desktop underneath never receives enter/motion or hover focus.
    if (Overview* overview = m_context.parts.overview.get(); overview != nullptr
        && overview->active()
        && !m_context.model.session.locked()
        && m_context.above.seat->wlr()->drag == nullptr) {
      overview->handleMotion(m_cursor->x, m_cursor->y, timeMsec, ov::HoldSource::pointer());
      if (overview->dragging()) {
        clearPointerFocus();
        return;
      }
      double sx = 0;
      double sy = 0;
      wlr_surface* surface = nullptr;
      LayerSurface* layer = nullptr;
      m_context.focus.viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, &layer);
      if (overviewPassthroughLayer(layer) && surface != nullptr) {
        setPointerFocus(surface, sx, sy, timeMsec);
        wlr_seat_pointer_notify_motion(m_context.above.seat->wlr(), timeMsec, sx, sy);
        return;
      }
      clearPointerFocus();
      if (!m_compositorOwnsCursor) {
        setXcursor("default");
      }
      return;
    }

    if (auto* grab = std::get_if<MoveGrab>(&m_grab)) {
      if (m_context.model.session.locked()) {
        resetMode();
      } else {
        if (grab->pending) {
          const double dx = m_cursor->x - grab->startX;
          const double dy = m_cursor->y - grab->startY;
          if (std::hypot(dx, dy) < Tokens::motionSlop) {
            return;
          }
          beginDrag(*grab);
        }
        deferGrabMotion();
        updateDataDragEdgeScroll();
        // A toplevel drag moves a real window while wlroots keeps delivering
        // data-device enter and motion to the surfaces underneath it.
        if (!m_toplevelDrag) {
          return;
        }
      }
    }
    if (std::holds_alternative<FloatingResizeGrab>(m_grab)) {
      if (m_context.model.session.locked()) {
        resetMode();
      } else {
        deferGrabMotion();
        return;
      }
    }
    if (std::holds_alternative<TiledResizeGrab>(m_grab)) {
      if (m_context.model.session.locked()) {
        resetMode();
      } else {
        deferGrabMotion();
        return;
      }
    }
    if (std::holds_alternative<PendingResizeGrab>(m_grab)) {
      // Motion inside the slop belongs to the deferred press, not to clients
      // or focus-follows-mouse.
      if (!m_context.model.session.locked()) {
        return;
      }
      resetMode();
    }

    wlr_seat* seat = m_context.above.seat->wlr();
    updateDataDragEdgeScroll();
    if (seat->drag == nullptr
        && seat->pointer_state.button_count > 0
        && seat->pointer_state.focused_surface != nullptr) {
      // Keep an implicit grab in the coordinate space established by the press. Re-resolving against the scene
      // would turn compositor-driven window animation into apparent pointer travel and make small clicks look like
      // client drags.
      const double scale = surfaceScale(seat->pointer_state.focused_surface);
      const double sx = seat->pointer_state.sx + ((m_cursor->x - oldX) * scale);
      const double sy = seat->pointer_state.sy + ((m_cursor->y - oldY) * scale);
      wlr_seat_pointer_notify_motion(seat, timeMsec, sx, sy);
      updateConstraintForSurface(seat->pointer_state.focused_surface);
      return;
    }
    updatePointerOutput(allowFocusChange);

    double sx = 0;
    double sy = 0;
    wlr_surface* surface = nullptr;
    LayerSurface* layer = nullptr;
    View* view = m_context.focus.viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, &layer);

    if (allowFocusChange
        && inputSettings().focus.followsMouseEnabled()
        && layer == nullptr
        && view != nullptr
        && view->mapped()) {
      view = hoverFocus(view, &surface, &sx, &sy, &layer, oldX, oldY);
    }

    if (surface != nullptr) {
      setPointerFocus(surface, sx, sy, timeMsec);
      wlr_seat_pointer_notify_motion(seat, timeMsec, sx, sy);
    } else {
      if (!m_compositorOwnsCursor) {
        setXcursor("default");
      }
      clearPointerFocus();
    }

    // Update the drag icon after seat motion so drop targets are recognized.
    if (seat->drag != nullptr && seat->drag->icon != nullptr) {
      wlr_scene_node_set_position(
          &m_context.model.layers.dragIcon()->node, static_cast<int>(m_cursor->x), static_cast<int>(m_cursor->y)
      );
    }

    const auto frameHit = syncSsdHover();
    View* frameView = frameHit ? frameHit->view : nullptr;
    if (m_ssdButtonPress.view != nullptr && m_ssdButtonPress.view->ssdFrame() != nullptr) {
      m_ssdButtonPress.view->ssdFrame()->setPressed(
          frameHit && frameView == m_ssdButtonPress.view && frameHit->part == m_ssdButtonPress.part
              ? m_ssdButtonPress.part
              : SsdFramePart::None
      );
    }
    updateConstraintForSurface(surface);
    updateInteractiveCursor(view);
  }

  void Cursor::updatePointerOutput(bool allowFocusChange) {
    // Crossing outputs updates keyboard / foreign-toplevel focus so clients that follow the
    // focused screen match preferredOutput() / workspace-switch behavior.
    const Output* under = m_context.model.screens.at(m_cursor->x, m_cursor->y);
    wlr_output* pointerOutput = under != nullptr ? under->wlr() : nullptr;
    if (pointerOutput != m_pointerOutput) {
      m_pointerOutput = pointerOutput;
      // `focused` in the workspaces payload is the active workspace of the cursor's output, so crossing heads changes
      // it even when no workspace activates: a switch to a workspace already active elsewhere only warps the cursor.
      m_context.model.ports.events->workspacesChanged();
      wlr_seat* seat = m_context.above.seat->wlr();
      const WorkspaceGroup* group = under != nullptr ? under->workspaceGroup() : nullptr;
      const Workspace* workspace = group != nullptr ? group->active() : nullptr;
      const auto& focus = inputSettings().focus;
      const bool follows =
          workspace != nullptr ? focus.followsMouseIn(workspace->layoutMode()) : focus.followsMouseEnabled();
      if (allowFocusChange
          && follows
          && !wlr_seat_pointer_has_grab(seat)
          && !wlr_seat_keyboard_has_grab(seat)
          && !m_context.model.session.locked()
          && m_context.focus.exclusiveKeyboardLayer() == nullptr) {
        m_context.focus.refocusExplicit(m_context.model.screens.fromWlr(pointerOutput));
      }
    }
  }

  View* Cursor::hoverFocus(
      View* view, wlr_surface** surface, double* sx, double* sy, LayerSurface** layer, double oldX, double oldY
  ) {
    wlr_seat* seat = m_context.above.seat->wlr();
    // Hover must preserve a popup's seat grabs. Transferring keyboard focus would cancel the grab and dismiss it.
    // Leave explicit focus actions and outside clicks free to transfer focus through their normal paths.
    if (seat->drag != nullptr
        || wlr_seat_pointer_has_grab(seat)
        || wlr_seat_keyboard_has_grab(seat)
        || m_context.model.session.locked()
        || *layer != nullptr
        || view == nullptr
        || !view->mapped()) {
      return view;
    }
    Workspace* workspace = view->workspace();
    if (workspace != nullptr && !inputSettings().focus.followsMouseIn(workspace->layoutMode())) {
      return view;
    }
    const bool scrollRefocus = workspace != nullptr && workspace->scrollHoverFocusDeferred();
    if (scrollRefocus) {
      // Keep the refresh through rapid scroll retargets and zero-distance synthetic motion, such as button release.
      if (workspace->arrangePending()
          || workspace->layoutMotionActive()
          || m_context.parts.gestures->movingContent()
          || (oldX == m_cursor->x && oldY == m_cursor->y)) {
        return view;
      }
      workspace->resumeScrollHoverFocus();
    }
    const bool always = inputSettings().focus.followsMouse == FollowsMouse::Always;
    const bool layoutMoving =
        (workspace != nullptr && workspace->layoutMotionActive()) || m_context.parts.gestures->movingContent();
    // Consume the invalidation only after every hover-focus eligibility gate. PointerHover never arms it, so layout
    // motion caused by this focus cannot turn into another focus on the next input event. Sloppy hover refreshes only
    // when the scene put another window under the pointer; always hover refocuses on any motion while the layout rests.
    const bool invalidated = std::exchange(m_hoverFocusInvalidated, false);
    const View* lastHovered = m_hoverView.get();
    m_hoverView = view;
    const bool refocus = always ? !layoutMoving : (scrollRefocus || invalidated) && view != lastHovered;
    wlr_surface* oldSurface = nullptr;
    double oldSx = 0;
    double oldSy = 0;
    View* oldView = m_context.focus.viewAt(oldX, oldY, &oldSurface, &oldSx, &oldSy, nullptr);
    const bool entered = view != oldView || (refocus && !hoverKeepsFocus(*view, scrollRefocus));
    // Workspace focus is remembered independently from the seat. A pinned window from another workspace can own the
    // seat while this view remains its active workspace's remembered focus, so only seat-global activation of the
    // window that would take the keyboard (a dialog attached to this one) makes this handoff redundant.
    const bool alreadyFocused = view->placementRoot()->inputDelegate()->activated();
    if (entered && !alreadyFocused) {
      m_context.focus.focusView(view, FocusReason::PointerHover);
      // Scroll may have moved another surface under the cursor; refresh hit-test for
      // pointer notify only. Keyboard focus stays on the entered view until a real enter.
      view = m_context.focus.viewAt(m_cursor->x, m_cursor->y, surface, sx, sy, layer);
    }
    return view;
  }

  bool Cursor::hoverKeepsFocus(View& view, bool afterStripScroll) const {
    // Keyboard focus is an escape from rule confinement. While the pointer remains inside that window, hover must not
    // immediately focus it again. A real re-entry (or a click) can still focus it.
    if (ruleConstraintApplies(view)) {
      return true;
    }
    if (afterStripScroll) {
      return false;
    }
    // A transient can open while the pointer remains over its parent. Hover within that ancestor must leave the child
    // focused so the pointer can reach it; crossing back into the ancestor still transfers focus.
    const View* focused = View::fromSurface(m_context.above.seat->wlr()->keyboard_state.focused_surface);
    if (focused == nullptr || focused->workspace() != view.workspace()) {
      return false;
    }
    for (const View* parent = focused->transientParent(); parent != nullptr; parent = parent->transientParent()) {
      if (parent == &view) {
        return true;
      }
    }
    return false;
  }

  void Cursor::setSceneRefocus(SceneRefocus next) {
    if (next == m_sceneRefocus) {
      return;
    }
    if (m_sceneRefocus == SceneRefocus::Queued) {
      wl_event_source_remove(m_sceneRefocusIdle);
      m_sceneRefocusIdle = nullptr;
    }
    if (next == SceneRefocus::Queued) {
      m_sceneRefocusIdle =
          wl_event_loop_add_idle(wl_display_get_event_loop(m_context.model.device.display()), onSceneRefocusIdle, this);
    }
    m_sceneRefocus = next;
  }

  void Cursor::refocusAfterSceneChange() {
    if (inputSettings().focus.followsMouse == FollowsMouse::Always) {
      setSceneRefocus(SceneRefocus::Queued);
    }
  }

  void Cursor::refocusAfterWorkspaceSwitch() {
    if (inputSettings().focus.followsMouseEnabled()) {
      setSceneRefocus(SceneRefocus::Queued);
    }
  }

  void Cursor::refreshAfterHitChange() {
    if (m_hitRefreshIdle == nullptr) {
      m_hitRefreshIdle =
          wl_event_loop_add_idle(wl_display_get_event_loop(m_context.model.device.display()), onHitRefreshIdle, this);
    }
  }

  void Cursor::onHitRefreshIdle(void* data) {
    auto* self = static_cast<Cursor*>(data);
    // wayland frees an idle source after it fires.
    self->m_hitRefreshIdle = nullptr;
    if (Output* output = self->m_context.model.screens.at(self->m_cursor->x, self->m_cursor->y)) {
      output->refreshPointerOnHitChange();
    }
  }

  void Cursor::onSceneRefocusIdle(void* data) {
    auto* self = static_cast<Cursor*>(data);
    // wayland frees an idle source after it fires.
    self->m_sceneRefocusIdle = nullptr;
    self->m_sceneRefocus = SceneRefocus::Waiting;
    self->applySceneRefocus();
  }

  void Cursor::applySceneRefocus() {
    const Output* output = m_context.model.screens.at(m_cursor->x, m_cursor->y);
    // Only a workspace switch queues this under sloppy; every other scene change queues it only under always.
    if (!inputSettings().focus.followsMouseEnabled() || output == nullptr) {
      setSceneRefocus(SceneRefocus::Idle);
      return;
    }
    // Content still moving keeps the request Waiting: the frame that settles it queues this again. A workspace slide
    // ends a frame after its animation; until slideFinish the shown windows are not in the hit-test scene.
    if (m_context.model.animation.activeFor(output)
        || (m_context.parts.gestures != nullptr && m_context.parts.gestures->movingContent())) {
      return;
    }
    wlr_surface* surface = nullptr;
    double sx = 0;
    double sy = 0;
    LayerSurface* layer = nullptr;
    View* view = m_context.focus.viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, &layer);
    if (Workspace* workspace = view != nullptr ? view->workspace() : nullptr;
        workspace != nullptr && (workspace->arrangePending() || workspace->layoutMotionActive())) {
      return;
    }
    setSceneRefocus(SceneRefocus::Idle);
    // The same gates as hover: grabs, lock, exclusive layers, and the overview keep their focus.
    wlr_seat* seat = m_context.above.seat->wlr();
    if (!isPassthrough()
        || seat->drag != nullptr
        || seat->pointer_state.button_count != 0
        || wlr_seat_pointer_has_grab(seat)
        || wlr_seat_keyboard_has_grab(seat)
        || m_context.model.session.locked()
        || m_context.focus.exclusiveKeyboardLayer() != nullptr
        || (m_context.parts.overview != nullptr && m_context.parts.overview->active())
        || std::ranges::any_of(m_tools, [](const auto& tool) { return tool->inProximity; })
        || layer != nullptr
        || view == nullptr
        || !view->mapped()) {
      return;
    }
    if (view->workspace() != nullptr && !inputSettings().focus.followsMouseIn(view->workspace()->layoutMode())) {
      return;
    }
    m_hoverView = view;
    if (!view->placementRoot()->inputDelegate()->activated() && !hoverKeepsFocus(*view, false)) {
      m_context.focus.focusView(view, FocusReason::PointerScene);
    }
  }

  void Cursor::onTabletToolAxis(Cursor* self, void* data) {
    if (!self->m_context.requests.desktopCovered()) {
      self->handleTabletToolAxis(data);
    }
  }

  void Cursor::onTabletToolProximity(Cursor* self, void* data) {
    if (!self->m_context.requests.desktopCovered()) {
      self->handleTabletToolProximity(data);
    }
  }

  void Cursor::onTabletToolTip(Cursor* self, void* data) {
    if (!self->m_context.requests.desktopCovered()) {
      self->handleTabletToolTip(data);
    }
  }

  void Cursor::onTabletToolButton(Cursor* self, void* data) {
    if (!self->m_context.requests.desktopCovered()) {
      self->handleTabletToolButton(data);
    }
  }

  void Cursor::onToolDestroy(TabletToolState* watch, void* /*data*/) {
    Cursor* cursor = watch->cursor;
    if (HoverClicker* hover = cursor->m_context.parts.hoverClicker.get(); hover != nullptr) {
      hover->reset();
    }
    std::erase_if(cursor->m_tools, [watch](const std::unique_ptr<TabletToolState>& entry) {
      return entry.get() == watch;
    });
  }

  void Cursor::onToolSetCursor(TabletToolState* watch, void* data) {
    auto* event = static_cast<wlr_tablet_v2_event_cursor*>(data);
    if (watch->cursor->compositorOwnsCursor()) {
      return;
    }
    if (watch->v2->focused_surface == nullptr
        || event->seat_client == nullptr
        || wl_resource_get_client(watch->v2->focused_surface->resource) != event->seat_client->client) {
      return;
    }
    watch->cursor->setCursorSurface(event->surface, event->hotspot_x, event->hotspot_y, event->seat_client->client);
  }

  Cursor::TabletToolState* Cursor::toolState(wlr_tablet_tool* tool) {
    for (const auto& entry : m_tools) {
      if (entry->tool == tool) {
        return entry.get();
      }
    }
    auto state = std::make_unique<TabletToolState>();
    state->cursor = this;
    state->tool = tool;
    state->v2 = wlr_tablet_tool_create(m_protocols.tablets, m_context.above.seat->wlr(), tool);
    state->destroy.connect(&tool->events.destroy, state.get(), onToolDestroy);
    state->setCursor.connect(&state->v2->events.set_cursor, state.get(), onToolSetCursor);
    m_tools.push_back(std::move(state));
    return m_tools.back().get();
  }

  void
  Cursor::processTabletMotion(uint32_t timeMsec, double oldX, double oldY, TabletToolState* state, wlr_tablet* tablet) {
    wlr_tablet_v2_tablet* v2tablet = m_context.requests.tabletV2FromWlr(tablet);
    wlr_seat* seat = m_context.above.seat->wlr();
    // Emulation wholesale: no tablet-v2 handle for this device, or a compositor state (overview, grab, lock, drag) that
    // must see a plain pointer. A stroke already being emulated stays emulated for its whole tip-down so a mid-stroke
    // bind of tablet-v2 cannot split it.
    const bool emulate = v2tablet == nullptr
        || m_context.parts.overview->active()
        || !isPassthrough()
        || m_context.model.session.locked()
        || seat->drag != nullptr
        || (state->emulating && state->tipDown);
    if (emulate) {
      setToolEmulating(state, true);
      processMotion(timeMsec, oldX, oldY);
      wlr_seat_pointer_notify_frame(seat);
      return;
    }

    // Native implicit grab: tip or a button is held on the focused surface, so motion belongs to that surface's
    // coordinate space even when the cursor leaves it.
    if (state->v2->focused_surface != nullptr && (state->tipDown || wlr_tablet_tool_v2_has_implicit_grab(state->v2))) {
      double sx = 0;
      double sy = 0;
      wlr_surface* focused = state->v2->focused_surface;
      surfaceLocalCoordinates(
          m_context.model.layers.scene(), focused, surfaceScale(focused), m_cursor->x, m_cursor->y, &sx, &sy
      );
      wlr_tablet_v2_tablet_tool_notify_motion(state->v2, sx, sy);
      forwardEffectPointer();
      followTapPress();
      return;
    }

    double sx = 0;
    double sy = 0;
    wlr_surface* surface = nullptr;
    LayerSurface* layer = nullptr;
    View* view = m_context.focus.viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, &layer);
    if (surface == nullptr || !wlr_surface_accepts_tablet_v2(surface, v2tablet)) {
      setToolEmulating(state, true);
      processMotion(timeMsec, oldX, oldY);
      wlr_seat_pointer_notify_frame(seat);
      return;
    }

    // Native hover.
    setToolEmulating(state, false);
    updatePointerOutput();
    if (inputSettings().focus.followsMouseEnabled() && layer == nullptr && view != nullptr && view->mapped()) {
      view = hoverFocus(view, &surface, &sx, &sy, &layer, oldX, oldY);
      if (surface == nullptr) {
        setToolEmulating(state, true);
        processMotion(timeMsec, oldX, oldY);
        wlr_seat_pointer_notify_frame(seat);
        return;
      }
    }
    wlr_tablet_v2_tablet_tool_notify_proximity_in(state->v2, v2tablet, surface);
    wlr_tablet_v2_tablet_tool_notify_motion(state->v2, sx, sy);
    forwardEffectPointer();
  }

  void Cursor::processMove() {
    auto* grab = std::get_if<MoveGrab>(&m_grab);
    if (grab == nullptr || grab->view == nullptr) {
      resetMode();
      return;
    }
    const auto [x, y] = grabbedOrigin(*grab);
    grab->view->setDragPosition(x, y, grab->floatingLayout);
    if (grab->physics) {
      grab->view->moveDragPhysics(m_cursor->x - grab->lastX, m_cursor->y - grab->lastY);
      grab->lastX = m_cursor->x;
      grab->lastY = m_cursor->y;
    }
    presentGrabbedViewSpanning();
  }

  std::array<double, 2> Cursor::shownGrip(const MoveGrab& grab) {
    std::array<double, 2> grip{grab.offsetX, grab.offsetY};
    const ViewPresentation& shown = grab.view->presentation();
    const auto [width, height] = shown.targetSize();
    if (grab.resized && shown.animating() && width > 0 && height > 0) {
      grip[0] *= static_cast<double>(shown.width()) / width;
      // A negative offset is in the title bar, whose height does not follow the window's.
      if (grip[1] > 0) {
        grip[1] *= static_cast<double>(shown.height()) / height;
      }
    }
    return grip;
  }

  std::array<int, 2> Cursor::grabbedOrigin(const MoveGrab& grab) const {
    const auto [x, y] = shownGrip(grab);
    return {static_cast<int>(m_cursor->x - x), static_cast<int>(m_cursor->y - y)};
  }

  std::array<int, 2> Cursor::dropOrigin(const MoveGrab& grab) const {
    if (grab.resized && grab.view->presentation().animating()) {
      return {static_cast<int>(m_cursor->x - grab.offsetX), static_cast<int>(m_cursor->y - grab.offsetY)};
    }
    return {grab.view->layoutX(), grab.view->layoutY()};
  }

  void Cursor::resizeGrip(MoveGrab& grab, int width, int height) {
    const std::array<double, 2> grip = shownGrip(grab);
    const ViewPresentation& shown = grab.view->presentation();
    if (shown.width() > 0 && shown.height() > 0 && width > 0 && height > 0) {
      grab.offsetX = grip[0] * width / shown.width();
      grab.offsetY = grip[1] > 0 ? grip[1] * height / shown.height() : grip[1];
    }
    grab.resized = true;
  }

  void Cursor::followGrabbedSize() {
    auto* grab = std::get_if<MoveGrab>(&m_grab);
    if (grab == nullptr || grab->view == nullptr) {
      return;
    }
    if (grab->resized) {
      const auto [x, y] = grabbedOrigin(*grab);
      grab->view->setDragPosition(x, y, grab->floatingLayout);
      if (grab->physics) {
        const auto [gripX, gripY] = shownGrip(*grab);
        grab->view->setDragPhysicsGrab(gripX, gripY);
      }
    }
    grab->view->applyDragPresentation();
  }

  void Cursor::presentGrabbedViewSpanning() {
    View* view = grabbedView();
    if (view == nullptr) {
      return;
    }
    // A window dragged across a monitor boundary must span both outputs, not be
    // clipped to one. Native per-output rendering draws each half.
    view->setNodeEnabled(true);
    if (isDraggingView(view)) {
      view->syncDragStacking();
    }
    view->applyDragPresentation();
  }

  void Cursor::beginDrag(MoveGrab& grab) {
    // The keyboard's lift stays where the drag takes the window from.
    grab.offsetY += grab.view->adoptLift();
    // A fullscreen window keeps its size, and the maximized state under it, through a drag.
    const bool fullscreen = grab.view->scheduledFullscreen() || grab.view->currentFullscreen();
    if (grab.target == DragTarget::Floating
        && !fullscreen
        && (grab.view->floatingMaximized() || grab.view->snapSpot())) {
      View* view = grab.view;
      grab.offsetX = grab.startX - view->layoutX();
      grab.offsetY = grab.startY - view->layoutY();
      const int shownWidth = view->presentation().width();
      const int shownHeight = view->presentation().height();
      view->restoreMaximizedForMove(true);
      view->unsnap(true);
      grab.preDragX = view->layoutTargetX();
      grab.preDragY = view->layoutTargetY();
      // The restore animates the size; the pointer owns the position.
      view->setLayoutTarget(grab.preDragX, grab.preDragY);
      const auto [width, height] = view->floatingSize();
      if (shownWidth > 0 && shownHeight > 0) {
        grab.offsetX *= static_cast<double>(width) / shownWidth;
        if (grab.offsetY > 0) {
          grab.offsetY *= static_cast<double>(height) / shownHeight;
        }
      }
      grab.resized = true;
      const auto [x, y] = grabbedOrigin(grab);
      view->setDragPosition(x, y, grab.floatingLayout);
    }
    m_lastTitleBarClick = {};
    grab.pending = false;
    if (grab.sourceWorkspace != nullptr) {
      grab.sourceSlot = grab.sourceWorkspace->layout().slotOf(grab.view);
      grab.sourceWorkspace->layoutDetach(grab.view, true);
    }
    grab.view->enterDragPresentation();
    const auto [gripX, gripY] = shownGrip(grab);
    grab.physics = grab.view->beginDragPhysics(gripX, gripY);
    grab.lastX = m_cursor->x;
    grab.lastY = m_cursor->y;
    updateInteractiveCursor(grab.view);
  }

  void Cursor::updateDropTarget() {
    auto* grab = std::get_if<MoveGrab>(&m_grab);
    if (grab == nullptr || grab->view == nullptr || grab->pending) {
      return;
    }
    // Only a drop back into the strip has a target to draw and choose.
    if (grab->target != DragTarget::Tiled) {
      return;
    }
    Output* output = m_context.model.screens.at(m_cursor->x, m_cursor->y);
    if (output == nullptr || output->workspaceGroup() == nullptr || output->workspaceGroup()->active() == nullptr) {
      return;
    }

    double sx = 0;
    double sy = 0;
    wlr_surface* surface = nullptr;
    LayerSurface* layer = nullptr;
    m_context.focus.viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, &layer);
    if (layer != nullptr) {
      return;
    }

    Workspace* workspace = output->workspaceGroup()->active();
    grab->drop = computeDropTarget(
        *workspace, m_cursor->x, m_cursor->y, grab->view,
        DropTargetOptions{
            .clipHintToUsable = true,
            .reserveScrollingViewportEdges = true,
            .endpointGapsOutsideColumns = false,
            .columnWidth = grab->sourceWidth,
        }
    );
    if (grab->drop.hintBox.width > 0 && grab->drop.hintBox.height > 0) {
      m_context.requests.insertHint().show(output, grab->drop.hintBox, windowCornerRadius());
    } else {
      m_context.requests.hideInsertHint();
    }
    grab->view->raiseToTop();
  }

  void Cursor::clearSnapPreview() {
    if (m_snapDwellArmed) {
      wl_event_source_timer_update(m_snapDwellTimer, 0);
      m_snapDwellArmed = false;
    }
    if (auto* grab = std::get_if<MoveGrab>(&m_grab)) {
      if (SnapFlyout* flyout = m_context.parts.snapFlyout.get();
          flyout != nullptr && flyout->active() && flyout->view() == grab->view) {
        flyout->close();
      }
      if (grab->snap) {
        m_context.requests.hideInsertHint();
      }
      grab->snap.reset();
      grab->snapOutput = nullptr;
      grab->dwellOutput = nullptr;
      grab->dwellEdges = 0;
      grab->dwellReady = false;
    }
  }

  void Cursor::updateMaximizeDwell(View* view) {
    constexpr int kMaximizeDwellMs = 400;
    if (view != nullptr
        && (!inputSettings().snapLayoutsHover
            || !view->ssdFrame()->maximizeEnabled()
            || view->workspace() == nullptr
            || view->workspace()->layoutMode() != LayoutMode::Floating)) {
      view = nullptr;
    }
    SnapFlyout* flyout = m_context.parts.snapFlyout.get();
    const bool open = flyout != nullptr && flyout->active();
    if (open && m_flyoutFromHover && view == nullptr && !flyout->reaches(m_cursor->x, m_cursor->y)) {
      flyout->close();
    }
    m_flyoutFromHover = m_flyoutFromHover && flyout != nullptr && flyout->active();
    if (view == m_maximizeDwellView.get()) {
      return;
    }
    m_maximizeDwellView = Ref<View>(view);
    if (m_maximizeDwellTimer == nullptr) {
      m_maximizeDwellTimer = wl_event_loop_add_timer(
          wl_display_get_event_loop(m_context.model.device.display()), onMaximizeDwellTimer, this
      );
    }
    if (m_maximizeDwellTimer != nullptr) {
      wl_event_source_timer_update(m_maximizeDwellTimer, view != nullptr && !open ? kMaximizeDwellMs : 0);
    }
  }

  int Cursor::onMaximizeDwellTimer(void* data) {
    auto* self = static_cast<Cursor*>(data);
    View* view = self->m_maximizeDwellView.get();
    if (view == nullptr || self->m_ssdButtonPress.view != nullptr || !std::holds_alternative<PassthroughGrab>(self->m_grab)) {
      return 0;
    }
    const int offset = scaledChrome(Tokens::componentPopoverOffset);
    const auto at = view->ssdButtonBox(TitleBarButton::Maximize)
        ? std::nullopt
        : std::optional{std::pair{static_cast<int>(self->m_cursor->x), static_cast<int>(self->m_cursor->y) + offset}};
    self->m_context.requests.openSnapLayouts(*view, false, at);
    self->m_flyoutFromHover = self->m_context.parts.snapFlyout != nullptr && self->m_context.parts.snapFlyout->active();
    return 0;
  }

  int Cursor::onSnapDwellTimer(void* data) {
    auto* self = static_cast<Cursor*>(data);
    self->m_snapDwellArmed = false;
    if (auto* grab = std::get_if<MoveGrab>(&self->m_grab)) {
      grab->dwellReady = true;
      self->updateSnapPreview();
    }
    return 0;
  }

  void Cursor::finishMove() {
    auto* grab = std::get_if<MoveGrab>(&m_grab);
    if (grab == nullptr || grab->view == nullptr || !grab->view->mapped()) {
      resetMode();
      return;
    }
    View* view = grab->view;
    if (grab->physics) {
      view->endDragPhysics();
      // Ended here: resetMode, which every path below reaches, must not end it a second time.
      grab->physics = false;
    }
    // Where the drag left the window. Read before the state change: becoming
    // floating re-places the window at its remembered origin, immediately when
    // position animations are off.
    const auto [dropX, dropY] = dropOrigin(*grab);
    // State first, placement second: a window that refused the drag's target
    // (a fullscreen window cannot be pinned) is still tiled here and drops back
    // into the layout rather than staying detached.
    Output* destination = m_context.model.screens.at(m_cursor->x, m_cursor->y);
    Workspace* workspace = destination != nullptr ? destination->workspaceGroup()->active() : nullptr;
    if (grab->target == DragTarget::Tiled && workspace != nullptr && workspace->layoutMode() == LayoutMode::Floating) {
      view->floatForLayout();
    } else {
      applyDragTarget(*grab);
    }
    if (view->tiled()) {
      finishTileMove();
    } else {
      finishFloatMove(dropX, dropY);
    }
  }

  void Cursor::applyDragTarget(const MoveGrab& grab) {
    View* view = grab.view;
    switch (grab.target) {
    case DragTarget::Tiled:
      if (!view->tiled()) {
        // finishTileMove inserts it at the drop target, so skip the layout
        // placement setFloating would do on its own.
        view->setFloating(false, false, View::TilePlacement::Detached);
      }
      break;
    case DragTarget::Floating:
      if (view->pinned()) {
        view->setPinned(false, false);
      }
      if (view->tiled()) {
        view->setFloating(true, false);
      }
      break;
    case DragTarget::Pinned:
      // Pinning a tiled window floats it and remembers to re-tile on unpin.
      view->setPinned(true, false);
      break;
    }
  }

  void Cursor::finishTileMove() {
    m_context.requests.hideInsertHint();
    auto* grab = std::get_if<MoveGrab>(&m_grab);
    if (grab == nullptr) {
      resetMode();
      return;
    }
    View* view = grab->view;
    Workspace* target = grab->drop.workspace != nullptr ? grab->drop.workspace.get() : grab->sourceWorkspace.get();
    if (target == nullptr && view != nullptr) {
      target = view->workspace();
      if (target != nullptr && target->layout().columnOf(view) >= 0) {
        // A keybind moved the window during the drag and its old workspace is gone: it stays where the keybind put it.
        target = nullptr;
      }
    }
    if (view != nullptr && view->mapped() && target != nullptr) {
      applyDrop(
          m_context.model, *view, *target, grab->drop, grab->sourceWidth.has_value() ? &*grab->sourceWidth : nullptr,
          /*animate=*/true
      );
    }
    resetMode();
  }

  void Cursor::toggleDragTarget(uint32_t button) {
    // The drag owns its initiating button, so the other main button is the one
    // free to retarget it.
    const uint32_t toggleButton = m_grabButton == BTN_LEFT ? BTN_RIGHT : BTN_LEFT;
    if (button != toggleButton) {
      return;
    }
    const WindowDragToggle toggle = inputSettings().windowDragToggle;
    if (toggle == WindowDragToggle::None) {
      return;
    }
    auto* grab = std::get_if<MoveGrab>(&m_grab);
    if (grab == nullptr || grab->view == nullptr || !grab->view->mapped()) {
      return;
    }
    // A scratchpad window has no layout to be dropped into.
    if (ScratchpadManager* scratchpad = m_context.model.windows.scratchpads();
        scratchpad != nullptr && scratchpad->contains(grab->view)) {
      return;
    }
    if (grab->pending) {
      beginDrag(*grab);
    }

    clearSnapPreview();
    if (toggle == WindowDragToggle::Pinned) {
      grab->target = grab->target == DragTarget::Pinned ? grab->unpinned : DragTarget::Pinned;
    } else {
      grab->target = grab->target == DragTarget::Tiled ? DragTarget::Floating : DragTarget::Tiled;
    }

    if (grab->target == DragTarget::Tiled) {
      processMove();
      updateDropTarget();
      return;
    }
    m_context.requests.hideInsertHint();
    retargetDragSize(*grab);
  }

  void Cursor::retargetDragSize(MoveGrab& grab) {
    View* view = grab.view;
    const auto [width, height] = view->floatingRestoreSize();
    if (width <= 0 || height <= 0) {
      processMove();
      return;
    }
    // Keep the pointer's grip on the window: it stays over the same fraction of
    // the window it grabbed, whatever the drop resizes it to.
    resizeGrip(grab, width, height);
    view->requestFloatingSize(width, height);
    view->beginResizeAnimation(width, height);
    if (grab.physics) {
      const auto [gripX, gripY] = shownGrip(grab);
      view->setDragPhysicsGrab(gripX, gripY);
    }
    processMove();
  }

  void Cursor::revealClickedTile(View* view) {
    Workspace* workspace = view->workspace();
    if (view->tiled() && workspace != nullptr && workspace->focusedView() == view) {
      workspace->ensureFocusedVisible();
      workspace->markArrange(true);
    }
  }

  uint32_t Cursor::tiledResizeEdges(View* view, double x, double y) const {
    Workspace* workspace = view->workspace();
    if (workspace == nullptr || workspace->group() == nullptr || workspace->group()->output() == nullptr) {
      return 0;
    }
    const wlr_box presented = workspace->presentedTiledBox(view);
    const wlr_box visible = workspace->usableArea();
    wlr_box reachable{};
    if (!wlr_box_intersection(&reachable, &presented, &visible)) {
      return 0;
    }
    return workspace->layout().sanitizeResizeEdges(view, resizeEdgesForPoint(reachable, x, y));
  }

  uint32_t Cursor::floatResizeEdges(View* view) const {
    if (view == nullptr || view->sceneTree() == nullptr) {
      return WLR_EDGE_RIGHT | WLR_EDGE_BOTTOM;
    }
    const wlr_box& geo = view->committedContentBox();
    const int x = view->layoutX() + geo.x;
    const int y = view->layoutY() - view->lift() + geo.y;
    const wlr_box box{.x = x, .y = y, .width = geo.width, .height = geo.height};
    return resizeEdgesForPoint(box, m_cursor->x, m_cursor->y);
  }

  void Cursor::setCompositorCursor(const char* name) {
    if (name == nullptr) {
      if (m_compositorOwnsCursor) {
        restoreClientCursor();
      }
      return;
    }
    if (m_compositorOwnsCursor && m_compositorCursorName == name) {
      return;
    }
    m_compositorOwnsCursor = true;
    m_compositorCursorName = name;
    setXcursor(name);
  }

  void Cursor::restoreClientCursor() {
    m_compositorOwnsCursor = false;
    m_compositorCursorName.clear();
    applyClientCursor();
    refreshPointerFocus();
  }

  void Cursor::restorePlane() {
    if (imageWithheld()) {
      return;
    }
    // wlroots tries the hardware plane only for a new image and skips one it already shows.
    wlr_cursor_unset_image(m_cursor);
    showImage();
  }

  bool Cursor::pointerFocusPinned() const {
    const wlr_seat* seat = m_context.above.seat->wlr();
    // A client drag owns the seat grab and moves its own focus, so it is not an
    // implicit grab.
    return seat->drag == nullptr
        && seat->pointer_state.button_count > 0
        && seat->pointer_state.focused_surface != nullptr;
  }

  bool Cursor::pointerContentsStale(const wlr_surface* surface, double sx, double sy) const {
    const wlr_seat* seat = m_context.above.seat->wlr();
    if (surface != seat->pointer_state.focused_surface) {
      return true;
    }
    // Compare what the client receives, as wlroots does before sending motion.
    return surface != nullptr
        && (wl_fixed_from_double(sx) != wl_fixed_from_double(seat->pointer_state.sx)
            || wl_fixed_from_double(sy) != wl_fixed_from_double(seat->pointer_state.sy));
  }

  void Cursor::setPointerFocus(wlr_surface* surface, double sx, double sy, uint32_t timeMsec) {
    if (surface == nullptr || m_context.requests.desktopCovered()) {
      clearPointerFocus();
      return;
    }
    if (pointerFocusPinned()) {
      return;
    }
    wlr_seat* seat = m_context.above.seat->wlr();
    // Drop placement can change the scene before wlroots releases its grab.
    // Retargeting then would invalidate the offer the recipient must finish.
    if (seat->drag != nullptr && seat->drag->dropped) {
      return;
    }
    if (surface == seat->pointer_state.focused_surface) {
      wlr_seat_pointer_notify_motion(seat, timeMsec, sx, sy);
    } else {
      if (DesktopShell* shell = m_context.parts.desktopShell.get()) {
        shell->areaScroller().beforePointerEnter(surface);
      }
      wlr_seat_pointer_notify_enter(seat, surface, sx, sy);
    }
  }

  void Cursor::clearPointerFocus() {
    if (pointerFocusPinned()) {
      return;
    }
    wlr_seat_pointer_notify_clear_focus(m_context.above.seat->wlr());
  }

  void Cursor::clearPointerFocusOverridingGrab() { wlr_seat_pointer_clear_focus(m_context.above.seat->wlr()); }

  std::optional<SsdFrameHit> Cursor::syncSsdHover(bool fade) {
    auto frameHit = m_context.focus.ssdFrameAt(m_cursor->x, m_cursor->y);
    View* frameView = frameHit ? frameHit->view : nullptr;
    if (m_ssdHoverView != frameView && m_ssdHoverView != nullptr && m_ssdHoverView->ssdFrame() != nullptr) {
      m_ssdHoverView->ssdFrame()->setHovered(SsdFramePart::None, fade);
    }
    m_ssdHoverView = frameView;
    if (frameView != nullptr)
      frameView->ssdFrame()->setHovered(frameHit->part, fade);
    // Only a pointer that moved onto maximize starts the Snap Layouts dwell; a window sliding under it does not.
    const bool onMaximize = frameHit && frameHit->part == SsdFramePart::Maximize;
    if (fade || !onMaximize) {
      updateMaximizeDwell(onMaximize ? frameView : nullptr);
    }
    return frameHit;
  }

  void Cursor::refreshPointerFocus() {
    if (InputCapture* capture = m_context.parts.inputCapture.get();
        capture != nullptr && (capture->capabilities() & 2U) != 0) {
      return;
    }
    double sx = 0;
    double sy = 0;
    wlr_surface* surface = nullptr;
    LayerSurface* layer = nullptr;
    m_context.focus.viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, &layer);
    if (const Overview* overview = m_context.parts.overview.get(); overview != nullptr
        && overview->active()
        && !m_context.model.session.locked()
        && (overview->dragging() || !overviewPassthroughLayer(layer))) {
      surface = nullptr;
    }
    const bool stale = !pointerFocusPinned() && pointerContentsStale(surface, sx, sy);
    setPointerFocus(surface, sx, sy, monotonicMsec());
    if (stale) {
      wlr_seat_pointer_notify_frame(m_context.above.seat->wlr());
    }
  }

  bool Cursor::refreshPointerContents(const Output* output) {
    if (m_context.requests.desktopCovered()) {
      return false;
    }
    // A waiting scene refocus checks for itself whether the content under the pointer has settled.
    if (m_sceneRefocus == SceneRefocus::Waiting) {
      setSceneRefocus(SceneRefocus::Queued);
    }
    wlr_seat* seat = m_context.above.seat->wlr();
    if (output == nullptr
        || m_cursorHidden
        || std::ranges::any_of(m_tools, [](const auto& tool) { return tool->inProximity; })
        || m_context.model.screens.at(m_cursor->x, m_cursor->y) != output) {
      return true;
    }
    if (DesktopShell* shell = m_context.parts.desktopShell.get();
        shell != nullptr && shell->areaScroller().holdsFocus()) {
      return true;
    }
    if (seat->drag != nullptr) {
      updateDataDragEdgeScroll();
      if (seat->drag->dropped) {
        return true;
      }
      if (m_context.model.session.locked()) {
        wlr_seat_pointer_notify_clear_focus(seat);
        wlr_seat_pointer_notify_frame(seat);
        return true;
      }
      double sx = 0;
      double sy = 0;
      wlr_surface* surface = nullptr;
      m_context.focus.viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, nullptr);
      if (surface != nullptr) {
        const uint32_t timeMsec = monotonicMsec();
        wlr_seat_pointer_notify_enter(seat, surface, sx, sy);
        wlr_seat_pointer_notify_motion(seat, timeMsec, sx, sy);
      } else {
        wlr_seat_pointer_notify_clear_focus(seat);
      }
      wlr_seat_pointer_notify_frame(seat);
      return true;
    }
    if (tiledMoveDragActive()) {
      // The compositor owns drop targeting during a window move; client pointer focus stays suspended.
      updateDataDragEdgeScroll();
      updateDropTarget();
      return true;
    }
    // A grab or a held button defers the check: after it ends, the scene may have changed meanwhile.
    if (!isPassthrough() || seat->pointer_state.button_count != 0) {
      return false;
    }
    // Content still in motion would flicker hover state on every frame. The next press resolves it regardless.
    if (!m_context.model.session.locked()
        && ((m_context.parts.overview != nullptr && m_context.parts.overview->active())
            || m_context.model.animation.activeFor(output)
            || (m_context.parts.gestures != nullptr && m_context.parts.gestures->movingContent()))) {
      return false;
    }

    // A window that moved away from (or under) a still pointer updates its title bar hover too.
    (void)syncSsdHover(false);
    double sx = 0;
    double sy = 0;
    wlr_surface* surface = nullptr;
    LayerSurface* layer = nullptr;
    View* view = m_context.focus.viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, &layer);
    if (!pointerContentsStale(surface, sx, sy)) {
      return true;
    }
    if (surface != nullptr) {
      setPointerFocus(surface, sx, sy, monotonicMsec());
    } else {
      if (!m_compositorOwnsCursor) {
        setXcursor("default");
      }
      clearPointerFocus();
    }
    wlr_seat_pointer_notify_frame(m_context.above.seat->wlr());
    updateConstraintForSurface(surface);
    updateInteractiveCursor(view);
    return true;
  }

  void Cursor::updateInteractiveCursor(View* under) {
    if (m_context.model.session.locked()) {
      setCompositorCursor(nullptr);
      return;
    }

    uint32_t resizeEdges = 0;
    if (const auto* grab = std::get_if<FloatingResizeGrab>(&m_grab)) {
      resizeEdges = grab->edges;
    } else if (const auto* grab = std::get_if<TiledResizeGrab>(&m_grab)) {
      resizeEdges = grab->edges;
    } else if (const auto* grab = std::get_if<PendingResizeGrab>(&m_grab)) {
      resizeEdges = grab->edges;
    }
    if (resizeEdges != 0) {
      const char* name = wlr_xcursor_get_resize_name(static_cast<enum wlr_edges>(resizeEdges));
      setCompositorCursor(name != nullptr ? name : "default");
      return;
    }
    if (const auto* grab = std::get_if<MoveGrab>(&m_grab)) {
      if (!grab->pending) {
        setCompositorCursor("grabbing");
      }
      return;
    }

    const bool modHeld = (m_context.keyboards.modifiers() & m_context.keybinds.modKey()) != 0;
    if (modHeld && under != nullptr && under->mapped()) {
      const uint32_t edges = hoverResizeEdges(under);
      if (edges != 0) {
        const char* name = wlr_xcursor_get_resize_name(static_cast<enum wlr_edges>(edges));
        setCompositorCursor(name != nullptr ? name : "default");
        return;
      }
      setCompositorCursor("grab");
      return;
    }

    if (!modHeld) {
      if (const auto hit = m_context.focus.ssdFrameAt(m_cursor->x, m_cursor->y)) {
        const char* name = "default";
        if (hit->part == SsdFramePart::Resize) {
          name = wlr_xcursor_get_resize_name(static_cast<enum wlr_edges>(hit->edges));
        } else if (
            !hit->view->blocked()
            && (hit->part == SsdFramePart::Close
                || hit->part == SsdFramePart::Minimize
                || (hit->part == SsdFramePart::Maximize && hit->view->ssdFrame()->maximizeEnabled()))
        ) {
          name = "pointer";
        }
        setCompositorCursor(name != nullptr ? name : "default");
        return;
      }
    }
    setCompositorCursor(nullptr);
  }

  void Cursor::refreshInteractiveCursor() {
    if (!isPassthrough()) {
      updateInteractiveCursor(grabbedView());
      return;
    }
    double sx = 0;
    double sy = 0;
    wlr_surface* surface = nullptr;
    View* view = m_context.focus.viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, nullptr);
    updateInteractiveCursor(view);
  }

  void Cursor::processResizeTile() {
    auto* grab = std::get_if<TiledResizeGrab>(&m_grab);
    if (grab == nullptr
        || grab->workspace == nullptr
        || grab->workspace->group() == nullptr
        || grab->workspace->group()->output() == nullptr
        || grab->view == nullptr
        || grab->session == nullptr) {
      resetMode();
      return;
    }
    if (grab->session->ownerLayout() != &grab->workspace->layout()) {
      resetMode();
      return;
    }
    // With windows_resize.wait_for_redraw each step is a held switch, like any other resizing reflow: the next step
    // waits until the clients have redrawn at the last one, so no frame shows a buffer stretched to a box it was not
    // drawn for.
    const auto& animation = animationSettings();
    const bool lockstep = animation.windowsResize.waitsForClient(animation.enabled);
    if (lockstep && grab->workspace->layoutMotionWaiting()) {
      grab->deferred = true;
      return;
    }
    grab->deferred = false;
    const wlr_box usable = grab->workspace->tiledArea();
    Layout& layout = grab->workspace->layout();
    if (std::vector<std::vector<View*>> arrangement = layoutArrangement(layout); arrangement != grab->arrangement) {
      grab->session = layout.beginResize(grab->view, grab->edges, usable);
      if (grab->session == nullptr) {
        resetMode();
        return;
      }
      grab->arrangement = std::move(arrangement);
      grab->startX = grab->appliedX;
      grab->startY = grab->appliedY;
    }
    grab->session->applyDelta(m_cursor->x - grab->startX, m_cursor->y - grab->startY, usable);
    grab->appliedX = m_cursor->x;
    grab->appliedY = m_cursor->y;
    grab->view->setMaximizedState(false);
    grab->workspace->markArrange(lockstep);
  }

  void Cursor::resumeTiledResize(const Workspace* workspace) {
    const auto* grab = std::get_if<TiledResizeGrab>(&m_grab);
    if (grab != nullptr && grab->workspace == workspace && grab->deferred) {
      processResizeTile();
    }
  }

} // namespace andromeda
