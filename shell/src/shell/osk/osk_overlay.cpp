#include "shell/osk/osk_overlay.h"

#include "design_tokens.h"
#include "platform/input_events.h"

#include <algorithm>
#include <utility>

namespace {

  constexpr const float& kEdge = Tokens::spaceP8;
  // On a small screen it never takes more than this of the height.
  constexpr float kMaxShare = 0.55F;

} // namespace

OskDesign oskDesignFromName(std::string_view name) noexcept {
  return name == "pocket" ? OskDesign::Pocket : OskDesign::Deck;
}

OskLook oskLookFromName(std::string_view name) noexcept { return name == "clear" ? OskLook::Clear : OskLook::Backlit; }

std::vector<std::string> oskLayoutsFor(std::string_view language) {
  if (language == "ne" || language.starts_with("ne-") || language.starts_with("ne_")) {
    return {"np"};
  }
  return {};
}

void OskOverlay::attach(Node& root, AnimationManager& animations, Host host) {
  m_root = &root;
  m_animations = &animations;
  m_host = std::move(host);
}

void OskOverlay::ensureParts() {
  if (m_parts != nullptr || m_root == nullptr) {
    return;
  }
  m_parts = std::make_unique<Parts>();
  m_parts->view.build(*m_root, *m_animations);
  m_parts->model.setHost({
      .key =
          [this](const OskKeyEvent& event) {
            if (m_host.key) {
              m_host.key(
                  KeyboardEvent{
                      .sym = event.sym,
                      .utf32 = event.utf32,
                      .key = event.code,
                      .modifiers = event.modifiers,
                      .pressed = event.pressed,
                      .repeat = event.repeat,
                  }
              );
            }
          },
      .hide = [this] { setOpen(false); },
      .changed =
          [this] {
            if (m_host.changed) {
              m_host.changed();
            }
          },
  });
  m_parts->model.setBoard(m_design, m_look, m_place);
}

void OskOverlay::configure(OskDesign design, OskLook look, OskPlace place) {
  m_design = design;
  m_look = look;
  m_place = place;
  if (m_parts != nullptr) {
    m_parts->model.setBoard(design, look, place);
  }
}

void OskOverlay::setOpen(bool open) {
  if (m_open == open || m_root == nullptr) {
    return;
  }
  m_open = open;
  if (open) {
    ensureParts();
    std::string seat = m_host.seatKeymap ? m_host.seatKeymap() : std::string();
    std::vector<std::string> layouts = m_host.layouts ? m_host.layouts() : std::vector<std::string>();
    if (m_parts->keymap.count() == 0 || seat != m_seatKeymap || layouts != m_layouts) {
      m_parts->keymap.load(seat, layouts);
      m_seatKeymap = std::move(seat);
      m_layouts = std::move(layouts);
    }
    // Every password starts in English, with nothing latched.
    m_parts->model.keymapChanged();
    m_dragX = m_dragY = 0.0F;
  } else {
    m_drag.reset();
    m_parts->model.reset();
  }
  m_parts->view.setOpen(open);
  if (m_host.changed) {
    m_host.changed();
  }
}

float OskOverlay::scaleFor(const OskBoard& board, float sw, float sh, float uiScale) const {
  return std::max(0.1F, std::min({uiScale, (sw - 2.0F * kEdge) / board.w, sh * kMaxShare / board.h}));
}

float OskOverlay::top(float sw, float sh, float uiScale) const {
  if (!m_open || m_parts == nullptr) {
    return 0.0F;
  }
  const OskBoard& board = m_parts->model.board();
  const float s = scaleFor(board, sw, sh, uiScale);
  return sh - (kEdge + board.h) * s;
}

float OskOverlay::width(float sw, float sh, float uiScale) const {
  if (!m_open || m_parts == nullptr) {
    return 0.0F;
  }
  const OskBoard& board = m_parts->model.board();
  return board.w * scaleFor(board, sw, sh, uiScale);
}

void OskOverlay::layout(Renderer& renderer, float sw, float sh, float uiScale) {
  if (m_parts == nullptr) {
    return;
  }
  const OskBoard& board = m_parts->model.board();
  const float s = scaleFor(board, sw, sh, uiScale);
  const float w = board.w * s;
  const float h = board.h * s;
  const float x = std::clamp((sw - w) * 0.5F + m_dragX, 0.0F, std::max(0.0F, sw - w));
  const float y = std::clamp(sh - kEdge * s - h + m_dragY, 0.0F, std::max(0.0F, sh - h));
  // The lock wallpaper may be sharp, and nothing blurs it under a piece of the same surface.
  m_parts->view.layout(renderer, m_parts->model, x, y, s, {.light = false, .quiet = true, .blurred = false});
}

bool OskOverlay::press(OskModel::Contact contact, float x, float y, Clock::time_point now) {
  if (!m_open || m_parts == nullptr) {
    return false;
  }
  const OskView& view = m_parts->view;
  const OskBoard& board = m_parts->model.board();
  const float bx = (x - view.x()) / view.scale();
  const float by = (y - view.y()) / view.scale();
  if (bx < 0.0F || by < 0.0F || bx >= board.w || by >= board.h) {
    return false;
  }
  (void)m_parts->model.press(contact, bx, by, now);
  if (m_parts->model.moves(contact)) {
    m_drag = Drag{.contact = contact, .x = x - m_dragX, .y = y - m_dragY};
  }
  return true;
}

void OskOverlay::move(OskModel::Contact contact, float x, float y) {
  if (!m_drag.has_value() || m_drag->contact != contact) {
    return;
  }
  m_dragX = x - m_drag->x;
  m_dragY = y - m_drag->y;
  if (m_host.changed) {
    m_host.changed();
  }
}

void OskOverlay::release(OskModel::Contact contact) {
  if (m_drag.has_value() && m_drag->contact == contact) {
    m_drag.reset();
  }
  if (m_parts != nullptr) {
    m_parts->model.release(contact);
  }
}

std::optional<OskOverlay::Clock::time_point> OskOverlay::repeatAt() const {
  return m_parts != nullptr ? m_parts->model.repeatAt() : std::nullopt;
}

void OskOverlay::tick(Clock::time_point now) {
  if (m_parts != nullptr) {
    m_parts->model.tick(now);
  }
}
