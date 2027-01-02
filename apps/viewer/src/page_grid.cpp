#include "page_grid.h"

#include "app/app_loop.h"
#include "app/app_window.h"
#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/flex.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <cmath>
#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace viewer {

  namespace {
    constexpr std::uint32_t kDoubleClickMs = 400;
    constexpr float kDragFrom = 6.0F; // px a press moves before it drags
    constexpr float kTallest = 1.42F; // of a cell by its width: A4; a longer page shows whole in it
    constexpr float kMark = 20.0F;
    constexpr float kRing = 2.0F;
    const float& gapX() { return Tokens::spaceP24; }
    const float& under() { return Tokens::spaceP40; } // the number and the space to the next row
  } // namespace

  PageGrid::PageGrid(Host host) : m_host(std::move(host)), m_pictures(*m_host.loop, *m_host.window) {
    m_pictures.landed = [this](std::size_t page) {
      const auto it = m_cells.find(page);
      if (it != m_cells.end()) {
        m_host.window->updateInPlace([&](Renderer& renderer) {
          it->second.image->setExternalTexture(renderer, m_pictures.texture(renderer, page));
        });
      }
    };
  }

  PageGrid::~PageGrid() = default;

  void PageGrid::start(preview::HelperClient* helper, std::size_t count) {
    m_pictures.start(helper, count);
    m_chosen.assign(count, false);
    m_anchor = m_current = 0;
    m_offset = 0.0F;
    m_shape = 0.0F;
    m_press.reset();
    m_hovered.reset();
    m_lastPage.reset();
  }

  void PageGrid::forget() {
    m_scroll = nullptr;
    m_canvas = nullptr;
    m_line = m_band = nullptr;
    m_cells.clear();
    m_press.reset();
    m_hovered.reset();
    m_edge.reset();
    m_faded = false;
  }

  float PageGrid::shape() const {
    float most = 0.6F;
    for (std::size_t i = 0; i < m_chosen.size() && most < kTallest; ++i) {
      const PageSize size = m_host.size(i);
      most = std::max(most, size.height / std::max(1.0F, size.width));
    }
    return std::min(most, kTallest);
  }

  void PageGrid::plan() {
    const float s = m_host.window->uiScale();
    if (m_shape == 0.0F) {
      m_shape = shape();
    }
    const float w = std::min(m_cell * s, m_width);
    m_plan = GridPlan::of(m_chosen.size(), m_width, w, std::round(w * m_shape), gapX() * s, under() * s);
  }

  RectF PageGrid::sheet(std::size_t page) const {
    const PageSize size = m_host.size(page);
    const float scale = std::min(m_plan.cellWidth / std::max(1.0F, size.width), m_plan.cellHeight / std::max(1.0F, size.height));
    const float w = std::round(size.width * scale);
    const float h = std::round(size.height * scale);
    const float x = std::round((m_plan.cellWidth - w) / 2.0F);
    return {.x0 = x, .y0 = m_plan.cellHeight - h, .x1 = x + w, .y1 = m_plan.cellHeight}; // on its number
  }

  std::unique_ptr<Node> PageGrid::build(float width, float height, float below) {
    forget();
    const float s = m_host.window->uiScale();
    const float pad = Tokens::spaceP16 * s;
    m_width = width - 2.0F * pad;
    m_height = height;
    plan();
    auto scroll = ui::scrollView({.viewportPaddingH = pad, .viewportPaddingV = Tokens::spaceP8 * s});
    scroll->setSize(width, height);
    m_least = height - 2.0F * pad - below;
    auto canvas = ui::inputArea({.width = m_width, .height = std::max(m_plan.height(), m_least)});
    canvas->setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_RIGHT}));
    canvas->setOnPress([this](const InputArea::PointerData& d) { press(d); });
    canvas->setOnMotion([this](const InputArea::PointerData& d) { motion(d); });
    canvas->setOnLeave([this] { hover(std::nullopt); });
    canvas->setOnCancel([this] {
      if (!cancelDrag()) {
        m_press.reset();
      }
    });
    m_line = static_cast<Box*>(canvas->addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Accent), .radius = 1.5F * s,
                                                         .width = 3.0F * s, .height = m_plan.cellHeight, .visible = false,
                                                         .participatesInLayout = false})));
    m_line->setZIndex(2);
    m_band = static_cast<Box*>(canvas->addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Accent, 0.12F),
                                                         .border = colorSpecFromRole(ColorRole::Accent), .borderWidth = std::max(1.0F, 0.5F * s),
                                                         .radius = 3.0F * s, .visible = false, .participatesInLayout = false})));
    m_band->setZIndex(2);
    m_canvas = canvas.get();
    scroll->content()->addChild(std::move(canvas));
    scroll->content()->addChild(ui::node({.height = below}));
    m_scroll = scroll.get();
    scroll->requestScrollToOffset(m_offset);
    scroll->setOnScrollChanged([this](float offset) {
      m_offset = offset;
      syncSoon();
    });
    syncSoon();
    return scroll;
  }

  void PageGrid::syncSoon() {
    if (!std::exchange(m_syncDue, true)) {
      DeferredCall::callLaterIfAlive(m_alive, [this] {
        m_syncDue = false;
        sync();
      });
    }
  }

  void PageGrid::sync() {
    if (m_canvas == nullptr) {
      return;
    }
    if (const auto page = std::exchange(m_reveal, std::nullopt); page && *page < count()) {
      const float top = m_plan.y(*page);
      const float bottom = top + m_plan.rowHeight;
      const float room = m_height - 2.0F * Tokens::spaceP8 * m_host.window->uiScale() - Tokens::spaceP64 * m_host.window->uiScale();
      if (top < m_scroll->scrollOffset() || bottom > m_scroll->scrollOffset() + room) {
        m_scroll->glideTo(top < m_scroll->scrollOffset() ? top : bottom - room);
      }
    }
    // One view more above and below, so that a scroll meets pages that are there.
    const auto [first, last] = m_plan.rowsIn(m_offset - m_height, m_offset + 2.0F * m_height);
    const auto [inFirst, inLast] = m_plan.rowsIn(m_offset, m_offset + m_height);
    const std::size_t from = first * m_plan.columns;
    const std::size_t to = std::min((last + 1) * m_plan.columns, count());
    m_host.window->updateInPlace([&](Renderer& renderer) {
      for (auto it = m_cells.begin(); it != m_cells.end();) {
        if (it->first < from || it->first >= to) {
          (void)m_canvas->removeChild(it->second.node);
          it = m_cells.erase(it);
        } else {
          ++it;
        }
      }
      for (std::size_t i = from; i < to; ++i) {
        if (!m_cells.contains(i)) {
          m_cells.emplace(i, makeCell(renderer, i));
          dress(i);
        }
      }
    });
    std::vector<std::size_t> pages;
    for (std::size_t i = inFirst * m_plan.columns; i < std::min((inLast + 1) * m_plan.columns, count()); ++i) {
      pages.push_back(i);
    }
    for (std::size_t i = from; i < to; ++i) {
      if (i < inFirst * m_plan.columns || i >= (inLast + 1) * m_plan.columns) {
        pages.push_back(i);
      }
    }
    m_pictures.want(pages, static_cast<std::uint32_t>(std::lround(m_plan.cellWidth * m_host.window->pixelScale())));
  }

  void PageGrid::dropCells() {
    for (const auto& [page, cell] : m_cells) {
      (void)m_canvas->removeChild(cell.node);
    }
    m_cells.clear();
  }

  PageGrid::Cell PageGrid::makeCell(Renderer& renderer, std::size_t page) {
    const float s = m_host.window->uiScale();
    Cell cell;
    auto node = ui::node({.x = m_plan.x(page), .y = m_plan.y(page), .width = m_plan.cellWidth, .height = m_plan.rowHeight,
                          .participatesInLayout = false, .hitTestVisible = false});
    const auto place = [](Node& on, std::unique_ptr<Node> what, float x, float y) {
      what->setParticipatesInLayout(false);
      what->setPosition(x, y);
      return on.addChild(std::move(what));
    };
    const RectF at = sheet(page);
    const float w = at.x1 - at.x0;
    const float h = at.y1 - at.y0;
    const float ring = kRing * s;
    const float out = 2.0F * ring; // the ring stands off the page
    cell.ring = static_cast<Box*>(place(*node, ui::box({.border = colorSpecFromRole(ColorRole::Accent), .borderWidth = ring,
                                                        .radius = 5.0F * s, .width = w + 2.0F * out, .height = h + 2.0F * out}),
                                        at.x0 - out, at.y0 - out));
    place(*node, ui::box({.fill = m_host.paper ? m_host.paper() : fixedColorSpec(rgbHex(0xffffff)), .width = w, .height = h}), at.x0, at.y0);
    auto image = ui::image({.fit = ImageFit::Stretch, .width = w, .height = h});
    if (const TextureHandle texture = m_pictures.texture(renderer, page); texture.valid()) {
      image->setExternalTexture(renderer, texture);
    }
    cell.image = image.get();
    place(*node, std::move(image), at.x0, at.y0);
    // Over the picture, which reaches to the edge and would hide it.
    place(*node, ui::box({.border = colorSpecFromRole(ColorRole::Separator), .borderWidth = std::max(1.0F, 0.5F * s), .width = w, .height = h}),
          at.x0, at.y0);
    const float mark = kMark * s;
    const float in = Tokens::spaceP4 * s;
    cell.offer = static_cast<Box*>(place(*node, ui::box({.fill = fixedColorSpec(rgba(1.0F, 1.0F, 1.0F, 0.85F)),
                                                         .border = fixedColorSpec(rgbHex(0x8a8a94)), .borderWidth = 1.5F * s,
                                                         .radius = mark / 2.0F, .width = mark, .height = mark, .visible = false}),
                                         at.x1 - mark - in, at.y0 + in));
    auto tick = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .fill = colorSpecFromRole(ColorRole::Accent),
                         .radius = mark / 2.0F, .width = mark, .height = mark},
                        ui::glyph({.glyph = "check", .glyphSize = Tokens::sizeSymbolInline * s, .color = colorSpecFromRole(ColorRole::OnAccent)}));
    tick->layout(renderer);
    cell.mark = place(*node, std::move(tick), at.x1 - mark - in, at.y0 + in);
    auto number = ui::label({.text = std::to_string(page + 1), .fontSize = Tokens::typeFootnote.size * s,
                             .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1});
    number->layout(renderer);
    cell.number = number.get();
    const float numberX = std::round((m_plan.cellWidth - number->width()) / 2.0F);
    place(*node, std::move(number), numberX, m_plan.cellHeight + Tokens::spaceP8 * s);
    cell.node = m_canvas->addChild(std::move(node));
    return cell;
  }

  void PageGrid::dress(std::size_t page) {
    const auto it = m_cells.find(page);
    if (it == m_cells.end()) {
      return;
    }
    const Cell& cell = it->second;
    const bool on = m_chosen[page];
    cell.ring->setVisible(on);
    cell.mark->setVisible(on);
    cell.offer->setVisible(!on && m_hovered == page && !m_faded);
    cell.number->setColor(colorSpecFromRole(on ? ColorRole::Label1 : ColorRole::Label2));
    cell.node->setOpacity(on && m_faded ? 0.35F : 1.0F);
  }

  void PageGrid::dressAll() {
    for (const auto& [page, cell] : m_cells) {
      dress(page);
    }
    m_host.window->invalidate();
  }

  std::vector<std::size_t> PageGrid::chosen() const {
    std::vector<std::size_t> out;
    for (std::size_t i = 0; i < m_chosen.size(); ++i) {
      if (m_chosen[i]) {
        out.push_back(i);
      }
    }
    return out;
  }

  std::size_t PageGrid::chosenCount() const { return static_cast<std::size_t>(std::ranges::count(m_chosen, true)); }

  void PageGrid::setAll(bool on) { m_chosen.assign(m_chosen.size(), on); }

  void PageGrid::told() {
    dressAll();
    if (m_host.chosen) {
      m_host.chosen();
    }
  }

  void PageGrid::choose(const std::vector<std::size_t>& pages) {
    setAll(false);
    for (const std::size_t page : pages) {
      if (page < m_chosen.size()) {
        m_chosen[page] = true;
      }
    }
    if (!pages.empty()) {
      m_anchor = m_current = std::min(pages.front(), m_chosen.empty() ? 0 : m_chosen.size() - 1);
    }
    told();
  }

  void PageGrid::chooseAll() {
    setAll(true);
    told();
  }

  void PageGrid::range(std::size_t from, std::size_t to) {
    setAll(false);
    for (std::size_t i = std::min(from, to); i <= std::max(from, to) && i < m_chosen.size(); ++i) {
      m_chosen[i] = true;
    }
  }

  bool PageGrid::onMark(std::size_t page, float x, float y) const {
    const float s = m_host.window->uiScale();
    const RectF at = sheet(page);
    const float reach = (kMark + 2.0F * Tokens::spaceP4) * s;
    x -= m_plan.x(page);
    y -= m_plan.y(page);
    return x >= at.x1 - reach && x <= at.x1 && y >= at.y0 && y <= at.y0 + reach;
  }

  void PageGrid::hover(std::optional<std::size_t> page) {
    if (page == m_hovered) {
      return;
    }
    const auto old = std::exchange(m_hovered, page);
    for (const auto& p : {old, page}) {
      if (p && *p < m_chosen.size()) {
        dress(*p);
      }
    }
    m_host.window->invalidate();
  }

  void PageGrid::press(const InputArea::PointerData& d) {
    const auto page = m_plan.pageAt(d.localX, d.localY);
    if (d.button == BTN_RIGHT) {
      if (d.pressed && page) {
        if (!m_chosen[*page]) {
          choose({*page});
        }
        m_current = *page;
        if (m_host.menu) {
          m_host.menu(d.sceneX, d.sceneY);
        }
      }
      return;
    }
    if (d.pressed) {
      const std::uint32_t mods = m_host.loop->wayland().keyboardModifiers();
      m_press = Press{.page = page, .x = d.localX, .y = d.localY, .sceneX = d.sceneX, .sceneY = d.sceneY, .before = m_chosen};
      const bool twice = page && m_lastPage == page && d.time - m_lastTime < kDoubleClickMs && !onMark(*page, d.localX, d.localY);
      m_lastPage = page;
      m_lastTime = d.time;
      if (!page) {
        if ((mods & (KeyMod::Ctrl | KeyMod::Shift)) == 0U) {
          setAll(false);
          m_press->before = m_chosen;
          told();
        }
        return;
      }
      m_current = *page;
      if (twice) {
        m_press.reset();
        m_lastPage.reset();
        m_host.open(*page);
        return;
      }
      if ((mods & KeyMod::Shift) != 0U) {
        range(m_anchor, *page);
      } else if ((mods & KeyMod::Ctrl) != 0U || onMark(*page, d.localX, d.localY)) {
        m_chosen[*page] = !m_chosen[*page];
        m_anchor = *page;
        m_lastPage.reset();
      } else {
        m_anchor = *page;
        if (m_chosen[*page]) {
          m_press->only = true; // a drag from here takes them all
          return;
        }
        range(*page, *page);
      }
      told();
      return;
    }
    if (!m_press) {
      return;
    }
    const Press was = *std::exchange(m_press, std::nullopt);
    if (m_band != nullptr) {
      m_band->setVisible(false);
    }
    if (was.moves && was.page) {
      m_host.drag(Drag::Drop, d.sceneX, d.sceneY);
    } else if (was.only && !was.moves) {
      choose({*was.page});
    }
    m_edge.reset();
  }

  void PageGrid::motion(const InputArea::PointerData& d) {
    if (!m_press) {
      hover(m_plan.pageAt(d.localX, d.localY));
      return;
    }
    Press& p = *m_press;
    if (!p.moves) {
      const float s = m_host.window->uiScale();
      if (std::hypot(d.sceneX - p.sceneX, d.sceneY - p.sceneY) < kDragFrom * s || (p.page && !m_chosen[*p.page])) {
        return;
      }
      p.moves = true;
      if (p.page) {
        m_host.drag(Drag::Begin, d.sceneX, d.sceneY);
      }
    }
    if (p.page) {
      m_host.drag(Drag::Move, d.sceneX, d.sceneY);
      return;
    }
    // A band from an empty place takes the pages it touches.
    m_scroll->dragHover(m_edge, d.sceneX, d.sceneY);
    const float x0 = std::min(p.x, d.localX);
    const float x1 = std::max(p.x, d.localX);
    const float y0 = std::min(p.y, d.localY);
    const float y1 = std::max(p.y, d.localY);
    m_band->setPosition(x0, y0);
    m_band->setSize(x1 - x0, y1 - y0);
    m_band->setVisible(true);
    std::vector<bool> now = p.before;
    for (std::size_t i = 0; i < now.size(); ++i) {
      const float x = m_plan.x(i);
      const float y = m_plan.y(i);
      if (x < x1 && x + m_plan.cellWidth > x0 && y < y1 && y + m_plan.cellHeight > y0) {
        now[i] = true;
      }
    }
    if (now != m_chosen) {
      m_chosen = std::move(now);
      told();
    }
    m_host.window->invalidate();
  }

  bool PageGrid::onKey(const KeyboardEvent& event) {
    if (count() == 0) {
      return false;
    }
    const std::size_t last = count() - 1;
    const std::size_t row = m_plan.columns;
    std::size_t to = std::min(m_current, last);
    const bool none = chosenCount() == 0;
    if (event.sym == XKB_KEY_Escape && cancelDrag()) {
      return true;
    }
    switch (event.sym) {
    case XKB_KEY_Left:
      to = none || to == 0 ? to : to - 1;
      break;
    case XKB_KEY_Right:
      to = none ? to : std::min(to + 1, last);
      break;
    case XKB_KEY_Up:
      to = none || to < row ? to : to - row;
      break;
    case XKB_KEY_Down:
      to = none ? to : std::min(to + row, last);
      break;
    case XKB_KEY_Page_Up:
    case XKB_KEY_Page_Down: {
      const std::size_t by = row * std::max<std::size_t>(1, static_cast<std::size_t>(m_height / std::max(1.0F, m_plan.rowHeight)));
      to = event.sym == XKB_KEY_Page_Down ? std::min(to + by, last) : to < by ? to % row : to - by;
      break;
    }
    case XKB_KEY_Home:
      to = 0;
      break;
    case XKB_KEY_End:
      to = last;
      break;
    case XKB_KEY_space:
      m_chosen[to] = !m_chosen[to];
      m_current = m_anchor = to;
      told();
      return true;
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
      m_host.open(to);
      return true;
    case XKB_KEY_Escape:
      if (none) {
        return false;
      }
      choose({});
      return true;
    default:
      return false;
    }
    if ((event.modifiers & (KeyMod::Ctrl | KeyMod::Alt)) != 0U) {
      return false;
    }
    m_current = to;
    if ((event.modifiers & KeyMod::Shift) != 0U) {
      range(m_anchor, to);
    } else {
      m_anchor = to;
      range(to, to);
    }
    told();
    reveal(to);
    return true;
  }

  bool PageGrid::cancelDrag() {
    if (!m_press || !m_press->moves) {
      return false;
    }
    const Press was = *std::exchange(m_press, std::nullopt);
    if (m_band != nullptr) {
      m_band->setVisible(false);
    }
    m_edge.reset();
    if (was.page) {
      m_host.drag(Drag::Cancel, 0.0F, 0.0F);
    } else {
      m_chosen = was.before;
      told();
    }
    return true;
  }

  void PageGrid::reveal(std::size_t page) {
    m_reveal = page;
    syncSoon();
  }

  void PageGrid::setCell(float width) {
    if (width == m_cell) {
      return;
    }
    m_cell = width;
    if (m_canvas == nullptr) {
      return;
    }
    // The page in the middle of the view stays there.
    const std::size_t row = static_cast<std::size_t>((m_offset + m_height / 2.0F) / std::max(1.0F, m_plan.rowHeight));
    const std::size_t page = std::min(row * m_plan.columns, count() == 0 ? 0 : count() - 1);
    dropCells();
    plan();
    m_canvas->setSize(m_width, std::max(m_plan.height(), m_least));
    m_line->setSize(m_line->width(), m_plan.cellHeight);
    m_offset = std::max(0.0F, m_plan.y(page) + m_plan.rowHeight / 2.0F - m_height / 2.0F);
    m_scroll->requestScrollToOffset(m_offset);
    m_host.window->invalidate();
    syncSoon();
  }

  void PageGrid::moved(const std::vector<std::uint32_t>& was, const std::vector<std::size_t>& redraw,
                       const std::vector<std::size_t>& resized) {
    if (!was.empty()) {
      std::vector<bool> chosen(was.size(), false);
      for (std::size_t i = 0; i < was.size(); ++i) {
        chosen[i] = was[i] < m_chosen.size() && m_chosen[was[i]];
      }
      const auto now = std::ranges::find(was, static_cast<std::uint32_t>(m_current));
      m_current = now != was.end() ? static_cast<std::size_t>(now - was.begin()) : std::min(m_current, was.size() - 1);
      m_anchor = m_current;
      m_chosen = std::move(chosen);
      m_pictures.moved(was);
      std::ranges::for_each(resized, [this](std::size_t page) { m_pictures.forget(page); });
      m_shape = 0.0F;
      m_press.reset();
      m_hovered.reset();
    }
    for (const std::size_t page : redraw) {
      m_pictures.stale(page);
    }
    if (m_canvas == nullptr) {
      return;
    }
    if (!was.empty()) {
      dropCells();
      plan();
      m_canvas->setSize(m_width, std::max(m_plan.height(), m_least));
      m_line->setSize(m_line->width(), m_plan.cellHeight);
      m_host.window->invalidate();
    }
    syncSoon();
  }

  std::optional<std::size_t> PageGrid::aim(float sceneX, float sceneY) {
    float x = 0.0F;
    float y = 0.0F;
    if (m_scroll == nullptr || !Node::mapFromScene(m_scroll, sceneX, sceneY, x, y) || x < 0.0F || y < 0.0F || x > m_scroll->width() ||
        y > m_scroll->height()) {
      endAim();
      return std::nullopt;
    }
    m_scroll->dragHover(m_edge, sceneX, sceneY);
    Node::mapFromScene(m_canvas, sceneX, sceneY, x, y);
    const std::size_t gap = m_plan.gapAt(x, y);
    // At the end of a row the line stands there and not before the first page of the next one.
    const auto row = static_cast<std::size_t>(std::max(0.0F, y) / m_plan.rowHeight);
    const bool after = gap > 0 && (gap == m_plan.count || (gap % m_plan.columns == 0 && gap / m_plan.columns > row));
    const std::size_t beside = after ? gap - 1 : gap;
    const float half = (m_plan.gapX + m_line->width()) / 2.0F;
    m_line->setPosition(m_plan.count == 0 ? 0.0F : m_plan.x(beside) + (after ? m_plan.cellWidth + half - m_line->width() : -half), m_plan.y(beside));
    m_line->setVisible(true);
    m_host.window->invalidate();
    return gap;
  }

  void PageGrid::endAim() {
    m_edge.reset();
    if (m_line != nullptr && m_line->visible()) {
      m_line->setVisible(false);
      m_host.window->invalidate();
    }
  }

  void PageGrid::fade(bool chosen) {
    if (std::exchange(m_faded, chosen) != chosen) {
      dressAll();
    }
  }

  std::unique_ptr<Node> PageGrid::ghost(Renderer& renderer) {
    const float s = m_host.window->uiScale();
    const std::vector<std::size_t> pages = chosen();
    const std::size_t top = m_press && m_press->page && m_chosen[*m_press->page] ? *m_press->page : pages.empty() ? 0 : pages.front();
    const RectF at = sheet(top);
    const float scale = std::min(1.0F, 120.0F * s / std::max(at.x1 - at.x0, 1.0F));
    const float w = (at.x1 - at.x0) * scale;
    const float h = (at.y1 - at.y0) * scale;
    auto root = ui::node({.width = w, .height = h, .opacity = 0.95F, .participatesInLayout = false, .hitTestVisible = false});
    const auto paper = [&](float x, float y) {
      auto box = ui::box({.fill = fixedColorSpec(rgbHex(0xffffff)), .border = colorSpecFromRole(ColorRole::Separator), .borderWidth = std::max(1.0F, 0.5F * s),
                          .width = w, .height = h, .participatesInLayout = false});
      box->setPosition(x, y);
      return root->addChild(std::move(box));
    };
    auto shadow = ui::box({.fill = colorSpecFromRole(ColorRole::Shadow, isResolvedLightTheme() ? Tokens::elevationE3.keyLight : Tokens::elevationE3.keyDark),
                           .participatesInLayout = false});
    shadow->setShadow(Tokens::elevationE3.keyBlur * s, Tokens::elevationE3.keyY * s);
    shadow->setFrameSize(w, h);
    shadow->setPosition(0.0F, Tokens::elevationE3.keyY * s);
    root->addChild(std::move(shadow));
    if (pages.size() > 1) {
      paper(Tokens::spaceP4 * s, Tokens::spaceP4 * s);
    }
    paper(0.0F, 0.0F);
    auto image = ui::image({.fit = ImageFit::Stretch, .width = w, .height = h, .participatesInLayout = false});
    if (const TextureHandle texture = m_pictures.texture(renderer, top); texture.valid()) {
      image->setExternalTexture(renderer, texture);
    }
    root->addChild(std::move(image));
    if (pages.size() > 1) {
      const float high = Tokens::sizeControlS * s;
      auto badge = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .paddingH = Tokens::spaceP8 * s,
                            .fill = colorSpecFromRole(ColorRole::Accent), .radius = high / 2.0F, .minWidth = high, .height = high},
                           ui::label({.text = std::to_string(pages.size()), .fontSize = Tokens::typeFootnote.size * s,
                                      .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::OnAccent), .maxLines = 1}));
      badge->setParticipatesInLayout(false);
      badge->layout(renderer);
      badge->setPosition(w - badge->width() / 2.0F, -high / 2.0F);
      root->addChild(std::move(badge));
    }
    return root;
  }

} // namespace viewer
