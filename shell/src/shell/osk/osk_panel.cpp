#include "shell/osk/osk_panel.h"

#include "compositors/shell_wayland_connection.h"
#include "compositors/virtual_keyboard_service.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "design_tokens.h"
#include "platform/input_events.h"
#include "render/render_context.h"
#include "shell/osk/osk_overlay.h"
#include "ui/palette.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <linux/input-event-codes.h>
#include <utility>
#include <wayland-client.h>

namespace {

  constexpr Logger kLog("osk");
  constexpr float kEdge = 8.0F;
  // Room around the case for its shadow.
  constexpr std::int32_t kBleed = 48;
  constexpr float kMaxShare = 0.5F;
  constexpr std::chrono::milliseconds kFieldGone{400};

} // namespace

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
      .hide = [this] { (void)setOpen(false); },
      .emoji =
          [this] {
            if (m_host.emoji) {
              m_host.emoji();
            }
          },
      .changed =
          [this] {
            if (m_window != nullptr) {
              m_window->surface->requestLayout();
            }
          },
  });
  applyConfig();
}

void OskPanel::applyConfig() {
  const OnScreenKeyboardConfig& config = m_config->config().onScreenKeyboard;
  m_model.setBoard(oskDesignFromName(config.design), oskLookFromName(config.look), OskPlace::App);
}

bool OskPanel::floating() const noexcept { return m_model.design() == OskDesign::Pocket; }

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
      || (open && (!m_config->config().onScreenKeyboard.enabled || !m_virtualKeyboard->isAvailable()))) {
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
    show();
  } else {
    m_drag.reset();
    // Lifts every key that is down, so none sticks in the app.
    m_model.reset();
    if (m_window != nullptr) {
      m_window->surface->setExclusiveZone(floating() ? -1 : 0);
      m_window->surface->setInputRegion({});
      m_window->view.setOpen(false);
      m_window->surface->requestLayout();
    }
  }
  // It may have found no surface to show on.
  m_wayland->followTextInput(m_open);
  const bool hideDock = m_open && !floating();
  if (hideDock != m_dockHidden) {
    m_dockHidden = hideDock;
    if (m_host.dockHidden) {
      m_host.dockHidden(hideDock);
    }
  }
  return m_open == open;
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
  if (m_config != nullptr && m_config->config().onScreenKeyboard.openOnTouch && !m_open) {
    m_openedByTap = setOpen(true);
  }
}

void OskPanel::onTextField(bool active) {
  if (active || !m_openedByTap) {
    m_closeTimer.stop();
    return;
  }
  // A move from one field to the next has no field in between.
  m_closeTimer.start(kFieldGone, [this] {
    if (m_openedByTap) {
      (void)setOpen(false);
    }
  });
}

OskPanel::Geometry OskPanel::geometry(wl_output* output) const {
  const WaylandOutput* info = m_wayland->findOutputByWl(output);
  const float w = info != nullptr && info->logicalWidth > 0 ? static_cast<float>(info->logicalWidth) : 1280.0F;
  const float h = info != nullptr && info->logicalHeight > 0 ? static_cast<float>(info->logicalHeight) : 800.0F;
  const OskBoard& board = m_model.board();
  const float ui = m_config->config().accessibility.uiScale;
  const float scale = std::max(0.1F, std::min({ui, (w - 2.0F * kEdge) / board.w, h * kMaxShare / board.h}));
  return {
      .scale = scale,
      .caseW = static_cast<std::int32_t>(std::ceil(board.w * scale)),
      .caseH = static_cast<std::int32_t>(std::ceil(board.h * scale)),
  };
}

void OskPanel::place(Window& window) {
  const Geometry at = geometry(window.output);
  const auto edge = static_cast<std::int32_t>(kEdge);
  LayerSurface& surface = *window.surface;
  if (floating()) {
    const WaylandOutput* info = m_wayland->findOutputByWl(window.output);
    const std::int32_t w = info != nullptr ? info->logicalWidth : 1280;
    const std::int32_t h = info != nullptr ? info->logicalHeight : 800;
    const std::int32_t room = m_host.dockRoom ? m_host.dockRoom(window.output) : 0;
    const auto [x, y] = within(window, m_position.value_or(Position{(w - at.caseW) / 2, h - edge - room - at.caseH}));
    surface.setMargins(y - kBleed, 0, 0, x - kBleed);
  } else {
    surface.setExclusiveZone(m_open ? at.caseH + 2 * edge : 0);
  }
}

OskPanel::Position OskPanel::within(const Window& window, Position position) const {
  const Geometry at = geometry(window.output);
  const WaylandOutput* info = m_wayland->findOutputByWl(window.output);
  const std::int32_t w = info != nullptr ? info->logicalWidth : 1280;
  const std::int32_t h = info != nullptr ? info->logicalHeight : 800;
  return {
      std::clamp(position.first, 0, std::max(0, w - at.caseW)),
      std::clamp(position.second, 0, std::max(0, h - at.caseH))
  };
}

void OskPanel::moveTo(Position position) {
  m_drag->wanted = within(*m_window, position);
  if (m_moveSync != nullptr || m_drag->wanted == m_position) {
    return;
  }
  m_position = m_drag->wanted;
  place(*m_window);
  static constexpr wl_callback_listener kListener{.done = &OskPanel::moveSynced};
  m_moveSync = wl_display_sync(m_wayland->display());
  if (m_moveSync == nullptr) {
    m_drag->settle(*m_position);
    return;
  }
  wl_callback_add_listener(m_moveSync, &kListener, this);
}

void OskPanel::moveSynced(void* data, wl_callback* callback, std::uint32_t /*serial*/) {
  auto* self = static_cast<OskPanel*>(data);
  wl_callback_destroy(callback);
  self->m_moveSync = nullptr;
  if (self->m_drag.has_value() && self->m_window != nullptr) {
    self->m_drag->settle(*self->m_position);
    self->moveTo(self->m_drag->wanted);
  }
}

void OskPanel::show() {
  wl_output* output = m_host.output ? m_host.output() : nullptr;
  if (m_window != nullptr && m_window->output != output) {
    destroyWindow();
  }
  if (m_window == nullptr) {
    m_window = std::make_unique<Window>();
    Window& window = *m_window;
    window.output = output;
    const Geometry at = geometry(output);
    const auto edge = static_cast<std::int32_t>(kEdge);
    const auto width = static_cast<std::uint32_t>(at.caseW + 2 * kBleed);
    const auto height = static_cast<std::uint32_t>(at.caseH + kBleed + (floating() ? kBleed : edge));
    window.surface = std::make_unique<LayerSurface>(
        *m_wayland,
        LayerSurfaceConfig{
            .nameSpace = "andromeda-on-screen-keyboard",
            // Above panels and their click shields: it types into them too.
            .layer = LayerShellLayer::Overlay,
            .anchor = floating() ? LayerShellAnchor::Top | LayerShellAnchor::Left : LayerShellAnchor::Bottom,
            .width = width,
            .height = height,
            // -1: Pocket floats over the bar and the dock's places.
            .exclusiveZone = floating() ? -1 : at.caseH + 2 * edge,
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
  place(*m_window);
  if (m_host.surface) {
    m_host.surface(wlSurface(), true);
  }
  m_window->view.setOpen(true);
  m_window->surface->requestLayout();
}

wl_surface* OskPanel::wlSurface() const { return m_window != nullptr ? m_window->surface->wlSurface() : nullptr; }

std::optional<InputRect> OskPanel::rectOn(wl_output* output) const {
  const WaylandOutput* info = m_wayland != nullptr ? m_wayland->findOutputByWl(output) : nullptr;
  if (!m_open || m_window == nullptr || info == nullptr || m_wayland->findOutputByWl(m_window->output) != info) {
    return std::nullopt;
  }
  const Geometry at = geometry(output);
  if (floating()) {
    const LayerSurface& surface = *m_window->surface;
    return InputRect{
        .x = surface.marginLeft() + kBleed, .y = surface.marginTop() + kBleed, .width = at.caseW, .height = at.caseH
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
  if (m_window != nullptr && m_host.surface) {
    m_host.surface(wlSurface(), false);
  }
  if (m_moveSync != nullptr) {
    wl_callback_destroy(m_moveSync);
    m_moveSync = nullptr;
  }
  m_drag.reset();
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
  const InputRect box{.x = kBleed, .y = kBleed, .width = at.caseW, .height = at.caseH};
  if (m_open) {
    surface.setInputRegion({box});
  }
  const bool blurred = m_wayland->hasBackgroundEffectBlur();
  if (blurred) {
    surface.setBlurRegion(
        Surface::tessellateRoundedRect(box.x, box.y, box.width, box.height, m_model.board().radius * at.scale)
    );
  }
  window.view.layout(
      surface.renderTarget().renderer(), m_model, static_cast<float>(kBleed), static_cast<float>(kBleed), at.scale,
      {.light = isLightPalette(), .quiet = m_private, .blurred = blurred}
  );
}

void OskPanel::onConfigReload() {
  if (m_config == nullptr) {
    return;
  }
  const OskDesign before = m_model.design();
  applyConfig();
  if (!m_config->config().onScreenKeyboard.enabled) {
    (void)setOpen(false);
  } else if (m_open && before != m_model.design()) {
    // Another design is another kind of surface.
    (void)setOpen(false);
    destroyWindow();
    m_position.reset();
    (void)setOpen(true);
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
  if (m_window == nullptr) {
    return;
  }
  const bool open = m_open;
  (void)setOpen(false);
  destroyWindow();
  (void)setOpen(open);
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
  if (m_window != nullptr && m_model.moves(contact)) {
    m_position = Position{m_window->surface->marginLeft() + kBleed, m_window->surface->marginTop() + kBleed};
    m_drag = Drag{.contact = contact, .x = x, .y = y, .seen = *m_position, .wanted = *m_position};
  }
  return true;
}

void OskPanel::move(OskModel::Contact contact, double x, double y) {
  if (m_model.ring().has_value()) {
    const auto [bx, by] = onBoard(x, y);
    m_model.motion(contact, bx, by);
    return;
  }
  if (!m_drag.has_value() || m_drag->contact != contact || !floating() || m_window == nullptr) {
    return;
  }
  moveTo({
      m_drag->seen.first + static_cast<std::int32_t>(std::lround(x - m_drag->x)),
      m_drag->seen.second + static_cast<std::int32_t>(std::lround(y - m_drag->y)),
  });
}

void OskPanel::release(OskModel::Contact contact) {
  if (m_drag.has_value() && m_drag->contact == contact) {
    m_drag.reset();
  }
  m_model.release(contact);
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
    release(OskModel::kMouse);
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
  case TouchEvent::Phase::Cancel:
    release(event.id);
    break;
  }
  return true;
}
