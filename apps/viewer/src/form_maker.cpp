#include "form_maker.h"

#include "app/app_window.h"
#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/segmented.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/wayland_seat.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
    constexpr float kSlip = 3.0F;  // points a hand moves in a press
    constexpr float kLeast = 6.0F; // points of a side
    constexpr float kEdge = 5.0F;  // px beside a side that still are on it
    constexpr float kLines = 34.0F; // points: a box this high takes several lines
    constexpr float kNear = 160.0F; // points to the next answer of a question

    struct Look {
      Field::Kind kind;
      const char* glyph;
      const char* name;
      float width; // of one that is put down with a press
      float height;
    };
    constexpr std::array kLooks{Look{Field::Kind::Text, "cursor-text", "viewer.form.text", 160.0F, 18.0F},
                                Look{Field::Kind::Check, "square-check", "viewer.form.check", 12.0F, 12.0F},
                                Look{Field::Kind::Radio, "circle-dot", "viewer.form.radio", 12.0F, 12.0F},
                                Look{Field::Kind::Choice, "selector", "viewer.form.choice", 160.0F, 18.0F},
                                Look{Field::Kind::Signature, "signature", "viewer.form.signature", 180.0F, 40.0F}};

    // A list that is open is a choice here: whether several can be picked is one of its settings.
    Field::Kind shownAs(Field::Kind kind) { return kind == Field::Kind::List ? Field::Kind::Choice : kind; }

    const Look& lookOf(Field::Kind kind) { return *std::ranges::find(kLooks, shownAs(kind), &Look::kind); }

    bool holds(const RectF& r, annot::Point p, float beside = 0.0F) {
      return p.x >= r.x0 - beside && p.x <= r.x1 + beside && p.y >= r.y0 - beside && p.y <= r.y1 + beside;
    }

    RectF between(annot::Point a, annot::Point b) { return {std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y)}; }

    float area(const RectF& r) { return (r.x1 - r.x0) * (r.y1 - r.y0); }

    std::vector<std::string> linesOf(const std::string& text) {
      std::vector<std::string> out;
      for (std::size_t from = 0; from < text.size();) {
        const std::size_t end = std::min(text.find('\n', from), text.size());
        std::string line = text.substr(from, end - from);
        const auto first = line.find_first_not_of(" \t");
        if (first != std::string::npos) {
          out.push_back(line.substr(first, line.find_last_not_of(" \t") - first + 1));
        }
        from = end + 1;
      }
      return out;
    }
  } // namespace

  FormMaker::FormMaker(Host host) : m_host(std::move(host)) {}
  FormMaker::~FormMaker() = default;

  void FormMaker::start() {
    m_looking = true;
    m_host.look();
  }

  void FormMaker::stop() {
    rename();
    m_looking = false;
    m_drag.reset();
    m_taken.clear();
    m_takeUp.clear();
  }

  void FormMaker::found(std::vector<Making> places) {
    if (!std::exchange(m_looking, false)) {
      return;
    }
    if (places.empty()) {
      m_host.bars();
      return;
    }
    kLog.info("a form of {} places", places.size());
    make(std::move(places), false);
  }

  void FormMaker::fieldsRead() {
    m_put.clear();
    std::erase_if(m_taken, [this](std::uint32_t id) { return byId(id) == nullptr; });
    if (!m_takeUp.empty()) {
      std::set<std::uint32_t> ids;
      for (const auto& [page, box] : m_takeUp) {
        for (const Field& f : m_host.fields()) {
          if (f.page == page && std::abs(f.box.x0 - box.x0) < 1.0F && std::abs(f.box.y0 - box.y0) < 1.0F && std::abs(f.box.x1 - box.x1) < 1.0F) {
            ids.insert(f.id);
          }
        }
      }
      if (!ids.empty()) {
        m_takeUp.clear();
        m_taken = std::move(ids);
      }
    }
    m_host.bars();
  }

  // What is where.

  const Field* FormMaker::byId(std::uint32_t id) const {
    const auto& all = m_host.fields();
    const auto it = std::ranges::find(all, id, &Field::id);
    return it != all.end() && !it->place() && it->kind != Kind::Button ? &*it : nullptr;
  }

  const Field* FormMaker::only() const { return m_taken.size() == 1 ? byId(*m_taken.begin()) : nullptr; }

  std::vector<const Field*> FormMaker::taken() const {
    std::vector<const Field*> out;
    for (const Field& f : m_host.fields()) {
      if (m_taken.contains(f.id)) {
        out.push_back(&f);
      }
    }
    return out;
  }

  const Field* FormMaker::at(std::size_t page, annot::Point p) const {
    const Field* found = nullptr;
    for (const Field& f : m_host.fields()) {
      if (f.page != page || f.place() || f.kind == Kind::Button || !holds(boxOf(f), p, f.button() ? 2.0F : 0.0F)) {
        continue;
      }
      if (found == nullptr || area(f.box) < area(found->box)) {
        found = &f;
      }
    }
    return found;
  }

  FormMaker::Sides FormMaker::sidesAt(std::size_t page, annot::Point p) const {
    const Field* f = only();
    if (f == nullptr || f->page != page) {
      return {};
    }
    const RectF b = boxOf(*f);
    const float near = kEdge * m_host.window->uiScale() / m_host.zoom();
    if (!holds(b, p, near)) {
      return {};
    }
    // The middle of a small one still moves it.
    const float inX = std::min(near, (b.x1 - b.x0) / 4.0F);
    const float inY = std::min(near, (b.y1 - b.y0) / 4.0F);
    return {.left = p.x < b.x0 + inX, .top = p.y < b.y0 + inY, .right = p.x > b.x1 - inX, .bottom = p.y > b.y1 - inY};
  }

  RectF FormMaker::boxOf(const Field& f) const {
    const auto put = std::ranges::find(m_put, f.id, &std::pair<std::uint32_t, RectF>::first);
    RectF b = put != m_put.end() ? put->second : f.box;
    if (!m_drag || !m_drag->moved || !m_taken.contains(f.id) || m_drag->page != f.page) {
      return b;
    }
    const float dx = m_drag->to.x - m_drag->from.x;
    const float dy = m_drag->to.y - m_drag->from.y;
    if (m_drag->what == Drag::What::Move) {
      return {b.x0 + dx, b.y0 + dy, b.x1 + dx, b.y1 + dy};
    }
    if (m_drag->what == Drag::What::Size) {
      const Sides& s = m_drag->sides;
      if (s.left) {
        b.x0 = std::min(snapped(b.x0 + dx, true, f.page), b.x1 - kLeast);
      }
      if (s.right) {
        b.x1 = std::max(snapped(b.x1 + dx, true, f.page), b.x0 + kLeast);
      }
      if (s.top) {
        b.y0 = std::min(snapped(b.y0 + dy, false, f.page), b.y1 - kLeast);
      }
      if (s.bottom) {
        b.y1 = std::max(snapped(b.y1 + dy, false, f.page), b.y0 + kLeast);
      }
    }
    return b;
  }

  float FormMaker::snapped(float v, bool across, std::size_t page) const {
    const float near = kEdge * m_host.window->uiScale() / m_host.zoom();
    float best = v;
    float least = near;
    for (const Field& f : m_host.fields()) {
      if (f.page != page || f.place() || m_taken.contains(f.id)) {
        continue;
      }
      for (const float side : across ? std::array{f.box.x0, f.box.x1} : std::array{f.box.y0, f.box.y1}) {
        if (std::abs(side - v) < least) {
          least = std::abs(side - v);
          best = side;
        }
      }
    }
    return best;
  }

  RectF FormMaker::drawn() const {
    const std::size_t page = m_drag->page;
    return between({snapped(m_drag->from.x, true, page), snapped(m_drag->from.y, false, page)},
                   {snapped(m_drag->to.x, true, page), snapped(m_drag->to.y, false, page)});
  }

  void FormMaker::take(std::set<std::uint32_t> ids) {
    if (ids == m_taken) {
      return;
    }
    rename();
    std::set<std::size_t> pages;
    for (const std::set<std::uint32_t>* some : {&ids, &m_taken}) {
      for (const std::uint32_t id : *some) {
        if (const Field* f = byId(id)) {
          pages.insert(f->page);
        }
      }
    }
    m_taken = std::move(ids);
    for (const std::size_t page : pages) {
      redraw(page);
    }
    m_host.bars();
  }

  void FormMaker::takeAll(std::size_t page) {
    std::set<std::uint32_t> ids;
    for (const Field& f : m_host.fields()) {
      if (f.page == page && byId(f.id) != nullptr) {
        ids.insert(f.id);
      }
    }
    take(std::move(ids));
  }

  void FormMaker::redraw(std::size_t page) const { m_host.draw(page); }

  // The hand.

  void FormMaker::press(std::size_t page, annot::Point at, bool pressed, bool more) {
    if (pressed) {
      rename();
      m_drag = Drag{.page = page, .from = at, .to = at};
      if (more) {
        m_drag->what = Drag::What::Take;
      } else if (const Sides sides = sidesAt(page, at); sides.any()) {
        m_drag->what = Drag::What::Size;
        m_drag->sides = sides;
      } else if (const Field* f = this->at(page, at)) {
        m_drag->what = Drag::What::Move;
        if (!m_taken.contains(f->id)) {
          take({f->id});
        }
      }
      return;
    }
    if (!m_drag) {
      return;
    }
    m_drag->to = at;
    const Drag drag = *m_drag;
    if (!drag.moved) {
      m_drag.reset();
      const Field* f = this->at(page, at);
      if (drag.what == Drag::What::Take) {
        if (f != nullptr) {
          std::set<std::uint32_t> ids = m_taken;
          if (!ids.erase(f->id)) {
            ids.insert(f->id);
          }
          take(std::move(ids));
        }
      } else if (drag.what == Drag::What::Move && f != nullptr) {
        take({f->id});
      } else if (drag.what == Drag::What::New) {
        if (!m_taken.empty()) {
          take({}); // the first press beside a box lets it go
          return;
        }
        const Look& look = lookOf(m_kind);
        const auto [w, h] = m_host.size(page);
        const float x = std::clamp(at.x - (look.width < 20.0F ? look.width / 2.0F : 0.0F), 0.0F, std::max(0.0F, w - look.width));
        const float y = std::clamp(at.y - look.height / 2.0F, 0.0F, std::max(0.0F, h - look.height));
        add(page, {x, y, x + look.width, y + look.height});
      }
      return;
    }
    if (drag.what == Drag::What::Move || drag.what == Drag::What::Size) {
      std::vector<std::pair<const Field*, RectF>> boxes;
      for (const Field* f : taken()) {
        if (f->page == page) {
          boxes.emplace_back(f, boxOf(*f));
        }
      }
      m_drag.reset();
      put(std::move(boxes));
      return;
    }
    const RectF box = drag.what == Drag::What::New ? drawn() : between(drag.from, drag.to);
    m_drag.reset();
    if (drag.what == Drag::What::Take) {
      std::set<std::uint32_t> ids = m_taken;
      for (const Field& f : m_host.fields()) {
        if (f.page == page && byId(f.id) != nullptr && f.box.x0 < box.x1 && f.box.x1 > box.x0 && f.box.y0 < box.y1 && f.box.y1 > box.y0) {
          ids.insert(f.id);
        }
      }
      redraw(page);
      take(std::move(ids));
      return;
    }
    redraw(page);
    if (box.x1 - box.x0 >= kLeast && box.y1 - box.y0 >= kLeast) {
      add(page, box);
    }
  }

  void FormMaker::motion(std::size_t page, annot::Point at) {
    if (!m_drag || page != m_drag->page) {
      return;
    }
    const auto [w, h] = m_host.size(page);
    at = {std::clamp(at.x, 0.0F, w), std::clamp(at.y, 0.0F, h)};
    if (!m_drag->moved && std::abs(at.x - m_drag->from.x) < kSlip && std::abs(at.y - m_drag->from.y) < kSlip) {
      return;
    }
    m_drag->moved = true;
    m_drag->to = at;
    if (m_drag->what == Drag::What::Move) {
      // The one in hand lines up with its neighbours, and stays on the page.
      RectF whole{1e9F, 1e9F, -1e9F, -1e9F};
      for (const Field* f : taken()) {
        if (f->page == page) {
          whole = {std::min(whole.x0, f->box.x0), std::min(whole.y0, f->box.y0), std::max(whole.x1, f->box.x1), std::max(whole.y1, f->box.y1)};
        }
      }
      const auto lined = [&](float low, float high, float by, bool across, float most) {
        by = std::clamp(by, -low, std::max(-low, most - high));
        const float a = snapped(low + by, across, page) - low;
        const float b = snapped(high + by, across, page) - high;
        return a != by ? a : b;
      };
      m_drag->to = {m_drag->from.x + lined(whole.x0, whole.x1, at.x - m_drag->from.x, true, w),
                    m_drag->from.y + lined(whole.y0, whole.y1, at.y - m_drag->from.y, false, h)};
    }
    redraw(page);
  }

  CursorShape FormMaker::cursor(std::size_t page, annot::Point p) const {
    const Sides s = m_drag && m_drag->what == Drag::What::Size ? m_drag->sides : sidesAt(page, p);
    if (s.any()) {
      const bool x = s.left || s.right;
      const bool y = s.top || s.bottom;
      return !y ? CursorShape::EwResize : !x ? CursorShape::NsResize : s.left == s.top ? CursorShape::NwseResize : CursorShape::NeswResize;
    }
    if (m_drag) {
      return m_drag->what == Drag::What::Move ? CursorShape::Grabbing : CursorShape::Crosshair;
    }
    const Field* f = at(page, p);
    return f == nullptr ? CursorShape::Crosshair : m_taken.contains(f->id) ? CursorShape::Grab : CursorShape::Pointer;
  }

  bool FormMaker::onKey(const KeyboardEvent& event) {
    if ((event.modifiers & (KeyMod::Ctrl | KeyMod::Alt)) != 0) {
      return false;
    }
    const bool shift = (event.modifiers & KeyMod::Shift) != 0;
    const float step = shift ? 10.0F : 1.0F;
    const auto by = [&](float x, float y) {
      if (m_taken.empty()) {
        return false;
      }
      std::vector<std::pair<const Field*, RectF>> boxes;
      for (const Field* f : taken()) {
        const RectF b = boxOf(*f);
        boxes.emplace_back(f, RectF{b.x0 + x, b.y0 + y, b.x1 + x, b.y1 + y});
      }
      put(std::move(boxes));
      return true;
    };
    switch (event.sym) {
    case XKB_KEY_Tab:
    case XKB_KEY_ISO_Left_Tab: {
      std::vector<const Field*> all;
      for (const Field& f : m_host.fields()) {
        if (byId(f.id) != nullptr) {
          all.push_back(&f);
        }
      }
      if (all.empty()) {
        return false;
      }
      const bool back = shift || event.sym == XKB_KEY_ISO_Left_Tab;
      const auto now = std::ranges::find_if(all, [this](const Field* f) { return m_taken.contains(f->id); });
      const std::size_t n = all.size();
      const std::size_t i = now == all.end() ? (back ? n - 1 : 0) : (static_cast<std::size_t>(now - all.begin()) + (back ? n - 1 : 1)) % n;
      const Field* next = all[i];
      const RectF box = next->box;
      const std::size_t page = next->page;
      take({next->id});
      m_host.reveal(page, box);
      return true;
    }
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
      if (only() == nullptr || m_name == nullptr) {
        return false;
      }
      m_host.window->input().setKeyboardFocus(m_name->inputArea());
      m_name->selectAll();
      return true;
    case XKB_KEY_Escape:
      if (m_drag) {
        const std::size_t page = m_drag->page;
        m_drag.reset();
        redraw(page);
        return true;
      }
      if (m_taken.empty()) {
        return false;
      }
      take({});
      return true;
    case XKB_KEY_BackSpace:
    case XKB_KEY_Delete:
      if (m_taken.empty()) {
        return false;
      }
      remove();
      return true;
    case XKB_KEY_Left: return by(-step, 0.0F);
    case XKB_KEY_Right: return by(step, 0.0F);
    case XKB_KEY_Up: return by(0.0F, -step);
    case XKB_KEY_Down: return by(0.0F, step);
    default: return false;
    }
  }

  // The document.

  void FormMaker::make(std::vector<Making> all, bool takeUp) {
    if (all.empty()) {
      return;
    }
    if (takeUp) {
      m_taken.clear();
      m_takeUp.clear();
    }
    m_working = true;
    m_host.change({.op = preview::op::FieldsMake}, makingBytes(all), [this, alive = std::weak_ptr<bool>(m_alive)](bool made) {
      if (alive.expired()) {
        return;
      }
      m_working = false;
      if (!made) {
        m_put.clear();
        m_takeUp.clear();
        m_host.toast(i18n::tr("viewer.form.failed"));
        m_host.bars();
      }
    });
  }

  void FormMaker::put(std::vector<std::pair<const Field*, RectF>> boxes) {
    std::vector<Making> all;
    for (const auto& [f, box] : boxes) {
      Making m = makingOf(*f, m_host.toFile(f->page, box));
      if (f->kind == Kind::Text && !f->has(Field::kCells)) {
        m.flags = box.y1 - box.y0 >= kLines ? m.flags | Field::kLines : m.flags & ~Field::kLines;
      }
      m.edge = Making::Edge::Open;
      all.push_back(std::move(m));
      std::erase_if(m_put, [id = f->id](const auto& p) { return p.first == id; });
      m_put.emplace_back(f->id, box);
    }
    if (!boxes.empty()) {
      redraw(boxes.front().first->page);
    }
    make(std::move(all), false);
  }

  std::uint32_t FormMaker::questionNear(std::size_t page, const RectF& box) const {
    std::uint32_t group = 0;
    float least = kNear;
    for (const Field& f : m_host.fields()) {
      if (f.kind != Kind::Radio || f.page != page || f.place() || m_taken.contains(f.id)) {
        continue;
      }
      const float away = std::hypot((f.box.x0 - box.x0) * 0.6F, f.box.y0 - box.y0) + (std::abs(f.box.y0 - box.y0) < 4.0F || std::abs(f.box.x0 - box.x0) < 4.0F ? 0.0F : kNear / 2.0F);
      if (away < least) {
        least = away;
        group = f.group;
      }
    }
    return group;
  }

  void FormMaker::add(std::size_t page, RectF box) {
    Making m{.box = m_host.toFile(page, box), .page = page, .kind = m_kind, .edge = Making::Edge::Open};
    if (m_kind == Kind::Text && box.y1 - box.y0 >= kLines) {
      m.flags = Field::kLines;
    }
    if (m_kind == Kind::Radio) {
      m.group = questionNear(page, box);
      m.group = m.group != 0 ? m.group : m_nextQuestion++;
    }
    if (m_kind == Kind::Choice) {
      m.options = {i18n::tr("viewer.form.option", "number", 1), i18n::tr("viewer.form.option", "number", 2)};
    }
    std::vector<Making> all;
    all.push_back(std::move(m));
    make(std::move(all), true);
    m_takeUp = {{page, box}};
  }

  void FormMaker::change(const std::function<void(Making&)>& how) {
    std::vector<Making> all;
    std::vector<std::pair<std::size_t, RectF>> boxes;
    for (const Field* f : taken()) {
      Making m = makingOf(*f, m_host.toFile(f->page, boxOf(*f)));
      m.edge = Making::Edge::Open;
      how(m);
      all.push_back(std::move(m));
      boxes.emplace_back(f->page, boxOf(*f));
    }
    make(std::move(all), false);
  }

  void FormMaker::toKind(Kind kind) {
    m_kind = kind;
    if (m_taken.empty()) {
      m_host.bars();
      return;
    }
    // Several at once are the answers to one question.
    const std::vector<const Field*> all = taken();
    std::uint32_t group = 0;
    if (kind == Kind::Radio && !all.empty()) {
      group = all.size() == 1 ? questionNear(all.front()->page, all.front()->box) : 0;
      group = group != 0 ? group : m_nextQuestion++;
    }
    const auto small = [](Kind k) { return k == Kind::Check || k == Kind::Radio; };
    std::vector<Making> making;
    for (const Field* f : all) {
      RectF box = boxOf(*f);
      if (small(kind) != small(f->kind)) {
        // A box to tick is a small square, words want room.
        const Look& look = lookOf(kind);
        const float middle = (box.y0 + box.y1) / 2.0F;
        box = {box.x0, middle - look.height / 2.0F, std::min(box.x0 + look.width, m_host.size(f->page).first), middle + look.height / 2.0F};
      }
      Making m = makingOf(*f, m_host.toFile(f->page, box));
      m.edge = Making::Edge::Open;
      if (shownAs(m.kind) == kind && kind != Kind::Radio) {
        continue;
      }
      m.kind = kind;
      m.flags &= Field::kRequired;
      m.longest = 0;
      m.group = group;
      if (kind == Kind::Text && m.box.y1 - m.box.y0 >= kLines) {
        m.flags |= Field::kLines;
      }
      if (kind == Kind::Choice && m.options.empty()) {
        m.options = {i18n::tr("viewer.form.option", "number", 1), i18n::tr("viewer.form.option", "number", 2)};
      }
      making.push_back(std::move(m));
    }
    make(std::move(making), false);
  }

  void FormMaker::remove() {
    std::vector<std::uint8_t> body;
    for (const std::uint32_t id : m_taken) {
      for (int i = 0; i < 4; ++i) {
        body.push_back(static_cast<std::uint8_t>(id >> (8 * i)));
      }
    }
    m_nameOf = 0;
    m_taken.clear();
    m_host.change({.op = preview::op::FieldsDrop}, std::move(body), [](bool) {});
    m_host.bars();
  }

  void FormMaker::rename() {
    const Field* f = m_name != nullptr && m_nameOf != 0 ? byId(m_nameOf) : nullptr;
    if (f == nullptr || m_name->value() == f->label) {
      return;
    }
    Making m = makingOf(*f, m_host.toFile(f->page, boxOf(*f)));
    m.edge = Making::Edge::Open;
    m.label = m_name->value();
    m_nameOf = 0; // once
    std::vector<Making> all;
    all.push_back(std::move(m));
    make(std::move(all), false);
  }

  // The boxes on the page.

  void FormMaker::build(Node& layer, std::size_t page) const {
    const float s = m_host.window->uiScale();
    const float zoom = m_host.zoom();
    const auto add = [&](const RectF& r, bool taken, bool round) {
      const float w = (r.x1 - r.x0) * zoom;
      const float h = (r.y1 - r.y0) * zoom;
      const float radius = round ? std::min(w, h) / 2.0F : std::min(3.0F * s, h / 2.0F);
      const auto put = [&](std::unique_ptr<Box> box, float grow) {
        box->setParticipatesInLayout(false);
        box->setPosition(r.x0 * zoom - grow, r.y0 * zoom - grow);
        layer.addChild(std::move(box));
      };
      put(ui::box({.fill = colorSpecFromRole(ColorRole::Accent), .radius = radius, .width = w, .height = h, .opacity = taken ? 0.20F : 0.12F}), 0.0F);
      const float line = (taken ? 2.0F : 1.0F) * s;
      const float grow = taken ? line : 0.0F;
      put(ui::box({.border = colorSpecFromRole(ColorRole::Accent, taken ? 1.0F : 0.45F), .borderWidth = line, .radius = radius + grow, .width = w + 2.0F * grow,
                   .height = h + 2.0F * grow}), grow);
    };
    const Field* one = only();
    for (const Field& f : m_host.fields()) {
      if (f.page == page && !f.place() && f.kind != Kind::Button) {
        add(boxOf(f), m_taken.contains(f.id), f.kind == Kind::Radio);
      }
    }
    if (one != nullptr && one->page == page) {
      // Where a hand sizes it.
      const RectF b = boxOf(*one);
      const float side = 8.0F * s;
      for (const auto& [x, y] : {std::pair{b.x0, b.y0}, std::pair{b.x1, b.y0}, std::pair{b.x0, b.y1}, std::pair{b.x1, b.y1}}) {
        auto dot = ui::box({.fill = fixedColorSpec(rgbHex(0xFFFFFF)), .border = colorSpecFromRole(ColorRole::Accent), .borderWidth = 1.5F * s,
                            .radius = side / 2.0F, .width = side, .height = side});
        dot->setParticipatesInLayout(false);
        dot->setPosition(x * zoom - side / 2.0F, y * zoom - side / 2.0F);
        layer.addChild(std::move(dot));
      }
    }
    if (m_drag && m_drag->moved && m_drag->page == page && m_drag->what == Drag::What::New) {
      add(drawn(), true, m_kind == Kind::Radio);
    } else if (m_drag && m_drag->moved && m_drag->page == page && m_drag->what == Drag::What::Take) {
      const RectF r = between(m_drag->from, m_drag->to);
      auto frame = ui::box({.border = colorSpecFromRole(ColorRole::Label2), .borderWidth = 1.0F * s, .radius = 2.0F * s, .width = (r.x1 - r.x0) * zoom,
                            .height = (r.y1 - r.y0) * zoom});
      frame->setParticipatesInLayout(false);
      frame->setPosition(r.x0 * zoom, r.y0 * zoom);
      layer.addChild(std::move(frame));
    }
  }

  // The bar.

  void FormMaker::forgetBar() {
    m_name = nullptr;
    m_nameOf = 0;
    m_optionsButton = nullptr;
  }

  void FormMaker::addTools(Flex& bar, bool wide) {
    forgetBar();
    const float s = m_host.window->uiScale();
    const float side = Tokens::sizeControlM * s;
    const std::vector<const Field*> all = taken();
    std::vector<ui::SegmentedOption> options;
    const Kind now = all.empty() ? m_kind : shownAs(all.front()->kind);
    std::size_t selected = 0;
    for (std::size_t i = 0; i < kLooks.size(); ++i) {
      options.push_back({.glyph = kLooks[i].glyph, .tooltip = i18n::tr(kLooks[i].name)});
      selected = kLooks[i].kind == now ? i : selected;
    }
    bar.addChild(ui::segmented({.options = std::move(options), .selectedIndex = selected, .scale = s, .compact = true,
                                .onChange = [this](std::size_t i) { toKind(kLooks[i].kind); }}));
    // As wide with a box in hand as without, so that no tool moves away under the pointer.
    const float gap = Tokens::spaceP4 * s;
    const float nameWide = (wide ? 180.0F : 88.0F) * s;
    const float middle = nameWide + 3.0F * (side + gap);
    const bool withOptions = all.size() == 1 && shownAs(all.front()->kind) == Kind::Choice;
    const auto says = [&](const std::string& text, float width) {
      auto label = ui::label({.text = text, .fontSize = Style::fontSizeBody * s, .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1});
      label->setMaxWidth(width - 2.0F * Tokens::spaceP8 * s);
      bar.addChild(ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP8 * s, .width = width}, std::move(label)));
    };
    const auto tool = [&](const char* glyph, const char* tip, bool on, std::function<void()> run) {
      bar.addChild(ui::button({.glyph = std::string(glyph), .glyphSize = Tokens::sizeSymbol * s, .selected = on, .variant = ButtonVariant::Ghost,
                               .tooltip = i18n::tr(tip), .radius = side / 2.0F, .width = side, .height = side, .onClick = std::move(run)}));
    };
    if (all.empty()) {
      const auto count = static_cast<std::size_t>(std::ranges::count_if(m_host.fields(), [this](const Field& f) { return byId(f.id) != nullptr; }));
      const std::string text = m_looking || (m_working && count == 0) ? i18n::tr("viewer.form.looking")
          : count == 0 ? i18n::tr("viewer.form.draw")
                       : i18n::tr(count == 1 ? "viewer.form.box" : "viewer.form.boxes", "count", count);
      says(text, middle);
    } else {
      if (all.size() == 1) {
        auto name = ui::input({.value = all.front()->label, .placeholder = i18n::tr("viewer.form.name"), .fontSize = Style::fontSizeBody * s,
                               .controlHeight = side, .horizontalPadding = Tokens::spaceP12 * s, .width = nameWide + (withOptions ? 0.0F : side + gap),
                               .onSubmit = [this](const std::string&) {
                                 rename();
                                 m_host.window->input().setFocus(nullptr);
                               },
                               .onKeyEvent = [this](std::uint32_t sym, std::uint32_t) {
                                 if (sym != XKB_KEY_Escape) {
                                   return false;
                                 }
                                 if (const Field* f = only(); f != nullptr && m_name != nullptr) {
                                   m_name->setValue(f->label);
                                 }
                                 m_host.window->input().setFocus(nullptr);
                                 return true;
                               },
                               .onFocusLoss = [this] { rename(); }});
        name->setFrameRadius(side / 2.0F);
        m_name = name.get();
        m_nameOf = all.front()->id;
        bar.addChild(std::move(name));
      } else {
        says(i18n::tr("viewer.form.taken", "count", all.size()), nameWide + side + gap);
      }
      if (withOptions) {
        bar.addChild(ui::button({.out = &m_optionsButton, .glyph = std::string("list-details"), .glyphSize = Tokens::sizeSymbol * s,
                                 .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("viewer.form.options"), .radius = side / 2.0F, .width = side, .height = side,
                                 .onClick = [this] { openOptions(); }}));
      }
      const bool must = std::ranges::all_of(all, [](const Field* f) { return f->has(Field::kRequired); });
      tool("asterisk", "viewer.form.required", must, [this, must] {
        change([must](Making& m) { m.flags = must ? m.flags & ~Field::kRequired : m.flags | Field::kRequired; });
      });
      tool("trash", "viewer.form.remove", false, [this] { remove(); });
    }
    bar.addChild(ui::button({.text = i18n::tr("viewer.form.done"), .variant = ButtonVariant::Primary, .radius = side / 2.0F, .height = side,
                             .onClick = [this] { DeferredCall::callLater([done = m_host.done] { done(); }); }}));
  }

  namespace {
    constexpr float kOptionsWidth = 280.0F;
    constexpr float kOptionsList = 128.0F;
    float optionsHeight() { return 2.0F * Tokens::spaceP16 + Tokens::typeBody.line + kOptionsList + Tokens::sizeControlM + 2.0F * Tokens::spaceP12; }
  } // namespace

  void FormMaker::openOptions() {
    const Field* f = only();
    if (f == nullptr || m_optionsButton == nullptr) {
      return;
    }
    m_optionsOf = f->id;
    m_several = f->has(Field::kMany);
    m_options.clear();
    for (const std::string& o : f->options) {
      m_options += (m_options.empty() ? "" : "\n") + o;
    }
    m_host.window->openPopover(m_optionsButton, kOptionsWidth, optionsHeight(), [this](float s) { return buildOptions(s); }, AppPopover::Side::Above,
                               [this, alive = std::weak_ptr<bool>(m_alive)](bool shown) {
                                 if (!shown && !alive.expired()) {
                                   DeferredCall::callLaterIfAlive(m_alive, [this] { closeOptions(); });
                                 }
                               });
  }

  std::unique_ptr<Node> FormMaker::buildOptions(float s) {
    auto panel = ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP12 * s, .padding = Tokens::spaceP16 * s, .fillWidth = true, .fillHeight = true});
    panel->addChild(ui::label({.text = i18n::tr("viewer.form.options-about"), .fontSize = Tokens::typeBody.size * s,
                               .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1}));
    const float width = (kOptionsWidth - 2.0F * Tokens::spaceP16) * s;
    auto list = ui::input({.value = m_options, .fontSize = Tokens::typeBody.size * s, .controlHeight = kOptionsList * s, .width = width,
                           .onChange = [this](const std::string& text) { m_options = text; }});
    list->setLines(Input::Lines::NoWrap);
    list->inputArea()->setTabFocusKey(AppPopover::kFocusKey);
    list->setFrameRadius(Style::scaledRadius(Tokens::radiusR8, s));
    list->setSize(width, kOptionsList * s);
    panel->addChild(std::move(list));
    auto several = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::SpaceBetween, .width = width, .height = Tokens::sizeControlM * s});
    several->addChild(ui::label({.text = i18n::tr("viewer.form.several"), .fontSize = Tokens::typeBody.size * s, .color = colorSpecFromRole(ColorRole::Label1),
                                 .maxLines = 1}));
    several->addChild(ui::toggle({.checkedImmediate = m_several, .scale = s, .onChange = [this](bool on) { m_several = on; }}));
    panel->addChild(std::move(several));
    return panel;
  }

  void FormMaker::closeOptions() {
    const Field* f = byId(std::exchange(m_optionsOf, 0));
    if (f == nullptr) {
      return;
    }
    const std::vector<std::string> options = linesOf(m_options);
    if (options.empty() || (options == f->options && m_several == f->has(Field::kMany))) {
      return;
    }
    Making m = makingOf(*f, m_host.toFile(f->page, boxOf(*f)));
    m.edge = Making::Edge::Open;
    m.options = options;
    m.kind = m_several ? Kind::List : Kind::Choice;
    m.flags = m_several ? (m.flags & Field::kRequired) | Field::kMany : m.flags & ~Field::kMany;
    std::vector<Making> all;
    all.push_back(std::move(m));
    make(std::move(all), false);
  }

} // namespace viewer
