#include "ui/files/photo_ink.h"

#include "core/input/input_codes.h"
#include "core/input/key_modifiers.h"
#include "core/input/key_symbols.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "render/scene/texture_shader_node.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/input.h"
#include "ui/files/photo_shader.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <iterator>
#include <numbers>
#include <utility>

using photo_edit::Point;
using photo_marks::View;

namespace {
  constexpr Logger kLog("photo-ink");
  const Color kWhite{1.0F, 1.0F, 1.0F, 1.0F};
  const Color kDark{0.0F, 0.0F, 0.0F, 0.35F};
  constexpr float kDot = 10.0F;
  constexpr float kCatch = 14.0F;   // how far from a handle it can be caught
  constexpr float kReach = 8.0F;    // and a line
  constexpr float kStart = 4.0F;    // a drag this long draws or moves
  constexpr float kFramePad = 6.0F; // around a line
  constexpr int kMostPx = 4096;     // of a mark's texture
  constexpr std::int64_t kDoubleClickMs = 400;

  // Cairo's pixels as they are: blue first, colour already times alpha.
  constexpr std::string_view kInkShader = R"(
precision highp float;
uniform sampler2D u_texture;
uniform float u_opacity;
varying vec2 v_texcoord;
void main() {
  gl_FragColor = texture2D(u_texture, v_texcoord).bgra * u_opacity;
}
)";

  Color colorOf(std::uint32_t ink) {
    return {static_cast<float>((ink >> 16) & 255) / 255.0F, static_cast<float>((ink >> 8) & 255) / 255.0F, static_cast<float>(ink & 255) / 255.0F, 1.0F};
  }

  std::int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  }

  // The same mark at another place gives the same pixels.
  bool onlyMoved(const photo_edit::Mark& a, const photo_edit::Mark& b) {
    if (a.kind != b.kind || a.kind == photo_edit::Mark::Kind::Blur || a.ink != b.ink || a.size != b.size || a.degrees != b.degrees ||
        a.points.size() != b.points.size() || a.text != b.text) {
      return false;
    }
    const float dx = b.points[0].x - a.points[0].x;
    const float dy = b.points[0].y - a.points[0].y;
    for (std::size_t i = 0; i < a.points.size(); ++i) {
      const bool half = a.framed() && i == 1;
      if (std::abs(b.points[i].x - a.points[i].x - (half ? 0.0F : dx)) > 1e-5F || std::abs(b.points[i].y - a.points[i].y - (half ? 0.0F : dy)) > 1e-5F) {
        return false;
      }
    }
    return true;
  }
} // namespace

PhotoInk::PhotoInk(float scale, Host host, Brush& brush) : m_scale(scale), m_host(std::move(host)), m_brush(&brush) {
  auto clip = std::make_unique<Node>();
  clip->setClipChildren(true);
  clip->setHitTestVisible(false);
  m_clip = addChild(std::move(clip));
  auto area = std::make_unique<InputArea>();
  area->setCursorShape(CursorShape::Crosshair);
  area->setOnPress([this](const InputArea::PointerData& d) {
    if (d.button != BTN_LEFT) {
      return;
    }
    d.pressed ? press(d.localX + m_area->x(), d.localY + m_area->y()) : release();
  });
  area->setOnMotion([this](const InputArea::PointerData& d) { motion(d.localX + m_area->x(), d.localY + m_area->y()); });
  area->setOnCancel([this] { release(); });
  m_area = static_cast<InputArea*>(addChild(std::move(area)));
  auto frame = std::make_unique<Node>();
  frame->setHitTestVisible(false);
  const auto line = [this](Node& in, const Color& color, float width) {
    auto box = ui::box({.radius = Tokens::spaceP2 * m_scale});
    box->setBorder(color, width * m_scale);
    box->setHitTestVisible(false);
    return static_cast<Box*>(in.addChild(std::move(box)));
  };
  m_frameDark = line(*frame, kDark, 3.0F);
  m_frameLine = line(*frame, kWhite, 1.5F);
  m_frame = addChild(std::move(frame));
  for (Box*& dot : m_dots) {
    dot = static_cast<Box*>(addChild(ui::box({.radius = kDot * m_scale / 2.0F})));
    dot->setFill(kWhite);
    dot->setBorder(kDark, m_scale);
    dot->setHitTestVisible(false);
  }
  const float side = Tokens::spaceP24 * m_scale;
  Button::ButtonPalette colors;
  colors.normal = {.bg = colorSpecFromRole(ColorRole::Popover), .border = colorSpecFromRole(ColorRole::Stroke), .label = colorSpecFromRole(ColorRole::Label1)};
  colors.hover = colors.pressed = colors.disabled = colors.normal;
  colors.borderWidth = std::max(1.0F, m_scale / 2.0F);
  addChild(ui::button({.out = &m_remove, .glyph = std::string("x"), .glyphSize = Tokens::spaceP12 * m_scale, .customPalette = colors,
                       .tooltip = i18n::tr("desk.photo.remove"), .minWidth = side, .minHeight = side, .maxHeight = side, .paddingV = 0.0F, .paddingH = 0.0F,
                       .radius = side / 2.0F, .onClick = [this] { remove(); }}));
  setMode(Mode::Off);
}

PhotoInk::~PhotoInk() {
  if (m_renderer != nullptr) {
    dropTextures(*m_renderer);
  }
}

void PhotoInk::dropTextures(Renderer& renderer) {
  for (Shown& shown : m_shown) {
    if (shown.texture.id != 0) {
      renderer.textureManager().unload(shown.texture);
    }
    shown.texture = {};
    shown.node->setTexture({});
  }
}

Point PhotoInk::toPhoto(float x, float y) const {
  // Around a tiny photo there is room for far more than it: marks stay near it (photo_edit::cleanedMarks).
  const auto near = [this](float v) { return std::clamp(v / m_place.longer, -1.0F, 1.0F); };
  return photo_marks::turned({.x = near(x - m_place.middle.x), .y = near(y - m_place.middle.y)}, -m_place.degrees);
}

Point PhotoInk::toNode(Point p) const {
  const Point at = photo_marks::turned(p, m_place.degrees);
  return {.x = m_place.middle.x + (at.x * m_place.longer), .y = m_place.middle.y + (at.y * m_place.longer)};
}

void PhotoInk::setMode(Mode mode) {
  if (mode != m_mode) {
    finishText();
    release();
    pick(-1);
  }
  m_mode = mode;
  setHitTestVisible(mode != Mode::Off); // it lies over the crop's corners
  m_area->setEnabled(mode != Mode::Off);
  m_area->setVisible(mode != Mode::Off);
  m_area->setCursorShape(CursorShape::Crosshair);
  markLayoutDirty();
}

void PhotoInk::setTool(Kind kind) {
  finishText();
  (hiding() ? m_brush->hide : m_brush->draw) = kind;
  pick(-1); // for the next mark: a solid part never turns into a blurred one behind people's back
}

void PhotoInk::setInk(std::uint32_t ink) {
  m_brush->ink = ink;
  if (m_typing) {
    m_typing->mark.ink = ink;
    m_input->setTextColorOverride(colorOf(ink), colorOf(ink));
  } else if (m_chosen >= 0) {
    auto marks = m_marks;
    marks[static_cast<std::size_t>(m_chosen)].ink = ink;
    commit(std::move(marks));
  }
  markLayoutDirty();
}

void PhotoInk::setThickness(float size) {
  (kindNow() == Kind::Text ? m_brush->text : m_brush->line) = size;
  if (m_typing) {
    m_typing->mark.size = size;
  } else if (m_chosen >= 0) {
    release();
    auto marks = m_marks;
    marks[static_cast<std::size_t>(m_chosen)].size = size;
    m_host.change(std::move(marks)); // the dial says where the step begins and ends
  }
  markLayoutDirty();
}

PhotoInk::Kind PhotoInk::kindNow() const {
  return m_typing ? Kind::Text : m_chosen >= 0 ? m_marks[static_cast<std::size_t>(m_chosen)].kind : tool();
}
float PhotoInk::sizeNow() const {
  return m_typing ? m_typing->mark.size
         : m_chosen >= 0 ? m_marks[static_cast<std::size_t>(m_chosen)].size
         : tool() == Kind::Text ? m_brush->text : m_brush->line;
}
std::uint32_t PhotoInk::inkNow() const { return m_typing ? m_typing->mark.ink : m_chosen >= 0 ? m_marks[static_cast<std::size_t>(m_chosen)].ink : m_brush->ink; }

void PhotoInk::setPlace(const Place& place) { m_place = place; }

void PhotoInk::setMarks(const std::vector<Mark>& marks) {
  if (marks == m_marks) {
    return;
  }
  m_marks = marks;
  if (m_chosen >= static_cast<int>(m_marks.size())) {
    release();
    m_chosen = -1;
    m_host.picked();
  }
  markLayoutDirty();
}

void PhotoInk::setPhoto(const photo_edit::Picture* photo, int version) {
  m_photo = photo;
  m_photoVersion = version;
}

void PhotoInk::setRecipe(const photo_edit::Recipe& recipe) {
  const photo_edit::Recipe worn = photo_edit::worn(recipe);
  m_light = {.turns = worn.turns, .mirror = worn.mirror, .grade = worn.grade, .parts = worn.parts, .marks = {}};
  // For the turned photo, which is what this node is given.
  photo_edit::Recipe shows{.degrees = recipe.degrees, .cx = recipe.cx, .cy = recipe.cy, .cw = recipe.cw, .ch = recipe.ch, .grade = {}, .parts = {}, .marks = {}};
  std::ranges::copy_if(recipe.marks, std::back_inserter(shows.marks), &Mark::hides);
  if (shows != m_shows) {
    m_shows = std::move(shows);
    markLayoutDirty();
  }
}

void PhotoInk::setShown(bool shown) { setVisible(shown); }

void PhotoInk::commit(std::vector<Mark> marks) {
  release(); // a key during a drag: the drag ends here, its mark may be gone
  m_host.begin();
  m_host.change(std::move(marks));
  m_host.end();
}

void PhotoInk::pick(int index) {
  if (m_chosen != index) {
    m_chosen = index;
    m_host.picked();
    markLayoutDirty();
  }
}

void PhotoInk::remove() {
  if (m_chosen < 0) {
    return;
  }
  release();
  auto marks = m_marks;
  marks.erase(marks.begin() + m_chosen);
  pick(-1);
  commit(std::move(marks));
}

std::vector<Point> PhotoInk::handles() const {
  std::vector<Point> out;
  if (m_chosen < 0 || m_typing) {
    return out;
  }
  const Mark& mark = m_marks[static_cast<std::size_t>(m_chosen)];
  if (mark.kind == Kind::Arrow) {
    out = {toNode(mark.points[0]), toNode(mark.points[1])};
  } else if (mark.framed() || mark.kind == Kind::Text) {
    for (const Point& p : photo_marks::cornersOf(mark)) {
      out.push_back(toNode(p));
    }
  }
  return out;
}

void PhotoInk::press(float x, float y) {
  if (m_mode == Mode::Off) {
    return;
  }
  const bool typed = m_typing.has_value();
  finishText();
  const Point p = toPhoto(x, y);
  m_pressed = p;
  m_pressedNode = {.x = x, .y = y};
  m_moved = false;
  const auto held = handles();
  for (std::size_t i = 0; i < held.size(); ++i) {
    if (std::hypot(held[i].x - x, held[i].y - y) <= kCatch * m_scale) {
      m_hold = Hold::Corner;
      m_handle = i;
      m_from = m_marks[static_cast<std::size_t>(m_chosen)];
      m_host.begin();
      return;
    }
  }
  if (!freehand()) {
    if (const int at = photo_marks::markAt(m_marks, p, kReach * m_scale / m_place.longer, hiding()); at >= 0) {
      const auto now = nowMs();
      const Mark& mark = m_marks[static_cast<std::size_t>(at)];
      const bool again = mark.kind == Kind::Text && at == m_lastText && now - m_lastPress < kDoubleClickMs;
      m_lastText = mark.kind == Kind::Text ? at : -1;
      m_lastPress = now;
      if (again) {
        type(at, mark);
        return;
      }
      pick(at);
      m_hold = Hold::Move;
      m_from = mark;
      m_host.begin();
      return;
    }
  }
  const bool had = m_chosen >= 0 || typed;
  pick(-1);
  if (m_marks.size() >= photo_edit::kMostMarks) {
    return; // more would be missing from the saved photo
  }
  if (tool() == Kind::Text) {
    if (!had) { // the press that ends one text does not begin another
      Mark mark{.kind = Kind::Text, .ink = m_brush->ink, .size = m_brush->text, .degrees = -m_place.degrees, .points = {p}, .text = {}};
      type(-1, std::move(mark));
    }
    return;
  }
  m_hold = Hold::Draw;
  m_host.begin();
  if (freehand()) {
    auto marks = m_marks;
    marks.push_back({.kind = tool(), .ink = m_brush->ink, .size = m_brush->line, .points = {p}, .text = {}});
    m_host.change(std::move(marks));
  }
}

void PhotoInk::shape(Mark& mark, Point p) const {
  if (mark.kind == Kind::Arrow) {
    mark.points[m_handle] = p;
    return;
  }
  // The corner across stays where it is.
  const Point across = photo_marks::cornersOf(m_from)[(m_handle + 2) % 4];
  const Point in = photo_marks::turned({.x = p.x - across.x, .y = p.y - across.y}, -mark.degrees);
  if (mark.kind == Kind::Text) {
    const Point half = photo_marks::halfOf(m_from);
    const float grown = std::max(std::abs(in.x) / std::max(1e-5F, 2.0F * half.x), std::abs(in.y) / std::max(1e-5F, 2.0F * half.y));
    mark.size = std::clamp(m_from.size * grown, 0.01F, 0.3F);
    const float by = mark.size / m_from.size;
    const Point middle = photo_marks::middleOf(m_from);
    mark.points[0] = {.x = across.x + ((middle.x - across.x) * by), .y = across.y + ((middle.y - across.y) * by)};
    return;
  }
  const float least = 0.008F;
  const Point half{.x = std::max(least, std::abs(in.x) / 2.0F), .y = std::max(least, std::abs(in.y) / 2.0F)};
  const Point middle = photo_marks::turned({.x = in.x < 0.0F ? -half.x : half.x, .y = in.y < 0.0F ? -half.y : half.y}, mark.degrees);
  mark.points = {{.x = across.x + middle.x, .y = across.y + middle.y}, half};
}

void PhotoInk::motion(float x, float y) {
  if (m_hold == Hold::None) {
    hover(x, y);
    return;
  }
  const Point p = toPhoto(x, y);
  const float gone = std::hypot(x - m_pressedNode.x, y - m_pressedNode.y);
  if (!m_moved && gone < kStart * m_scale) {
    return;
  }
  const bool first = !std::exchange(m_moved, true);
  auto marks = m_marks;
  if (m_hold == Hold::Move && m_chosen >= 0) {
    Mark& mark = marks[static_cast<std::size_t>(m_chosen)];
    mark = m_from;
    photo_marks::move(mark, p.x - m_pressed.x, p.y - m_pressed.y);
  } else if (m_hold == Hold::Corner && m_chosen >= 0) {
    shape(marks[static_cast<std::size_t>(m_chosen)], p);
    if (marks[static_cast<std::size_t>(m_chosen)].kind == Kind::Text) {
      m_brush->text = marks[static_cast<std::size_t>(m_chosen)].size;
    }
  } else if (m_hold == Hold::Draw && freehand()) {
    if (marks.empty()) {
      return;
    }
    auto& points = marks.back().points;
    // As fine as the eye sees it, no finer.
    if (points.size() >= photo_edit::kMostPoints || std::hypot(points.back().x - p.x, points.back().y - p.y) * m_place.longer < 1.5F * m_scale) {
      return;
    }
    points.push_back(p);
  } else if (m_hold == Hold::Draw) {
    if (first) {
      Mark mark{.kind = tool(), .ink = hiding() ? 0x17171BU : m_brush->ink, .size = m_brush->line, .points = {}, .text = {}};
      if (tool() == Kind::Arrow) {
        mark.points = {m_pressed, p};
      } else {
        mark.degrees = -m_place.degrees; // upright on screen
        mark.points = {m_pressed, {.x = 1e-4F, .y = 1e-4F}};
      }
      marks.push_back(std::move(mark));
      m_from = marks.back();
      m_handle = tool() == Kind::Arrow ? 1 : 2;
    }
    shape(marks.back(), p);
  } else {
    return;
  }
  m_host.change(std::move(marks));
  if (first && m_hold == Hold::Draw && !freehand()) {
    pick(static_cast<int>(m_marks.size()) - 1);
  }
}

void PhotoInk::release() {
  if (std::exchange(m_hold, Hold::None) != Hold::None) {
    m_host.end();
    markLayoutDirty();
  }
}

void PhotoInk::hover(float x, float y) {
  CursorShape shape = tool() == Kind::Text ? CursorShape::Text : CursorShape::Crosshair;
  if (!freehand() && photo_marks::markAt(m_marks, toPhoto(x, y), kReach * m_scale / m_place.longer, hiding()) >= 0) {
    shape = CursorShape::Move;
  }
  const auto held = handles();
  for (std::size_t i = 0; i < held.size(); ++i) {
    if (std::hypot(held[i].x - x, held[i].y - y) <= kCatch * m_scale) {
      shape = held.size() == 2 ? CursorShape::Crosshair : i % 2 == 0 ? CursorShape::NwseResize : CursorShape::NeswResize;
    }
  }
  m_area->setCursorShape(shape);
}

// ---- text ----------------------------------------------------------------------------------------------------------

void PhotoInk::type(int index, Mark mark) {
  pick(-1);
  const Point half = photo_marks::halfOf(mark);
  const Point back = photo_marks::turned({.x = -half.x, .y = 0.0F}, mark.degrees);
  m_typing = Typing{.index = index, .mark = mark, .left = {.x = mark.points[0].x + back.x, .y = mark.points[0].y + back.y}};
  if (m_input == nullptr) {
    m_input = static_cast<Input*>(addChild(std::make_unique<Input>()));
    m_input->setFrameVisible(false);
    m_input->setHorizontalPadding(0.0F);
    m_input->setFontWeight(FontWeight::SemiBold);
    m_input->inputArea()->setCapturesAllKeys(true);
    m_input->inputArea()->setCapturesTab(true);
    m_input->inputArea()->setAccessible({.role = AccessibleRole::TextField, .name = i18n::tr("desk.photo.text")});
    m_input->setOnChange([this](const std::string& text) {
      if (m_typing) {
        m_typing->mark.text = text;
        markLayoutDirty();
      }
    });
    m_input->setOnSubmit([this](const std::string&) { finishText(); });
    m_input->setOnKeyEvent([this](std::uint32_t sym, std::uint32_t) {
      if (!KeySymbol::isEscape(sym)) {
        return false;
      }
      finishText();
      return true;
    });
  }
  m_input->setVisible(true);
  m_input->setTextColorOverride(colorOf(mark.ink), colorOf(mark.ink));
  m_input->setValue(mark.text);
  m_host.focus(m_input->inputArea());
  if (!mark.text.empty()) {
    m_input->selectAll();
  }
  m_host.picked();
  kLog.debug("photo text typing"); // tests/e2e/files_photo_edit.sh
  markLayoutDirty();
}

void PhotoInk::placeText(Mark& mark) const {
  const Point to = photo_marks::turned({.x = photo_marks::halfOf(mark).x, .y = 0.0F}, mark.degrees);
  mark.points = {{.x = m_typing->left.x + to.x, .y = m_typing->left.y + to.y}};
}

void PhotoInk::finishText() {
  if (!m_typing) {
    return;
  }
  Mark mark = m_typing->mark;
  mark.text.erase(mark.text.find_last_not_of(" \t\n") + 1);
  placeText(mark);
  const int index = m_typing->index;
  m_typing.reset();
  m_input->setVisible(false);
  m_host.focus(nullptr);
  auto marks = m_marks;
  int chosen = -1;
  if (index >= 0 && index < static_cast<int>(marks.size())) {
    if (mark.text.empty()) {
      marks.erase(marks.begin() + index);
    } else {
      marks[static_cast<std::size_t>(index)] = mark;
      chosen = index;
    }
  } else if (!mark.text.empty()) {
    marks.push_back(mark);
    chosen = static_cast<int>(marks.size()) - 1;
  }
  if (marks != m_marks) {
    commit(std::move(marks));
  }
  pick(chosen);
  m_host.picked();
  markLayoutDirty();
}

bool PhotoInk::onKey(const KeyboardEvent& event) {
  if (m_mode == Mode::Off || m_chosen < 0 || m_typing || !event.pressed) {
    return false;
  }
  const std::uint32_t mods = event.modifiers & (KeyMod::Ctrl | KeyMod::Shift | KeyMod::Alt);
  if (KeySymbol::isEscape(event.sym)) {
    pick(-1);
    return true;
  }
  if (KeySymbol::isBackspaceOrDelete(event.sym) && mods == 0) {
    remove();
    return true;
  }
  const Mark& mark = m_marks[static_cast<std::size_t>(m_chosen)];
  if (KeySymbol::isEnter(event.sym) && mark.kind == Kind::Text) {
    type(m_chosen, mark);
    return true;
  }
  const float dx = KeySymbol::isLeft(event.sym) ? -1.0F : KeySymbol::isRight(event.sym) ? 1.0F : 0.0F;
  const float dy = KeySymbol::isUp(event.sym) ? -1.0F : KeySymbol::isDown(event.sym) ? 1.0F : 0.0F;
  if (dx != 0.0F || dy != 0.0F) {
    const float step = (mods == KeyMod::Shift ? 10.0F : 1.0F) * m_scale / m_place.longer;
    const Point by = photo_marks::turned({.x = dx * step, .y = dy * step}, -m_place.degrees);
    auto marks = m_marks;
    photo_marks::move(marks[static_cast<std::size_t>(m_chosen)], by.x, by.y);
    commit(std::move(marks));
    return true;
  }
  return false;
}

// ---- layout --------------------------------------------------------------------------------------------------------

void PhotoInk::doLayout(Renderer& renderer) {
  m_renderer = &renderer;
  const LayoutRect& c = m_place.crop;
  m_clip->setPosition(c.x, c.y);
  m_clip->setSize(c.width, c.height);
  m_area->setPosition(c.x, c.y);
  m_area->setSize(c.width, c.height);
  layoutMarks(renderer);
  layoutHandles();
  layoutText(renderer);
}

void PhotoInk::layoutMarks(Renderer& renderer) {
  while (m_shown.size() > m_marks.size()) {
    if (m_shown.back().texture.id != 0) {
      renderer.textureManager().unload(m_shown.back().texture);
    }
    (void)m_clip->removeChild(m_shown.back().node);
    m_shown.pop_back();
  }
  TextureManager& textures = renderer.textureManager();
  const float px = renderer.renderScale();
  const Point middle{.x = std::round((m_place.middle.x - m_place.crop.x) * px), .y = std::round((m_place.middle.y - m_place.crop.y) * px)};
  const View view{.scale = m_place.longer * px, .degrees = m_place.degrees};
  // Blurs lie under everything else, as in the saved file.
  std::vector<std::size_t> order;
  for (const bool blurs : {true, false}) {
    for (std::size_t i = 0; i < m_marks.size(); ++i) {
      if ((m_marks[i].kind == Kind::Blur) == blurs) {
        order.push_back(i);
      }
    }
  }
  for (std::size_t n = 0; n < order.size(); ++n) {
    const std::size_t index = order[n];
    const Mark& mark = m_marks[index];
    if (n == m_shown.size()) {
      m_shown.push_back({.node = static_cast<TextureShaderNode*>(m_clip->addChild(std::make_unique<TextureShaderNode>()))});
    }
    Shown& shown = m_shown[n];
    const bool blur = mark.kind == Kind::Blur;
    const bool alive = shown.texture.id != 0 && shown.texture.generation == textures.generation() && shown.mark.points.size() > 0;
    shown.node->setVisible(!m_typing || m_typing->index != static_cast<int>(index));
    if (blur) {
      // The light of a part lies in the pixels, any other in the shader.
      const bool parted = !m_light.parts.empty();
      const photo_edit::Recipe baked = parted ? m_light : photo_edit::Recipe{};
      if (!alive || shown.mark != mark || shown.photo != m_photoVersion || shown.from != m_shows || shown.light != baked) {
        if (m_photo == nullptr || m_photo->rgba.empty()) {
          continue;
        }
        auto small = photo_marks::blurred(m_photo->rgba.data(), {.width = m_photo->width, .height = m_photo->height}, m_shows, mark);
        if (parted) {
          photo_marks::lightBlurred(small, m_light, mark);
        }
        shown.from = m_shows;
        shown.light = baked;
        if (!alive) {
          shown.texture = {};
        }
        textures.replace(shown.texture, small.rgba.data(), small.width, small.height, TextureDataFormat::Rgba, TextureFilter::Linear, false);
        photo_shader::setUp(*shown.node, 0.0F);
      }
      const float w = 2.0F * mark.points[1].x * m_place.longer;
      const float h = 2.0F * mark.points[1].y * m_place.longer;
      const Point at = toNode(mark.points[0]);
      shown.node->setSize(w, h);
      shown.node->setPosition(at.x - m_place.crop.x - (w / 2.0F), at.y - m_place.crop.y - (h / 2.0F));
      shown.node->setRotation((mark.degrees + m_place.degrees) * std::numbers::pi_v<float> / 180.0F);
      photo_shader::setShape(*shown.node, photo_marks::kCorner * m_place.longer);
      photo_shader::setGrade(*shown.node, parted ? photo_edit::Grade{} : m_light.grade);
    } else {
      const auto area = photo_marks::areaOf(mark, view);
      const bool same = alive && shown.view == view && onlyMoved(shown.mark, mark) && area.width <= shown.area.width + 1 && area.height <= shown.area.height + 1;
      if (same) {
        shown.area.x = area.x;
        shown.area.y = area.y;
      } else {
        // A mark far larger than the view is drawn coarser.
        const float less = std::min(1.0F, static_cast<float>(kMostPx) / static_cast<float>(std::max({area.width, area.height, 1})));
        const View fine{.scale = view.scale * less, .degrees = view.degrees};
        const auto small = less < 1.0F ? photo_marks::areaOf(mark, fine) : area;
        const auto pixels = photo_marks::drawn(mark, fine, small);
        if (pixels.empty()) {
          shown.node->setVisible(false);
          continue;
        }
        if (!alive) {
          shown.texture = {};
        }
        textures.replace(shown.texture, pixels.data(), small.width, small.height, TextureDataFormat::Rgba, TextureFilter::Linear, false);
        shown.area = area;
        shown.view = view;
        shown.node->setFragment(kInkShader);
        shown.node->setRotation(0.0F);
      }
      shown.node->setPosition((middle.x + static_cast<float>(shown.area.x)) / px, (middle.y + static_cast<float>(shown.area.y)) / px);
      shown.node->setSize(static_cast<float>(shown.area.width) / px, static_cast<float>(shown.area.height) / px);
    }
    shown.mark = mark;
    shown.photo = m_photoVersion;
    shown.node->setTexture(shown.texture.id);
  }
}

void PhotoInk::layoutHandles() {
  const bool chosen = m_chosen >= 0 && !m_typing && m_mode != Mode::Off;
  const Mark* mark = chosen ? &m_marks[static_cast<std::size_t>(m_chosen)] : nullptr;
  const bool framed = chosen && mark->kind != Kind::Arrow;
  m_frame->setVisible(framed);
  const auto held = chosen ? handles() : std::vector<Point>{};
  const float dot = kDot * m_scale;
  for (std::size_t i = 0; i < m_dots.size(); ++i) {
    m_dots[i]->setVisible(i < held.size());
    if (i < held.size()) {
      m_dots[i]->setPosition(held[i].x - (dot / 2.0F), held[i].y - (dot / 2.0F));
      m_dots[i]->setSize(dot, dot);
    }
  }
  m_remove->setVisible(chosen && m_hold == Hold::None);
  if (!chosen) {
    return;
  }
  const auto corners = photo_marks::cornersOf(*mark);
  const Point middle = toNode(photo_marks::middleOf(*mark));
  const float w = std::hypot(corners[1].x - corners[0].x, corners[1].y - corners[0].y) * m_place.longer;
  const float h = std::hypot(corners[3].x - corners[0].x, corners[3].y - corners[0].y) * m_place.longer;
  const float pad = mark->framed() || mark->kind == Kind::Text ? 0.0F : kFramePad * m_scale;
  if (framed) {
    const float hair = 0.75F * m_scale;
    m_frame->setSize(w + pad + pad, h + pad + pad);
    m_frame->setPosition(middle.x - (w / 2.0F) - pad, middle.y - (h / 2.0F) - pad);
    m_frame->setRotation((mark->degrees + m_place.degrees) * std::numbers::pi_v<float> / 180.0F);
    m_frameDark->setPosition(-2.0F * hair, -2.0F * hair);
    m_frameDark->setFrameSize(m_frame->width() + (4.0F * hair), m_frame->height() + (4.0F * hair));
    m_frameLine->setPosition(-hair, -hair);
    m_frameLine->setFrameSize(m_frame->width() + (2.0F * hair), m_frame->height() + (2.0F * hair));
  }
  // The cross stands off the top right, inside the view.
  Point top{.x = -1e9F, .y = 1e9F};
  for (const Point& p : corners) {
    const Point at = toNode(p);
    top = {.x = std::max(top.x, at.x), .y = std::min(top.y, at.y)};
  }
  const float side = Tokens::spaceP24 * m_scale;
  const float off = Tokens::spaceP8 * m_scale;
  m_remove->setPosition(std::clamp(top.x + off, 0.0F, std::max(0.0F, width() - side)), std::clamp(top.y - off - side, 0.0F, std::max(0.0F, height() - side)));
  m_remove->setSize(side, side);
  if (m_renderer != nullptr) {
    m_remove->layout(*m_renderer);
  }
}

void PhotoInk::layoutText(Renderer& renderer) {
  if (!m_typing) {
    return;
  }
  Mark mark = m_typing->mark;
  const float font = mark.size * m_place.longer;
  const Point half = photo_marks::halfOf(mark);
  const float w = (2.0F * half.x * m_place.longer) + (font * 2.0F); // room for the next letters
  const float h = std::max(2.0F * half.y * m_place.longer, font * 1.25F);
  const Point left = toNode(m_typing->left);
  m_input->setFontSize(font);
  m_input->setControlHeight(h);
  m_input->setMinLayoutWidth(w);
  m_input->setPosition(left.x, left.y - (h / 2.0F));
  m_input->setSize(w, h);
  m_input->layout(renderer);
}

void PhotoInk::appendGeometry(std::string& out) const {
  const auto add = [&](std::string_view id, float x, float y) {
    float sx = 0.0F;
    float sy = 0.0F;
    Node::mapToScene(this, x, y, sx, sy);
    out += std::format("photo-edit {} {} {}\n", id, static_cast<int>(sx), static_cast<int>(sy));
  };
  const auto held = handles();
  for (std::size_t i = 0; i < held.size(); ++i) {
    add(std::format("mark-handle-{}", i), held[i].x, held[i].y);
  }
  if (m_remove->visible()) {
    add("mark-remove", m_remove->x() + (m_remove->width() / 2.0F), m_remove->y() + (m_remove->height() / 2.0F));
  }
}
