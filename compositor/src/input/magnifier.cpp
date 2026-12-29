#include "input/magnifier.h"

#include "core/session_state.h"
#include "output/output.h"
#include "output/screens.h"
#include "output/zoom.h"
#include "policy/cursor_part.h"
#include "policy/desktop_shell_part.h"
#include "policy/policy_context.h"
#include "policy/seat_part.h"
#include "policy/text_input_part.h"
#include "policy/xwayland_part.h"
#include "scene/scene_layers.h"
#include "scene/surface_position.h"
#include "server/desktop_settings_manager.h"
#include "settings/input_settings.h"

#include <algorithm>
#include <format>
#include <string>

namespace andromeda {

  namespace {
    constexpr double kLargeTextLevel = 2.5;
  } // namespace

  Magnifier::Magnifier(const PolicyContext& context) : m_context(context) { m_context.ports.magnifier = this; }

  Magnifier::~Magnifier() { m_context.ports.magnifier = &noMagnifier(); }

  void Magnifier::setLargeText(bool lens) {
    if (lens == m_largeText) {
      return;
    }
    m_largeText = lens;
    if (!m_settings.enabled) {
      // The lens opens on the output under the pointer, not on the one the magnifier used last.
      m_active = nullptr;
      apply();
    }
  }

  ZoomSettings Magnifier::shown() const {
    ZoomSettings shown = m_settings;
    if (!shown.enabled && m_largeText) {
      shown.enabled = true;
      shown.level = kLargeTextLevel;
      shown.style = ZoomStyle::Lens;
      shown.pointer = ZoomPointer::Centred;
    }
    return shown;
  }

  void Magnifier::configure() {
    m_settings = inputSettings().accessibility.zoom;
    apply();
  }

  void Magnifier::step(int direction) {
    ZoomSettings next = m_settings;
    next.step(direction);
    change(next);
  }

  void Magnifier::toggle() {
    ZoomSettings next = m_settings;
    next.enabled = !next.enabled;
    change(next);
  }

  void Magnifier::turnOff() {
    ZoomSettings next = m_settings;
    next.enabled = false;
    change(next);
  }

  void Magnifier::change(const ZoomSettings& next) {
    if (next == m_settings) {
      return;
    }
    const ZoomSettings previous = m_settings;
    m_settings = next;
    apply();
    DesktopSettingsManager* settings = m_context.parts.desktopSettings.get();
    if (settings == nullptr) {
      return;
    }
    if (next.level != previous.level) {
      settings->write("input.accessibility.zoom_level", std::format("{}", next.level));
    }
    if (next.enabled != previous.enabled) {
      settings->write("input.accessibility.zoom", next.enabled ? "true" : "false");
    }
  }

  Output* Magnifier::activeOutput() const {
    for (const auto& output : m_context.model.screens.all()) {
      if (output.get() == m_active) {
        return output.get();
      }
    }
    const wlr_cursor* cursor = m_context.above.cursor->wlr();
    Output* under = m_context.model.screens.at(cursor->x, cursor->y);
    return under != nullptr || m_context.model.screens.all().empty() ? under
                                                                     : m_context.model.screens.all().front().get();
  }

  void Magnifier::apply() {
    if (m_context.above.cursor == nullptr) {
      return;
    }
    const Output* active = activeOutput();
    m_active = active;
    const ZoomSettings settings = shown();
    const bool lens = settings.style == ZoomStyle::Lens;
    const wlr_cursor* cursor = m_context.above.cursor->wlr();
    for (const auto& output : m_context.model.screens.all()) {
      OutputZoom& zoom = output->zoom();
      // A mirror shows its source's frame, magnified already.
      const bool own = output->mirrorSource() == nullptr && (!lens || output.get() == active);
      const double factor = own ? settings.factor() : 1.0;
      if (factor > 1.0 && !zoom.magnifies()) {
        const wlr_box box = output->layoutBox();
        if (m_context.model.screens.at(cursor->x, cursor->y) == output.get()) {
          zoom.warpPointer(cursor->x, cursor->y);
        } else {
          zoom.warpPointer(box.x + (box.width / 2.0), box.y + (box.height / 2.0));
        }
      }
      zoom.set(factor, settings.style, settings.pointer);
    }
    if (TextInputPart* relay = m_context.above.inputMethodRelay.get(); relay != nullptr) {
      relay->refreshTextInputFocus();
    }
    publishFollow();
  }

  void Magnifier::publishFollow() {
    DesktopShellPart* shell = m_context.above.desktopShell.get();
    if (shell == nullptr) {
      return;
    }
    shell->setZoomFollow(m_settings.enabled && m_settings.followCaret, m_settings.enabled && m_settings.followFocus);
  }

  void Magnifier::activate(Output& output) {
    if (&output == m_active) {
      return;
    }
    m_active = &output;
    // Only the active output has a lens.
    if (shown().style == ZoomStyle::Lens) {
      apply();
    }
  }

  void Magnifier::pointerMoved(bool absolute) {
    if (!shown().enabled) {
      return;
    }
    m_caretLedAt.reset();
    const wlr_cursor* cursor = m_context.above.cursor->wlr();
    if (Output* output = m_context.model.screens.at(cursor->x, cursor->y); output != nullptr) {
      activate(*output);
      output->zoom().movePointer(cursor->x, cursor->y, absolute);
    }
  }

  void Magnifier::pointerWarped() {
    if (!shown().enabled) {
      return;
    }
    const wlr_cursor* cursor = m_context.above.cursor->wlr();
    if (Output* output = m_context.model.screens.at(cursor->x, cursor->y); output != nullptr) {
      activate(*output);
      output->zoom().warpPointer(cursor->x, cursor->y);
    }
  }

  bool Magnifier::dragging() const {
    return m_context.above.seat->wlr()->pointer_state.button_count > 0 || !m_context.above.cursor->isPassthrough();
  }

  void Magnifier::textCaret(wlr_surface* surface, const wlr_box* rect) {
    if (rect == nullptr) {
      if (m_textCaret && m_textCaret->surface == surface) {
        textFocusChanged();
      }
      return;
    }
    // A commit that leaves the caret where it was is no new cause.
    if (m_textCaret
        && m_textCaret->surface == surface
        && m_textCaret->rect.x == rect->x
        && m_textCaret->rect.y == rect->y
        && m_textCaret->rect.width == rect->width
        && m_textCaret->rect.height == rect->height) {
      return;
    }
    m_textCaret = Caret{.surface = surface, .rect = *rect};
    if (followsCaret() && !dragging()) {
      m_caretLedAt = follow(surface, *rect);
    }
  }

  void Magnifier::settle(const Output& output) {
    if (!m_caretLedAt || !m_textCaret || &output != m_active || !followsCaret() || dragging()) {
      return;
    }
    const auto at = surfaceLayoutPosition(m_context.model.layers.scene(), m_textCaret->surface);
    if (at && at != m_caretLedAt) {
      m_caretLedAt = follow(m_textCaret->surface, m_textCaret->rect);
    }
  }

  void Magnifier::reported(ZoomTarget target, const wlr_box& rect) {
    const bool wanted = target == ZoomTarget::Caret ? m_settings.followCaret : m_settings.followFocus;
    if (!m_settings.enabled || !wanted || m_context.model.session.locked() || dragging()) {
      return;
    }
    wlr_surface* surface = m_context.above.seat->wlr()->keyboard_state.focused_surface;
    if (surface == nullptr) {
      return;
    }
    // The compositor knows the caret of a text input itself.
    if (target == ZoomTarget::Caret && m_textCaret && m_textCaret->surface == surface) {
      return;
    }
    m_caretLedAt.reset();
    follow(surface, rect);
  }

  std::optional<std::pair<int, int>> Magnifier::follow(wlr_surface* surface, const wlr_box& rect) {
    const auto at = surfaceLayoutPosition(m_context.model.layers.scene(), surface);
    if (!at) {
      return std::nullopt;
    }
    // Surface units per layout unit: above 1 for an X11 window drawn at native resolution.
    const XwaylandPart* xwayland = m_context.above.xwayland.get();
    const double scale = xwayland != nullptr ? xwayland->surfaceScale(surface) : 1.0;
    // What lies outside the window is another window's.
    const double width = surface->current.width;
    const double height = surface->current.height;
    const double left = rect.x / scale;
    const double top = rect.y / scale;
    if (left > width || top > height || left + (rect.width / scale) < 0 || top + (rect.height / scale) < 0) {
      return at;
    }
    const wlr_fbox target{
        .x = at->first + left,
        .y = at->second + top,
        .width = std::max(1.0, rect.width / scale),
        .height = std::max(1.0, rect.height / scale),
    };
    Output* output = m_context.model.screens.at(target.x + (target.width / 2.0), target.y + (target.height / 2.0));
    if (output == nullptr) {
      return at;
    }
    activate(*output);
    output->zoom().follow(target);
    if (output->zoom().pointerDisplaced()) {
      m_context.above.cursor->hideCursor();
    }
    return at;
  }

  void Magnifier::contentAt(double& lx, double& ly) const {
    if (const Output* output = m_context.model.screens.at(lx, ly); output != nullptr) {
      output->zoom().contentAt(lx, ly);
    }
  }

} // namespace andromeda
