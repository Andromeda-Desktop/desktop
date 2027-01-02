#include "shell/osk/osk_panel.h"

#include "calculator/evaluation_locale.h"
#include "compositors/shell_wayland_connection.h"
#include "compositors/virtual_keyboard_service.h"
#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "design_tokens.h"
#include "desktop-unstable-v1-client-protocol.h"
#include "i18n/i18n_service.h"
#include "platform/input_events.h"
#include "render/animation/motion_service.h"
#include "render/render_context.h"
#include "shell/chrome_motion.h"
#include "shell/osk/osk_overlay.h"
#include "shell/osk/osk_settings.h"
#include "ui/palette.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <glib.h>
#include <linux/input-event-codes.h>
#include <string>
#include <utility>
#include <wayland-client.h>

namespace {

  constexpr Logger kLog("osk");
  constexpr float kEdge = 8.0F;
  // Room around the case for its shadow.
  constexpr std::int32_t kBleed = 48;
  constexpr float kMaxShare = 0.5F;
  constexpr std::chrono::milliseconds kFieldGone{400};
  constexpr std::chrono::milliseconds kDoubleTap{400};
  // A drag that holds still this long lets the windows follow, and less than kStill is still.
  constexpr std::chrono::milliseconds kRests{300};
  constexpr std::int32_t kStill = 4;
  // Closer than this to an edge or the middle, Deck goes there.
  constexpr std::int32_t kPull = 28;
  constexpr std::string_view kStateOwner = "on_screen_keyboard";
  constexpr std::string_view kStateSpot = "deck_place";

  // Which taps on a text field the setting wants to hear of.
  std::uint32_t tapsFor(OnScreenKeyboardOpen open) {
    switch (open) {
    case OnScreenKeyboardOpen::Never:
      return 0;
    case OnScreenKeyboardOpen::Touch:
      return DSK_SHELL_V1_TEXT_INPUT_TAP_TOUCH | DSK_SHELL_V1_TEXT_INPUT_TAP_PEN;
    case OnScreenKeyboardOpen::Click:
      break;
    }
    return DSK_SHELL_V1_TEXT_INPUT_TAP_TOUCH | DSK_SHELL_V1_TEXT_INPUT_TAP_PEN | DSK_SHELL_V1_TEXT_INPUT_TAP_POINTER;
  }

} // namespace

InputRect OskPanel::Geometry::box() const {
  return {.x = surfaceW / 2 - caseW / 2, .y = kBleed + roomH - caseH, .width = caseW, .height = caseH};
}

OskPanel::~OskPanel() {
  if (m_moveSync != nullptr) {
    wl_callback_destroy(m_moveSync);
  }
  // The model lifts held keys through the host; there is no one left to take them.
  m_model.setHost({});
}

void OskPanel::initialize(
    ShellWaylandConnection& wayland, ConfigService& config, RenderContext& renderContext,
    VirtualKeyboardService& virtualKeyboard, Host host
) {
  m_wayland = &wayland;
  m_config = &config;
  m_renderContext = &renderContext;
  m_virtualKeyboard = &virtualKeyboard;
  m_host = std::move(host);
  m_model.setHost({
      .key = [this](const OskKeyEvent& event) { sendKey(event); },
      .text =
          [this](std::string_view text) {
            if (!m_wayland->insertText(std::string(text))) {
              kLog.warn("the on-screen keyboard cannot type text: the compositor is too old");
            }
          },
      .hide = [this] { (void)setOpen(false); },
      .emoji =
          [this] {
            if (m_host.emoji) {
              m_host.emoji();
            }
          },
      .changed =
          [this] {
            if (m_window == nullptr) {
              return;
            }
            // Another page may be another size: all of the case stays on the screen.
            if (!fixed()) {
              place(*m_window);
              if (m_open && !m_drag.has_value()) {
                syncDock();
              }
            }
            m_window->surface->requestLayout();
          },
  });
  const desk_calc::EvaluationLocale locale("");
  m_model.setDecimal(g_utf8_get_char(locale.decimal().c_str()));
  applyConfig();
}

void OskPanel::applyConfig() {
  const OnScreenKeyboardConfig& config = onScreenKeyboardSettings(m_config->config());
  m_model.setBoard(oskDesignFromName(config.design), oskLookFromName(config.look), OskPlace::App);
  m_wayland->setOnScreenKeyboardRoom(!floating());
  // Off follows no text input.
  m_wayland->setTextInputTaps(config.enabled ? tapsFor(config.open) : 0);
}

bool OskPanel::floating() const noexcept { return m_model.design() == OskDesign::Pocket; }

bool OskPanel::fixed() const { return !floating() && !m_wayland->hasOnScreenKeyboardRoom(); }

void OskPanel::refreshLayouts() {
  // After typing here the seat shows the virtual keyboard's keymap: English alone, or one that is loaded already.
  std::string seat = m_wayland->keymapText();
  const bool known =
      m_keymapLoads > 0 && std::ranges::all_of(m_wayland->keyboardLayoutNames(), [this](const std::string& name) {
        return m_keymap.hasLayout(name);
      });
  if (known) {
    seat = m_seatKeymap;
  }
  std::vector<std::string> extra = m_host.layouts ? m_host.layouts() : std::vector<std::string>();
  if (m_keymapLoads > 0 && seat == m_seatKeymap && extra == m_extraLayouts) {
    return;
  }
  m_seatKeymap = std::move(seat);
  m_extraLayouts = std::move(extra);
  ++m_keymapLoads;
  m_keymap.load(m_seatKeymap, m_extraLayouts);
  m_model.keymapChanged();
}

bool OskPanel::setOpen(bool open) {
  if (m_wayland == nullptr
      || (open && (!onScreenKeyboardSettings(m_config->config()).enabled || !m_virtualKeyboard->isAvailable()))) {
    return false;
  }
  if (m_open == open) {
    return true;
  }
  m_open = open;
  m_openedByTap = false;
  m_closeTimer.stop();
  if (open) {
    refreshLayouts();
    m_model.setLanguage(i18n::Service::instance().language());
    m_model.showFieldPage();
    show();
  } else {
    if (m_drag.has_value()) {
      endDrag(m_drag->contact, false);
    }
    // Lifts every key that is down, so none sticks in the app.
    m_model.reset();
    if (m_window != nullptr) {
      // Reserves nothing and stays where it is: a zone of 0 would move it above the returning dock.
      m_window->surface->setExclusiveZone(-1);
      m_window->surface->setInputRegion({});
      leave();
    }
    announce(std::nullopt);
  }
  // It may have found no surface to show on.
  m_wayland->followTextInput(m_open);
  syncDock();
  return m_open == open;
}

void OskPanel::syncDock() {
  bool hide = m_open && !floating();
  if (hide && !fixed() && m_window != nullptr) {
    if (!m_dockHidden) {
      m_dockPlace = m_host.dockPlace ? m_host.dockPlace(m_window->output) : std::nullopt;
    }
    const auto rect = rectOn(m_window->output);
    const auto edge = static_cast<std::int32_t>(kEdge);
    hide = rect.has_value()
        && m_dockPlace.has_value()
        && rect->x < m_dockPlace->x + m_dockPlace->width + edge
        && m_dockPlace->x < rect->x + rect->width + edge
        && rect->y < m_dockPlace->y + m_dockPlace->height + edge
        && m_dockPlace->y < rect->y + rect->height + edge;
  }
  if (hide != m_dockHidden) {
    m_dockHidden = hide;
    if (m_host.dockHidden) {
      m_host.dockHidden(hide);
    }
  }
}

void OskPanel::onDockChanged() {
  if (!m_open || m_dockHidden || floating() || fixed()) {
    return;
  }
  // It is in the middle of its own layout.
  m_dockTimer.start(std::chrono::milliseconds(0), [this] {
    if (m_open && !m_drag.has_value()) {
      syncDock();
    }
  });
}

void OskPanel::setPrivate(bool secret) {
  if (m_private == secret) {
    return;
  }
  m_private = secret;
  m_model.setPrivate(secret);
  if (m_window != nullptr) {
    m_window->surface->requestLayout();
  }
}

void OskPanel::onTextFieldTapped() {
  if (m_config != nullptr
      && onScreenKeyboardSettings(m_config->config()).open != OnScreenKeyboardOpen::Never
      && !m_open) {
    m_openedByTap = setOpen(true);
  }
}

void OskPanel::onTextField(std::optional<std::uint32_t> purpose) {
  m_model.setField(purpose.has_value() ? std::optional(oskPageFor(*purpose)) : std::nullopt);
  if (purpose.has_value() || !m_open || (!m_openedByTap && !oskPad(m_model.page()))) {
    m_closeTimer.stop();
    return;
  }
  // A move from one field to the next has no field in between.
  m_closeTimer.start(kFieldGone, [this] {
    if (m_openedByTap) {
      (void)setOpen(false);
    } else {
      m_model.showFieldPage();
    }
  });
}

OskPanel::Geometry OskPanel::geometry(wl_output* output) const {
  const WaylandOutput* info = m_wayland->findOutputByWl(output);
  const float w = info != nullptr && info->logicalWidth > 0 ? static_cast<float>(info->logicalWidth) : 1280.0F;
  const float h = info != nullptr && info->logicalHeight > 0 ? static_cast<float>(info->logicalHeight) : 800.0F;
  const OskBoard& board = m_model.board();
  const float ui = accessibilitySettings(m_config->config()).uiScale;
  const float scale = std::max(0.1F, std::min({ui, (w - 2.0F * kEdge) / board.roomW, h * kMaxShare / board.roomH}));
  return {
      .scale = scale,
      .caseW = static_cast<std::int32_t>(std::ceil(board.w * scale)),
      .caseH = static_cast<std::int32_t>(std::ceil(board.h * scale)),
      .surfaceW = static_cast<std::int32_t>(std::ceil(board.roomW * scale)) + 2 * kBleed,
      .roomH = static_cast<std::int32_t>(std::ceil(board.roomH * scale)),
  };
}

void OskPanel::place(Window& window) {
  const Geometry at = geometry(window.output);
  const auto edge = static_cast<std::int32_t>(kEdge);
  LayerSurface& surface = *window.surface;
  if (fixed()) {
    surface.setExclusiveZone(m_open ? at.caseH + 2 * edge : -1);
    return;
  }
  Position start;
  if (floating()) {
    const WaylandOutput* info = m_wayland->findOutputByWl(window.output);
    const std::int32_t w = info != nullptr ? info->logicalWidth : 1280;
    const std::int32_t h = info != nullptr ? info->logicalHeight : 800;
    const std::int32_t room = m_host.dockRoom ? m_host.dockRoom(window.output) : 0;
    start = {w / 2, h - edge - room};
  } else {
    start = footAt(window, m_spot);
  }
  const auto [x, y] = within(window, m_foot.value_or(start));
  const InputRect box = at.box();
  surface.setMargins(y - at.caseH - box.y, 0, 0, x - at.caseW / 2 - box.x);
}

OskField OskPanel::field(const Window& window) const {
  const Geometry at = geometry(window.output);
  const WaylandOutput* info = m_wayland->findOutputByWl(window.output);
  const std::int32_t w = info != nullptr ? info->logicalWidth : 1280;
  const std::int32_t h = info != nullptr ? info->logicalHeight : 800;
  const BarRoom bar = m_host.barRoom ? m_host.barRoom(window.output) : BarRoom{};
  const auto edge = static_cast<std::int32_t>(kEdge);
  return {
      .left = bar.left + edge,
      .top = bar.top + edge,
      .right = w - bar.right - edge,
      .bottom = h - bar.bottom - edge,
      .caseW = at.surfaceW - 2 * kBleed,
      .caseH = at.roomH,
  };
}

OskPanel::Position OskPanel::footAt(const Window& window, const OskSpot& spot) const {
  const OskField field = this->field(window);
  const OskField::Corner corner = field.cornerAt(spot);
  return {corner.x + field.caseW / 2, corner.y + field.caseH};
}

OskPanel::Position OskPanel::pulled(const Window& window, Position foot) const {
  foot = within(window, foot);
  if (floating()) {
    return foot;
  }
  const OskField field = this->field(window);
  const OskField::Corner corner = field.pulled({foot.first - field.caseW / 2, foot.second - field.caseH}, kPull);
  return {corner.x + field.caseW / 2, corner.y + field.caseH};
}

OskPanel::Position OskPanel::within(const Window& window, Position foot) const {
  const Geometry at = geometry(window.output);
  const WaylandOutput* info = m_wayland->findOutputByWl(window.output);
  const std::int32_t w = info != nullptr ? info->logicalWidth : 1280;
  const std::int32_t h = info != nullptr ? info->logicalHeight : 800;
  const std::int32_t left = at.caseW / 2;
  return {
      std::clamp(foot.first, left, left + std::max(0, w - at.caseW)),
      std::clamp(foot.second, at.caseH, std::max(at.caseH, h))
  };
}

OskPanel::Position OskPanel::footOf(const Window& window) const {
  const Geometry at = geometry(window.output);
  const InputRect box = at.box();
  const LayerSurface& surface = *window.surface;
  return {surface.marginLeft() + box.x + at.caseW / 2, surface.marginTop() + box.y + at.caseH};
}

void OskPanel::moveTo(Position foot) {
  m_drag->wanted = pulled(*m_window, foot);
  if (m_moveSync != nullptr || m_drag->wanted == m_foot) {
    return;
  }
  m_foot = m_drag->wanted;
  m_drag->moved = true;
  place(*m_window);
  if (!floating()
      && (!m_restingAt.has_value()
          || std::abs(m_restingAt->first - m_foot->first) > kStill
          || std::abs(m_restingAt->second - m_foot->second) > kStill)) {
    m_restingAt = m_foot;
    m_restTimer.start(kRests, [this] { rest(); });
  }
  static constexpr wl_callback_listener kListener{.done = &OskPanel::moveSynced};
  m_moveSync = wl_display_sync(m_wayland->display());
  if (m_moveSync == nullptr) {
    m_drag->settle(*m_foot);
    return;
  }
  wl_callback_add_listener(m_moveSync, &kListener, this);
}

void OskPanel::rest() {
  // The case is where it was on its surface, and the surface is elsewhere: the compositor looks again.
  if (m_announced.has_value()) {
    sendAnnounced();
  }
  syncDock();
  if (m_host.moved) {
    m_host.moved();
  }
}

void OskPanel::tapHandle() {
  const auto now = std::chrono::steady_clock::now();
  const bool second = now - std::exchange(m_handleTapped, now) <= kDoubleTap;
  if (!second || m_window == nullptr) {
    return;
  }
  m_handleTapped = {};
  m_foot.reset();
  if (!floating()) {
    m_spot = {};
    (void)m_config->setStateString(kStateOwner, kStateSpot, oskSpotText(m_spot));
  }
  place(*m_window);
}

void OskPanel::announce(const std::optional<InputRect>& box) {
  if (m_announced == box) {
    return;
  }
  m_announced = box;
  sendAnnounced();
  if (m_host.moved) {
    m_host.moved();
  }
}

void OskPanel::sendAnnounced() {
  const InputRect box = m_announced.value_or(InputRect{});
  m_wayland->setOnScreenKeyboard(m_announced.has_value() ? wlSurface() : nullptr, box.x, box.y, box.width, box.height);
}

void OskPanel::moveSynced(void* data, wl_callback* callback, std::uint32_t /*serial*/) {
  auto* self = static_cast<OskPanel*>(data);
  wl_callback_destroy(callback);
  self->m_moveSync = nullptr;
  if (self->m_drag.has_value() && self->m_window != nullptr) {
    self->m_drag->settle(*self->m_foot);
    self->moveTo(self->m_drag->wanted);
  }
}

void OskPanel::show() {
  wl_output* output = m_host.output ? m_host.output() : nullptr;
  if (m_window != nullptr && m_window->output != output) {
    destroyWindow();
  }
  if (!std::exchange(m_spotLoaded, true)) {
    m_spot = oskSpotFrom(m_config->stateString(kStateOwner, kStateSpot).value_or("")).value_or(OskSpot{});
  }
  const bool fresh = m_window == nullptr;
  if (fresh) {
    m_window = std::make_unique<Window>();
    Window& window = *m_window;
    window.output = output;
    const Geometry at = geometry(output);
    const auto edge = static_cast<std::int32_t>(kEdge);
    const auto width = static_cast<std::uint32_t>(at.surfaceW);
    const auto height = static_cast<std::uint32_t>(at.roomH + kBleed + (fixed() ? edge : kBleed));
    window.surface = std::make_unique<LayerSurface>(
        *m_wayland,
        LayerSurfaceConfig{
            .nameSpace = "andromeda-on-screen-keyboard",
            // Above panels and their click shields: it types into them too.
            .layer = LayerShellLayer::Overlay,
            .anchor = fixed() ? LayerShellAnchor::Bottom : LayerShellAnchor::Top | LayerShellAnchor::Left,
            .width = width,
            .height = height,
            // -1: its place counts from the edges of the screen, over the bar's and the dock's.
            .exclusiveZone = fixed() ? at.caseH + 2 * edge : -1,
            .keyboard = LayerShellKeyboard::None,
            .defaultWidth = width,
            .defaultHeight = height,
        }
    );
    if (!window.surface->initialize(output)) {
      kLog.warn("cannot show the on-screen keyboard");
      m_window.reset();
      m_open = false;
      return;
    }
    window.surface->setRenderContext(m_renderContext);
    window.surface->setAnimationManager(&window.animations);
    window.root.setAnimationManager(&window.animations);
    window.view.build(window.root, window.animations);
    window.view.setClosedCallback([this, alive = std::weak_ptr<void>(m_alive)] {
      DeferredCall::callLaterIfAlive(alive, [this] {
        if (!m_open) {
          destroyWindow();
        }
      });
    });
    window.surface->setPrepareFrameCallback([this](bool, bool) {
      if (m_window != nullptr) {
        prepareFrame(*m_window);
      }
    });
    window.surface->setSceneRoot(&window.root);
    window.surface->setClosedCallback([this, alive = std::weak_ptr<void>(m_alive)] {
      DeferredCall::callLaterIfAlive(alive, [this] {
        destroyWindow();
        (void)setOpen(false);
      });
    });
  }
  // Named ahead of its exclusive zone, which would else push floating windows.
  announce(geometry(m_window->output).box());
  place(*m_window);
  if (m_host.surface) {
    m_host.surface(wlSurface(), true);
  }
  enter(fresh);
}

void OskPanel::enter(bool fresh) {
  LayerSurface& surface = *m_window->surface;
  DskSurfaceClient* dsk = surface.dsk();
  const auto& motion = MotionService::instance();
  const shell::ChromeRetirePlan plan = shell::chromeRetirePlan(motion.enabled(), motion.reduced());
  if (dsk == nullptr || !plan.animate) {
    m_window->view.setOpen(true);
  } else {
    m_window->view.showAtRest();
    if (fresh) {
      const float travel = Tokens::spaceP32 * geometry(m_window->output).scale;
      shell::chromeSetStartPose(*dsk, {.dy = travel}, plan.translate);
    }
    shell::chromeAnimateArrival(*dsk, plan.translate, {});
  }
  surface.requestLayout();
}

void OskPanel::leave() {
  LayerSurface& surface = *m_window->surface;
  // Never shown: there is nothing to animate, and an unmapped surface gets no end of an animation.
  if (!surface.hasPresented()) {
    destroyWindow();
    return;
  }
  DskSurfaceClient* dsk = surface.dsk();
  const auto& motion = MotionService::instance();
  const shell::ChromeRetirePlan plan = shell::chromeRetirePlan(motion.enabled(), motion.reduced());
  if (dsk == nullptr || !plan.animate) {
    m_window->view.setOpen(false);
    surface.requestLayout();
    return;
  }
  const float travel = Tokens::spaceP32 * geometry(m_window->output).scale;
  shell::chromeAnimateExit(
      *dsk, {.dy = travel}, plan.translate,
      // The end of an exit that a reopen replaced can arrive after a later close: only the latest exit acts.
      [this, alive = std::weak_ptr<void>(m_alive), exit = ++m_exits](shell::ChromeTransition::EndReason /*reason*/) {
        DeferredCall::callLaterIfAlive(alive, [this, exit] {
          if (exit == m_exits && !m_open) {
            destroyWindow();
          }
        });
      }
  );
  surface.requestRedraw();
}

wl_surface* OskPanel::wlSurface() const { return m_window != nullptr ? m_window->surface->wlSurface() : nullptr; }

std::optional<InputRect> OskPanel::rectOn(wl_output* output) const {
  const WaylandOutput* info = m_wayland != nullptr ? m_wayland->findOutputByWl(output) : nullptr;
  if (!m_open || m_window == nullptr || info == nullptr || m_wayland->findOutputByWl(m_window->output) != info) {
    return std::nullopt;
  }
  const Geometry at = geometry(output);
  if (!fixed()) {
    const LayerSurface& surface = *m_window->surface;
    const InputRect box = at.box();
    return InputRect{
        .x = surface.marginLeft() + box.x, .y = surface.marginTop() + box.y, .width = at.caseW, .height = at.caseH
    };
  }
  return InputRect{
      .x = (info->logicalWidth - at.caseW) / 2,
      .y = info->logicalHeight - static_cast<std::int32_t>(kEdge) - at.caseH,
      .width = at.caseW,
      .height = at.caseH,
  };
}

void OskPanel::destroyWindow() {
  announce(std::nullopt);
  if (m_window != nullptr && m_host.surface) {
    m_host.surface(wlSurface(), false);
  }
  if (m_moveSync != nullptr) {
    wl_callback_destroy(m_moveSync);
    m_moveSync = nullptr;
  }
  m_drag.reset();
  m_restTimer.stop();
  m_restingAt.reset();
  m_window.reset();
}

void OskPanel::prepareFrame(Window& window) {
  LayerSurface& surface = *window.surface;
  if (surface.width() == 0 || surface.height() == 0) {
    return;
  }
  m_renderContext->makeCurrent(surface.renderTarget());
  const Geometry at = geometry(window.output);
  window.root.setSize(static_cast<float>(surface.width()), static_cast<float>(surface.height()));
  const InputRect box = at.box();
  if (m_open) {
    surface.setInputRegion({box});
    // Sent ahead of the frame that maps it or changes its size.
    announce(box);
  }
  const bool blurred = m_wayland->hasBackgroundEffectBlur();
  if (blurred) {
    surface.setBlurRegion(
        Surface::tessellateRoundedRect(box.x, box.y, box.width, box.height, m_model.board().radius * at.scale)
    );
  }
  window.view.layout(
      surface.renderTarget().renderer(), m_model, static_cast<float>(box.x), static_cast<float>(box.y), at.scale,
      {.light = isLightPalette(), .quiet = m_private, .blurred = blurred}
  );
}

void OskPanel::onConfigReload() {
  if (m_config == nullptr) {
    return;
  }
  const OskDesign before = m_model.design();
  const OskLook look = m_model.look();
  applyConfig();
  if (!onScreenKeyboardSettings(m_config->config()).enabled) {
    (void)setOpen(false);
  } else if (m_open && before != m_model.design()) {
    // Another design is another kind of surface.
    m_foot.reset();
    rebuild();
  } else if (m_open && look != m_model.look()) {
    // Another look is another size.
    rebuild();
  } else if (m_window != nullptr) {
    m_window->surface->requestLayout();
  }
}

void OskPanel::onThemeChanged() {
  if (m_window != nullptr) {
    m_window->surface->requestLayout();
  }
}

void OskPanel::onOutputChange() {
  if (m_window != nullptr) {
    rebuild();
  }
}

void OskPanel::rebuild() {
  const bool open = m_open;
  const bool openedByTap = m_openedByTap;
  const bool fieldGone = m_closeTimer.active();
  (void)setOpen(false);
  destroyWindow();
  if (!open || !setOpen(true)) {
    return;
  }
  m_openedByTap = openedByTap;
  if (fieldGone) {
    onTextField(std::nullopt);
  }
}

void OskPanel::sendKey(const OskKeyEvent& event) {
  if (event.code == 0 || event.repeat) {
    return;
  }
  const VirtualKey key{
      .code = event.code,
      .modifiers = event.modifiers,
      .pressed = event.pressed,
      .group = m_keymap.group(event.layout),
  };
  // The layouts load anew when the user changes them: the same place is then another keymap.
  const std::size_t id = m_keymapLoads * 256 + event.layout;
  if (!m_virtualKeyboard->type(key, id, [&] { return m_keymap.text(event.layout); })) {
    kLog.warn("the on-screen keyboard cannot type: no virtual keyboard");
  }
}

// A held letter opens its ring after a moment.
void OskPanel::scheduleTick() {
  const auto at = m_model.repeatAt();
  if (!at.has_value()) {
    m_tickTimer.stop();
    return;
  }
  const auto wait = std::chrono::ceil<std::chrono::milliseconds>(*at - OskModel::Clock::now());
  m_tickTimer.start(std::max(wait, std::chrono::milliseconds(1)), [this] {
    m_model.tick(OskModel::Clock::now());
    scheduleTick();
  });
}

std::pair<float, float> OskPanel::onBoard(double x, double y) const {
  const OskView& view = m_window->view;
  return {(static_cast<float>(x) - view.x()) / view.scale(), (static_cast<float>(y) - view.y()) / view.scale()};
}

bool OskPanel::press(OskModel::Contact contact, double x, double y) {
  const auto [bx, by] = onBoard(x, y);
  (void)m_model.press(contact, bx, by, OskModel::Clock::now());
  scheduleTick();
  if (m_window != nullptr && m_model.moves(contact) && !fixed() && !m_drag.has_value()) {
    m_foot = footOf(*m_window);
    m_restingAt = m_foot;
    m_drag = Drag{.contact = contact, .x = x, .y = y, .seen = *m_foot, .wanted = *m_foot};
  }
  return true;
}

void OskPanel::move(OskModel::Contact contact, double x, double y) {
  if (m_model.ring().has_value()) {
    const auto [bx, by] = onBoard(x, y);
    m_model.motion(contact, bx, by);
    return;
  }
  if (!m_drag.has_value() || m_drag->contact != contact || m_window == nullptr) {
    return;
  }
  moveTo({
      m_drag->seen.first + static_cast<std::int32_t>(std::lround(x - m_drag->x)),
      m_drag->seen.second + static_cast<std::int32_t>(std::lround(y - m_drag->y)),
  });
}

void OskPanel::endDrag(OskModel::Contact contact, bool lifted) {
  if (!m_drag.has_value() || m_drag->contact != contact) {
    return;
  }
  // A move that waits for the compositor is the last one: the case goes where the finger left it.
  if (m_window != nullptr && m_drag->moved && m_drag->wanted != m_foot) {
    m_foot = m_drag->wanted;
    place(*m_window);
  }
  const bool moved = m_drag->moved;
  m_drag.reset();
  m_restTimer.stop();
  m_restingAt.reset();
  if (!floating() && m_window != nullptr && m_foot.has_value()) {
    const OskField field = this->field(*m_window);
    if (moved) {
      m_spot = field.spotAt({m_foot->first - field.caseW / 2, m_foot->second - field.caseH}, m_spot);
      (void)m_config->setStateString(kStateOwner, kStateSpot, oskSpotText(m_spot));
    }
    m_foot.reset();
  }
  if (!moved && lifted) {
    tapHandle();
  }
  rest();
}

void OskPanel::release(OskModel::Contact contact) {
  endDrag(contact, true);
  m_model.release(contact);
  scheduleTick();
}

void OskPanel::cancel(OskModel::Contact contact) {
  endDrag(contact, false);
  m_model.cancel(contact);
  scheduleTick();
}

bool OskPanel::onPointerEvent(const PointerEvent& event) {
  if (m_window == nullptr || event.surface != m_window->surface.get()) {
    return false;
  }
  switch (event.type) {
  case PointerEvent::Type::Button:
    if (event.button == BTN_LEFT) {
      if (!event.pressed) {
        release(OskModel::kMouse);
      } else if (m_open) {
        (void)press(OskModel::kMouse, event.sx, event.sy);
      }
    }
    break;
  case PointerEvent::Type::Motion:
    move(OskModel::kMouse, event.sx, event.sy);
    break;
  case PointerEvent::Type::Leave:
    // A held button keeps the pointer here: a leave means the press was taken away.
    cancel(OskModel::kMouse);
    break;
  case PointerEvent::Type::Enter:
  case PointerEvent::Type::Axis:
    break;
  }
  return true;
}

bool OskPanel::onTouchEvent(const TouchEvent& event) {
  if (m_window == nullptr || event.surface != m_window->surface.get()) {
    return false;
  }
  switch (event.phase) {
  case TouchEvent::Phase::Down:
    return m_open && press(event.id, event.sx, event.sy);
  case TouchEvent::Phase::Motion:
    move(event.id, event.sx, event.sy);
    break;
  case TouchEvent::Phase::Up:
    release(event.id);
    break;
  case TouchEvent::Phase::Cancel:
    cancel(event.id);
    break;
  }
  return true;
}
