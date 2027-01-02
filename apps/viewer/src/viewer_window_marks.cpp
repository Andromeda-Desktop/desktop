#include "viewer_window.h"

#include "app/app_window.h"
#include "app/state_store.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "notes_view.h"
#include "seal_keys.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/flex.h"
#include "ui/controls/scroll_view.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <numbers>

// Marks on words, shapes, and what people say about them.
namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
    // Menu ids past the menus' own rows.
    constexpr std::int32_t kMarkEntries = 200; // a colour for the mark
    constexpr std::int32_t kRemoveMark = 300;
    constexpr std::int32_t kComment = 301;
    constexpr std::int32_t kDone = 302;
    constexpr float kHandle = 10.0F;    // logical px: the side of a shape's handle
    constexpr float kGrab = 9.0F;       // and how far from its middle a press takes it
    constexpr float kLeastShape = 4.0F; // points: a shorter drag is a press

    bool level(std::uint32_t kind) { return kind == preview::kAnnotArrow || kind == preview::kAnnotLine; }

    std::unique_ptr<Box> stick(float ax, float ay, float bx, float by, float pen, std::uint32_t rgb) {
      const float length = std::hypot(bx - ax, by - ay) + pen; // round ends reach past the points
      auto line = ui::box({.fill = fixedColorSpec(rgbHex(rgb)), .radius = pen / 2.0F, .width = length, .height = pen});
      line->setParticipatesInLayout(false);
      line->setPosition((ax + bx - length) / 2.0F, (ay + by - pen) / 2.0F);
      line->setRotation(std::atan2(by - ay, bx - ax));
      return line;
    }

    // A shape as the engine draws it (Drawn in andromeda-preview/pdf/src/marks.rs), in px.
    void drawShape(Node& layer, std::uint32_t kind, const RectF& e, float pen, float zoom, std::uint32_t rgb) {
      const float wide = pen * zoom;
      const float x0 = e.x0 * zoom;
      const float y0 = e.y0 * zoom;
      const float x1 = e.x1 * zoom;
      const float y1 = e.y1 * zoom;
      if (kind == preview::kAnnotSquare) {
        auto box = ui::box({.border = fixedColorSpec(rgbHex(rgb)), .borderWidth = wide, .width = std::abs(x1 - x0) + wide, .height = std::abs(y1 - y0) + wide});
        box->setParticipatesInLayout(false);
        box->setPosition(std::min(x0, x1) - wide / 2.0F, std::min(y0, y1) - wide / 2.0F);
        layer.addChild(std::move(box));
        return;
      }
      if (kind == preview::kAnnotCircle) {
        constexpr int kSteps = 72;
        const auto at = [&](int i) {
          const float a = 2.0F * std::numbers::pi_v<float> * static_cast<float>(i) / kSteps;
          return std::pair{(x0 + x1 + std::abs(x1 - x0) * std::cos(a)) / 2.0F, (y0 + y1 + std::abs(y1 - y0) * std::sin(a)) / 2.0F};
        };
        for (int i = 0; i < kSteps; ++i) {
          const auto [ax, ay] = at(i);
          const auto [bx, by] = at(i + 1);
          layer.addChild(stick(ax, ay, bx, by, wide, rgb));
        }
        return;
      }
      layer.addChild(stick(x0, y0, x1, y1, wide, rgb));
      const float length = std::hypot(x1 - x0, y1 - y0);
      if (kind == preview::kAnnotArrow && length > 0.0F) {
        const float head = std::min((5.0F + 3.5F * pen) * zoom, length / 2.0F);
        const float dx = (x1 - x0) / length * head;
        const float dy = (y1 - y0) / length * head;
        for (const float side : {-0.5F, 0.5F}) {
          layer.addChild(stick(x1 - dx - dy * side, y1 - dy + dx * side, x1, y1, wide, rgb));
        }
      }
    }
  } // namespace

  std::uint32_t ViewerWindow::markKind(Tool tool) {
    switch (tool) {
    case Tool::Underline: return preview::kAnnotUnderline;
    case Tool::Strike: return preview::kAnnotStrike;
    case Tool::Note: return preview::kAnnotNote;
    case Tool::Draw: return preview::kAnnotInk;
    case Tool::Arrow: return preview::kAnnotArrow;
    case Tool::Line: return preview::kAnnotLine;
    case Tool::Square: return preview::kAnnotSquare;
    case Tool::Circle: return preview::kAnnotCircle;
    default: return preview::kAnnotHighlight;
    }
  }

  // ---- colours and the pen ----

  const HighlightColor& ViewerWindow::markColor(std::uint32_t kind) const {
    const auto colors = markColors(kind);
    const bool light = kind == preview::kAnnotHighlight;
    return namedColor(colors.empty() ? std::span<const HighlightColor>(kPenColors) : colors,
                      m_state.get<std::string>(light ? "/viewer/highlighter" : "/viewer/pen", std::string{}));
  }

  void ViewerWindow::setMarkColor(std::uint32_t kind, const HighlightColor& color) {
    m_state.set(kind == preview::kAnnotHighlight ? "/viewer/highlighter" : "/viewer/pen", std::string(color.name));
    syncHighlighters();
  }

  float ViewerWindow::penWidth() const {
    const auto wide = m_state.get<double>("/viewer/pen-width", 2.0);
    return static_cast<float>(std::clamp(wide, 0.5, 20.0));
  }

  void ViewerWindow::penMenu(Node* button) {
    static constexpr std::array kPens{std::pair{1.0F, "viewer.marks.thin"}, std::pair{2.0F, "viewer.marks.medium"}, std::pair{4.0F, "viewer.marks.thick"}};
    std::vector<ContextMenuControlEntry> entries;
    for (std::size_t i = 0; i < kPens.size(); ++i) {
      entries.push_back({.id = static_cast<std::int32_t>(i), .label = i18n::tr(kPens[i].second), .radio = true,
                         .toggleState = kPens[i].first == penWidth() ? 1 : 0});
    }
    float x = 0.0F;
    float y = 0.0F;
    Node::mapToScene(button, 0.0F, button->height(), x, y);
    m_window.openContextMenu(std::move(entries), x, y, [this, alive = std::weak_ptr<bool>(m_alive)](std::int32_t id) {
      if (alive.expired() || id < 0 || static_cast<std::size_t>(id) >= kPens.size()) {
        return;
      }
      const float pen = kPens[static_cast<std::size_t>(id)].first;
      m_state.set("/viewer/pen-width", static_cast<double>(pen));
      refreshBars();
      if (m_shapeFocus && m_shapeFocus->id != 0) { // the one in hand gets it too
        m_shapeFocus->pen = pen;
        sendShape(true);
      }
    }, AppWindow::ContextMenuOrigin::PopupButton);
  }

  // ---- marks on words ----

  void ViewerWindow::markSelection(std::uint32_t kind, std::function<void(std::size_t page, std::uint32_t id)> done) {
    if (!m_selection) {
      return;
    }
    // Words can be chosen over the end of a page: each page gets a mark of its own.
    std::map<std::size_t, std::vector<RectF>> pages;
    pages[m_selection->page] = std::move(m_selection->rects);
    for (auto& [page, part] : m_selection->more) {
      pages[page] = std::move(part.rects);
    }
    m_selection.reset();
    for (const auto& [page, boxes] : pages) {
      if (boxes.empty()) {
        continue;
      }
      std::vector<RectF> rects;
      for (const RectF& r : boxes) {
        rects.push_back(toFile(page, r));
      }
      const std::uint32_t rgb = markColor(kind).rgb;
      // The colour is there at once, in place of the selection's, until the page comes back with it.
      const std::uint64_t kept = keepInk({.page = page, .words = [boxes, rgb, kind, turns = m_model.turns().of(page)](Node& layer, float zoom) {
        for (RectF r : boxes) {
          float opacity = 0.5F;
          if (kind != preview::kAnnotHighlight) {
            // A line along the words, which run down or up on a page that is turned to read it.
            opacity = 1.0F;
            const bool upright = turns % 2 == 1;
            const float high = upright ? r.x1 - r.x0 : r.y1 - r.y0;
            const float half = std::clamp(high * 0.06F, 0.5F, 4.0F) / 2.0F;
            const float up = high * (kind == preview::kAnnotUnderline ? 0.1F : 0.4F);
            switch (turns) {
            case 1: r.x1 = (r.x0 += up - half) + 2.0F * half; break;
            case 2: r.y1 = (r.y0 += up - half) + 2.0F * half; break;
            case 3: r.x0 = (r.x1 -= up - half) - 2.0F * half; break;
            default: r.y0 = (r.y1 -= up - half) - 2.0F * half; break;
            }
          }
          auto box = ui::box({.fill = fixedColorSpec(rgbHex(rgb)), .width = (r.x1 - r.x0) * zoom, .height = (r.y1 - r.y0) * zoom, .opacity = opacity});
          box->setParticipatesInLayout(false);
          box->setPosition(r.x0 * zoom, r.y0 * zoom);
          layer.addChild(std::move(box));
        }
      }});
      fillMarks(page);
      change({.msg = {.op = preview::op::AnnotAdd, .a = static_cast<std::uint32_t>(page), .b = kind, .c = rgb}, .body = annot::wordsBody(rects)},
             [this, kept, page, done = std::exchange(done, {})](std::uint32_t id) {
               inkTaken(kept);
               if (done) {
                 done(page, id);
               }
             }, [this, kept](std::uint32_t) { inkDropped(kept); });
    }
  }

  ContextMenuControlEntry ViewerWindow::colorRow(std::int32_t first, std::uint32_t kind, std::uint32_t current) {
    ContextMenuControlEntry row{.label = i18n::tr("viewer.marks.color")};
    const auto colors = markColors(kind);
    for (std::size_t i = 0; i < colors.size(); ++i) {
      row.dots.push_back({.id = first + static_cast<std::int32_t>(i), .color = fixedColorSpec(rgbHex(colors[i].rgb)), .selected = colors[i].rgb == current});
    }
    return row;
  }

  const HighlightColor* ViewerWindow::pickedColor(std::int32_t id, std::int32_t first, std::uint32_t kind) {
    const auto colors = markColors(kind);
    const auto at = static_cast<std::size_t>(id - first);
    return id >= first && at < colors.size() ? &colors[at] : nullptr;
  }

  void ViewerWindow::addMarkEntries(std::vector<ContextMenuControlEntry>& entries, const Mark& mark) const {
    const char* remove = "viewer.marks.remove";
    switch (mark.kind) {
    case preview::kAnnotHighlight: remove = "viewer.marks.remove-highlight"; break;
    case preview::kAnnotNote: remove = "viewer.marks.remove-note"; break;
    case preview::kAnnotInk: remove = "viewer.marks.remove-drawing"; break;
    case preview::kAnnotText: remove = "viewer.marks.remove-text"; break;
    case preview::kAnnotStamp: remove = "viewer.marks.remove-signature"; break;
    default: break;
    }
    if (!markColors(mark.kind).empty()) {
      entries.push_back(colorRow(kMarkEntries, mark.kind, mark.rgb));
    }
    entries.push_back({.id = kRemoveMark, .label = i18n::tr(remove)});
    if (mark.kind != preview::kAnnotText && mark.kind != preview::kAnnotStamp) {
      entries.push_back({.id = kComment, .label = i18n::tr("viewer.notes.comment")});
      if (const Remark* remark = m_notes ? m_notes->find(mark.id) : nullptr) {
        entries.push_back({.id = kDone, .label = i18n::tr(remark->done ? "viewer.notes.open-again" : "viewer.notes.done")});
      }
    }
  }

  bool ViewerWindow::pickMarkEntry(std::int32_t id, std::size_t page, const Mark& mark) {
    if (id == kRemoveMark) {
      removeMark(mark.id);
      return true;
    }
    if (id == kComment) {
      openRemark(page, mark.id, true);
      return true;
    }
    if (id == kDone) {
      m_notes->with(mark.id, [this](const Remark* remark) {
        if (remark != nullptr) {
          m_notes->finish(*remark, !remark->done);
        }
      });
      return true;
    }
    const HighlightColor* color = pickedColor(id, kMarkEntries, mark.kind);
    if (color == nullptr) {
      return false;
    }
    setMarkColor(mark.kind, *color);
    if (color->rgb != mark.rgb) {
      change({.msg = {.op = preview::op::AnnotColor, .b = mark.id, .c = color->rgb}});
    }
    return true;
  }

  void ViewerWindow::markMenu(std::size_t page, const Mark& mark, float x, float y) {
    if (page >= m_markLayers.size() || m_markLayers[page] == nullptr) {
      return;
    }
    std::vector<ContextMenuControlEntry> entries;
    addMarkEntries(entries, mark);
    float menuX = 0.0F;
    float menuY = 0.0F;
    Node::mapToScene(m_markLayers[page], x * m_model.zoom(), y * m_model.zoom(), menuX, menuY);
    m_window.openContextMenu(std::move(entries), menuX, menuY,
                             [this, alive = std::weak_ptr<bool>(m_alive), page, mark, generation = m_generation](std::int32_t id) {
                               if (!alive.expired() && generation == m_generation) {
                                 pickMarkEntry(id, page, mark);
                               }
                             });
  }

  // ---- shapes ----

  RectF ViewerWindow::endsFromFile(std::size_t page, const RectF& ends) const {
    const RectF a = fromFile(page, RectF{ends.x0, ends.y0, ends.x0, ends.y0});
    const RectF b = fromFile(page, RectF{ends.x1, ends.y1, ends.x1, ends.y1});
    return {a.x0, a.y0, b.x0, b.y0};
  }

  RectF ViewerWindow::endsToFile(std::size_t page, const RectF& ends) const {
    const annot::Point a = toFile(page, annot::Point{ends.x0, ends.y0});
    const annot::Point b = toFile(page, annot::Point{ends.x1, ends.y1});
    return {a.x, a.y, b.x, b.y};
  }

  void ViewerWindow::dropShape() {
    if (m_shapeFocus) {
      const std::size_t page = m_shapeFocus->page;
      m_shapeFocus.reset();
      m_shapeRequest.cancel();
      fillMarks(page);
      m_window.invalidate();
    }
  }

  void ViewerWindow::drawFocusedShape(Node& layer, std::size_t page) const {
    if (!m_shapeFocus || m_shapeFocus->page != page) {
      return;
    }
    const ShapeFocus& f = *m_shapeFocus;
    const float zoom = m_model.zoom();
    const float s = m_window.uiScale();
    if (f.id == 0 || f.moved) {
      drawShape(layer, f.kind, f.ends, f.pen, zoom, f.rgb);
    }
    if (f.id == 0) {
      return;
    }
    const float side = kHandle * s;
    const auto handle = [&](float x, float y) {
      auto dot = ui::box({.fill = colorSpecFromRole(ColorRole::Popover), .border = colorSpecFromRole(ColorRole::Accent), .borderWidth = 2.0F * s,
                          .radius = side / 2.0F, .width = side, .height = side});
      dot->setParticipatesInLayout(false);
      dot->setPosition(x * zoom - side / 2.0F, y * zoom - side / 2.0F);
      layer.addChild(std::move(dot));
    };
    handle(f.ends.x0, f.ends.y0);
    handle(f.ends.x1, f.ends.y1);
    if (!level(f.kind)) {
      handle(f.ends.x1, f.ends.y0);
      handle(f.ends.x0, f.ends.y1);
    }
  }

  void ViewerWindow::shapePress(std::size_t page, float x, float y, bool pressed) {
    using Drag = ShapeFocus::Drag;
    if (!pressed) {
      if (!m_shapeFocus || m_shapeFocus->drag == Drag::None) {
        return;
      }
      ShapeFocus& f = *m_shapeFocus;
      f.drag = Drag::None;
      if (f.id != 0) {
        if (f.moved) {
          sendShape(false);
        }
        fillMarks(f.page);
        m_window.invalidate();
        return;
      }
      if (std::hypot(f.ends.x1 - f.ends.x0, f.ends.y1 - f.ends.y0) < kLeastShape) {
        dropShape();
        return;
      }
      if (!level(f.kind)) { // a box without a height is no box
        f.ends.x1 = std::abs(f.ends.x1 - f.ends.x0) < 1.0F ? f.ends.x0 + 1.0F : f.ends.x1;
        f.ends.y1 = std::abs(f.ends.y1 - f.ends.y0) < 1.0F ? f.ends.y0 + 1.0F : f.ends.y1;
      }
      const std::uint64_t kept = keepShape(f);
      const std::size_t on = f.page;
      const auto ticket = m_shapeRequest.begin();
      change({.msg = {.op = preview::op::AnnotAdd, .a = static_cast<std::uint32_t>(on), .b = f.kind, .c = f.rgb},
              .body = annot::shapeBody(endsToFile(on, f.ends), f.pen)},
             [this, kept, ticket](std::uint32_t id) {
               inkTaken(kept);
               if (m_shapeFocus && m_shapeRequest.current(ticket)) { // it stays in hand, to be moved or taken away
                 m_shapeFocus->id = id;
                 fillMarks(m_shapeFocus->page);
                 m_window.invalidate();
               }
             },
             [this, kept, ticket](std::uint32_t) {
               inkDropped(kept);
               if (m_shapeFocus && m_shapeRequest.current(ticket)) {
                 dropShape();
               }
             });
      return;
    }
    if (m_shapeFocus && m_shapeFocus->id != 0 && m_shapeFocus->page == page) {
      ShapeFocus& f = *m_shapeFocus;
      const float reach = kGrab * m_window.uiScale() / m_model.zoom();
      const auto on = [&](float hx, float hy) { return std::hypot(x - hx, y - hy) <= reach; };
      // The end or corner that is taken becomes the second one: the other stays where it is.
      const auto take = [&](const RectF& ends) {
        f.ends = ends;
        f.drag = Drag::End;
        f.grab = {x, y};
      };
      const RectF e = f.ends;
      if (on(e.x1, e.y1)) {
        take(e);
        return;
      }
      if (on(e.x0, e.y0)) {
        if (level(f.kind)) {
          f.drag = Drag::Start;
          f.grab = {x, y};
        } else {
          take({e.x1, e.y1, e.x0, e.y0});
        }
        return;
      }
      if (!level(f.kind) && on(e.x1, e.y0)) {
        take({e.x0, e.y1, e.x1, e.y0});
        return;
      }
      if (!level(f.kind) && on(e.x0, e.y1)) {
        take({e.x1, e.y0, e.x0, e.y1});
        return;
      }
    }
    if (const Mark* mark = markAt(page, x, y); mark != nullptr && isShape(mark->kind) && mark->hasEnds()) {
      dropShape();
      m_shapeFocus = ShapeFocus{.id = mark->id, .kind = mark->kind, .page = page, .at = mark->ends, .ends = mark->ends, .rgb = mark->rgb,
                                .pen = mark->pen, .drag = Drag::Move, .grab = {x, y}};
      fillMarks(page);
      m_window.invalidate();
      return;
    }
    dropShape();
    const std::uint32_t kind = markKind(m_tool);
    m_shapeFocus = ShapeFocus{.kind = kind, .page = page, .ends = {x, y, x, y}, .rgb = markColor(kind).rgb, .pen = penWidth(), .drag = Drag::End, .grab = {x, y}};
  }

  void ViewerWindow::shapeMotion(float x, float y, bool even) {
    using Drag = ShapeFocus::Drag;
    ShapeFocus& f = *m_shapeFocus;
    if (f.id != 0 && !f.moved && std::hypot(x - f.grab.x, y - f.grab.y) * m_model.zoom() < 3.0F) {
      return; // a hand is not that steady
    }
    f.moved = f.id != 0;
    if (f.drag == Drag::End) {
      f.ends = drawnTo(f.kind, {f.ends.x0, f.ends.y0, x, y}, even);
    } else if (f.drag == Drag::Start) {
      const RectF back = drawnTo(f.kind, {f.ends.x1, f.ends.y1, x, y}, even);
      f.ends = {back.x1, back.y1, back.x0, back.y0};
    } else {
      const float dx = x - f.grab.x;
      const float dy = y - f.grab.y;
      f.ends = {f.at.x0 + dx, f.at.y0 + dy, f.at.x1 + dx, f.at.y1 + dy};
    }
    fillMarks(f.page);
    m_window.invalidate();
  }

  std::uint64_t ViewerWindow::keepShape(const ShapeFocus& f) {
    return keepInk({.page = f.page, .words = [f](Node& layer, float zoom) { drawShape(layer, f.kind, f.ends, f.pen, zoom, f.rgb); }});
  }

  void ViewerWindow::sendShape(bool pen) {
    ShapeFocus& f = *m_shapeFocus;
    f.at = f.ends;
    f.moved = false;
    const RectF ends = endsToFile(f.page, f.ends);
    std::string payload(sizeof(RectF) + (pen ? sizeof(float) : 0), '\0');
    std::memcpy(payload.data(), &ends, sizeof(ends));
    if (pen) {
      std::memcpy(payload.data() + sizeof(ends), &f.pen, sizeof(f.pen));
    }
    change({.msg = {.op = preview::op::AnnotShape, .b = f.id}, .payload = std::move(payload)});
  }

  // ---- what people say ----

  void ViewerWindow::enterNotes() {
    m_notes = std::make_unique<NotesView>(NotesView::Host{
        .window = &m_window,
        .helper = [this] { return m_helper.get(); },
        .change = [this](preview::HelperMsg msg, std::vector<std::uint8_t> body,
                         std::string name) { change({.msg = msg, .body = std::move(body), .payload = std::move(name)}); },
        .remove = [this](std::uint32_t id) { removeMark(id); },
        .show =
            [this](const Remark& remark) {
              if (remark.page < m_model.pageCount()) {
                if (wordOf(m_tool) != Word::Mark && wordOf(m_tool) != Word::Read) {
                  read();
                }
                reveal(remark.page, fromFile(remark.page, remark.area));
                openRemark(remark.page, remark.id, false);
                m_window.sidebarChosen();
              }
            },
        .told =
            [this] {
              refreshCard();
            },
        .card = [this] { refreshCard(); },
        .author =
            [this] {
              auto name = m_state.get<std::string>("/viewer/author", std::string{});
              name = name.empty() ? keys::ownName() : name;
              constexpr std::size_t kMost = 120; // bytes: it goes into a message to the helper
              if (name.size() > kMost) {
                std::size_t end = kMost;
                while (end > 0 && (static_cast<unsigned char>(name[end]) & 0xC0U) == 0x80U) {
                  --end;
                }
                name.resize(end);
              }
              return name;
            },
        .setAuthor = [this](const std::string& name) { m_state.set("/viewer/author", name); }});
  }

  void ViewerWindow::openRemark(std::size_t page, std::uint32_t id, bool focus) {
    if (!m_notes || !m_helper) {
      return;
    }
    m_notes->with(id, [this, page, id, focus](const Remark* remark) {
      if (remark == nullptr) {
        return;
      }
      const std::size_t said = remark->text.size() + remark->answers.size();
      closeComment();
      m_comment = Comment{.id = id, .page = page};
      m_notes->openCard(focus || said == 0);
      m_notes->select(id);
      kLog.info("page {}: mark {} says {} bytes, {} answers", page + 1, id, remark->text.size(), remark->answers.size());
      refreshCard();
    });
  }

  void ViewerWindow::readComment(std::size_t page, const Mark& mark) {
    if (!m_notes) {
      return;
    }
    m_notes->with(mark.id, [this, page, id = mark.id](const Remark* remark) {
      if (remark != nullptr && !(remark->text.empty() && remark->answers.empty())) { // one that says nothing stays quiet
        openRemark(page, id, false);
      }
    });
  }

  void ViewerWindow::refreshCard() {
    if (!m_comment) {
      return;
    }
    if (m_notes->find(m_comment->id) == nullptr) {
      closeComment();
      return;
    }
    if (std::exchange(m_cardDue, true)) {
      return;
    }
    DeferredCall::callLaterIfAlive(m_alive, [this] { // after the event that asked: its field may be what goes
      m_cardDue = false;
      if (!m_comment) {
        return;
      }
      const std::size_t page = m_comment->page;
      m_window.updateInPlace([&](Renderer& renderer) {
        std::unique_ptr<Node> old;
        if (m_commentCard != nullptr) {
          m_notes->forgetCard();
          old = m_commentCard->parent()->removeChild(std::exchange(m_commentCard, nullptr));
          m_window.input().forgetDetached();
        }
        if (page < m_markLayers.size() && m_markLayers[page] != nullptr) {
          Node* sheet = m_markLayers[page]->parent();
          if (auto card = buildComment(renderer, sheet->width(), sheet->height())) {
            sheet->addChild(std::move(card));
          }
        }
      });
      m_notes->focusCard();
      m_window.invalidate();
    });
  }

  std::unique_ptr<Node> ViewerWindow::buildComment(Renderer& renderer, float pageWidth, float pageHeight) {
    const Remark* remark = m_notes->find(m_comment->id);
    if (remark == nullptr) {
      return nullptr;
    }
    const float s = m_window.uiScale();
    const float zoom = m_model.zoom();
    const float w = std::min(300.0F * s, pageWidth);
    const float gap = Tokens::spaceP8 * s;
    // Inside the part of the page in view: a mark at the lower edge gets its comment above it.
    const float top = m_scroll != nullptr ? std::max(0.0F, m_scroll->scrollOffset() - m_model.pageBox(m_comment->page).y0) : 0.0F;
    const float bottom = m_scroll != nullptr
        ? std::min(pageHeight, m_scroll->scrollOffset() + m_scroll->height() - m_model.pageBox(m_comment->page).y0 - barSpace() - gap)
        : pageHeight;
    auto card = m_notes->buildCard(renderer, *remark, w, std::max(160.0F * s, (bottom - top) * 0.7F));
    card->setParticipatesInLayout(false);
    // Beside a small mark, under a wide one.
    const RectF area = fromFile(m_comment->page, remark->area);
    const bool beside = (area.x1 - area.x0) * zoom < w;
    float x = beside ? area.x1 * zoom + gap : area.x0 * zoom;
    if (beside && x + w > pageWidth) {
      x = area.x0 * zoom - gap - w;
    }
    float y = beside ? std::min(area.y0 * zoom, bottom - card->height()) : area.y1 * zoom + gap;
    if (const float above = area.y0 * zoom - gap - card->height();
        !beside && y + card->height() > bottom && (above >= top || y + card->height() > pageHeight)) {
      y = above;
    }
    card->setPosition(std::clamp(x, 0.0F, std::max(0.0F, pageWidth - w)), std::clamp(y, 0.0F, std::max(0.0F, pageHeight - card->height())));
    m_commentCard = card.get();
    return card;
  }

  void ViewerWindow::closeComment() {
    m_comment.reset();
    if (m_notes) {
      m_notes->forgetCard();
      m_notes->select(0);
    }
    if (m_commentCard != nullptr) {
      std::shared_ptr<Node> removed = m_commentCard->parent()->removeChild(std::exchange(m_commentCard, nullptr));
      m_window.input().forgetDetached();
      DeferredCall::callLater([removed] {}); // its field can be the caller
      m_window.invalidate();
    }
  }

} // namespace viewer
