#include "queue_pane.h"

#include "core/input/key_modifiers.h"
#include "core/input/key_symbols.h"
#include "cover_art.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "render/scene/hover_tracker.h"
#include "render/scene/input_area.h"
#include "ui/builders.h"
#include "ui/controls/focus_ring.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace {
  constexpr float kArt = 36.0F;
  constexpr float kRow = 50.0F;
  constexpr float kLabel = 34.0F;
  constexpr float kHeading = 48.0F;

  void show(Node& node, bool shown) {
    node.setVisible(shown);
    node.setParticipatesInLayout(shown);
  }
} // namespace

// A song, or a heading: both kinds of line share the pooled node.
class QueuePane::Row final : public Node, public HoverTracker {
public:
  explicit Row(QueuePane& pane) : m_pane(pane) {
    const float s = pane.m_scale;
    m_heading = static_cast<Label*>(addChild(ui::label({.fontSize = Tokens::typeFootnote.size * s, .fontWeight = FontWeight::SemiBold,
                                                        .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1,
                                                        .ellipsize = TextEllipsize::End})));
    auto body = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s, .paddingH = Tokens::spaceP8 * s});
    m_body = body.get();
    m_body->setRadius(Style::scaledRadius(Tokens::radiusR8 + Tokens::spaceP2, s));
    m_art = static_cast<CoverArt*>(m_body->addChild(std::make_unique<CoverArt>(s)));
    auto texts = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP2 * s, .flexGrow = 1.0F});
    texts->addChild(ui::label({.out = &m_title, .fontSize = Tokens::typeBody.size * s, .color = colorSpecFromRole(ColorRole::Label1),
                               .maxLines = 1, .ellipsize = TextEllipsize::End}));
    texts->addChild(ui::label({.out = &m_artist, .fontSize = Tokens::typeFootnote.size * s, .color = colorSpecFromRole(ColorRole::Label2),
                               .maxLines = 1, .ellipsize = TextEllipsize::End}));
    m_body->addChild(std::move(texts));
    const float side = Tokens::sizeControlS * s;
    const auto button = [&](Button** out, const char* glyph, const char* tip) {
      m_body->addChild(ui::button({.out = out, .glyph = std::string(glyph), .glyphSize = Tokens::sizeSymbolInline * s,
                                   .variant = ButtonVariant::Ghost, .tooltip = i18n::tr(tip), .padding = 0.0F, .radius = side / 2.0F,
                                   .width = side, .height = side}));
      (*out)->setTabStop(false); // Delete, and Alt+Up and Alt+Down on the row, do it for the keyboard
    };
    button(&m_remove, "x", "player.up-next.remove");
    m_remove->setOnClick([this] { m_pane.m_host.remove(m_index); });
    button(&m_grip, "grip-vertical", "player.playlist.move-hint");
    m_grip->setCursorShape(::CursorShape::Grab);
    m_grip->setOnPress([this](float, float localY, bool pressed) {
      if (pressed) {
        m_dragging = true;
        m_pane.grab(m_index, sceneY(localY));
      } else {
        endDrag(false);
      }
    });
    m_grip->setOnPointerMotion([this](float, float localY) {
      if (m_dragging) {
        m_pane.drag(sceneY(localY));
      }
    });
    m_grip->inputArea()->setOnCancel([this] { endDrag(true); });
    m_body->accessibleState().role = AccessibleRole::ListItem;
    addChild(std::move(body));
  }

  void bindHeading(const std::string& text) {
    m_body->setVisible(false);
    m_heading->setVisible(true);
    m_heading->setText(text);
  }

  void bindSong(Renderer& renderer, std::size_t index, const NowPlaying& song, bool hovered, bool cursor, bool ring) {
    m_index = index;
    m_heading->setVisible(false);
    m_body->setVisible(true);
    m_art->show(renderer, song.art, kArt * m_pane.m_scale);
    m_title->setText(song.title);
    m_artist->setText(song.artist);
    show(*m_artist, !song.artist.empty());
    m_body->accessibleState().name = song.title;
    m_body->accessibleState().description = song.artist;
    m_hovered = hovered;
    m_ring = cursor && ring;
    paint();
  }

  void hoverMoved(InputArea* area) override {
    m_inside = area != nullptr;
    paint();
  }

protected:
  void doLayout(Renderer& renderer) override {
    const float inset = Tokens::spaceP8 * m_pane.m_scale;
    const float room = std::max(0.0F, width() - 2.0F * inset);
    m_heading->setMaxWidth(std::max(0.0F, room - 2.0F * inset));
    m_body->setPosition(inset, 0.0F);
    m_body->setSize(room, height());
    Node::doLayout(renderer);
    m_heading->setPosition(2.0F * inset, std::round((height() - m_heading->height()) / 2.0F));
  }

private:
  void paint() {
    const bool over = m_hovered || m_inside || m_dragging;
    m_body->setFill(over ? colorSpecFromRole(ColorRole::Fill1) : clearColorSpec());
    m_body->setBorder(m_ring ? focusRingColorSpec() : clearColorSpec(), m_ring ? Style::focusRingWidth * m_pane.m_scale : 0.0F);
    show(*m_remove, over || m_ring);
    show(*m_grip, over || m_ring);
  }

  [[nodiscard]] float sceneY(float localY) const {
    float x = 0.0F;
    float y = 0.0F;
    Node::mapToScene(m_grip, 0.0F, localY, x, y);
    return y;
  }

  void endDrag(bool cancelled) {
    if (std::exchange(m_dragging, false)) {
      m_pane.drop(cancelled);
    }
  }

  QueuePane& m_pane;
  std::size_t m_index = 0;
  Label* m_heading = nullptr;
  Flex* m_body = nullptr;
  CoverArt* m_art = nullptr;
  Label* m_title = nullptr;
  Label* m_artist = nullptr;
  Button* m_remove = nullptr;
  Button* m_grip = nullptr;
  bool m_dragging = false;
  bool m_hovered = false;
  bool m_inside = false;
  bool m_ring = false;
};

class QueuePane::Rows final : public VirtualListAdapter {
public:
  explicit Rows(QueuePane& pane) : m_pane(pane) {}

  [[nodiscard]] std::size_t itemCount() const override { return m_pane.lines(); }
  [[nodiscard]] std::uint64_t itemRevision(std::size_t line) const override {
    const auto song = m_pane.songOf(line);
    const bool cursor = song.has_value() && song == m_pane.m_cursor;
    return m_pane.m_revision << 2U | static_cast<std::uint64_t>(cursor) | static_cast<std::uint64_t>(cursor && m_pane.m_ring) << 1U;
  }
  [[nodiscard]] bool itemInteractive(std::size_t line) const override { return m_pane.songOf(line).has_value(); }
  [[nodiscard]] float measureItem(Renderer& /*renderer*/, std::size_t line, float /*width*/) override {
    return m_pane.songOf(line).has_value() ? m_pane.rowHeight() : m_pane.labelHeight();
  }
  [[nodiscard]] std::unique_ptr<Node> createItem() override { return std::make_unique<Row>(m_pane); }
  void bindItem(Renderer& renderer, Node& item, std::size_t line, float width, bool hovered) override {
    auto& row = static_cast<Row&>(item);
    const auto song = m_pane.songOf(line);
    row.setSize(width, song.has_value() ? m_pane.rowHeight() : m_pane.labelHeight());
    if (!song.has_value()) {
      const std::string& source = m_pane.m_queue.source();
      const char* key = m_pane.m_added > 0 ? "player.up-next.then" : "player.up-next.from";
      row.bindHeading(source.empty() ? i18n::tr("player.up-next.rest") : i18n::tr(key, "name", source));
      return;
    }
    row.bindSong(renderer, *song, m_pane.m_host.song(m_pane.m_queue.items()[*song].path), hovered, song == m_pane.m_cursor, m_pane.m_ring);
  }
  void onActivate(std::size_t line) override {
    if (const auto song = m_pane.songOf(line)) {
      m_pane.setCursor(*song, false);
      m_pane.m_host.play(*song);
    }
  }
  [[nodiscard]] bool hasItemMenu() const override { return true; }
  void onItemMenu(std::size_t line, float sceneX, float sceneY) override {
    if (const auto song = m_pane.songOf(line)) {
      m_pane.setCursor(*song, false);
      m_pane.m_host.menu(*song, sceneX, sceneY);
    }
  }

private:
  QueuePane& m_pane;
};

QueuePane::QueuePane(const PlayQueue& queue, Host host, float scale)
    : m_queue(queue), m_host(std::move(host)), m_scale(scale), m_rows(std::make_unique<Rows>(*this)) {
  const float s = scale;
  m_fill = static_cast<Box*>(addChild(ui::box({.fill = colorSpecFromRole(ColorRole::SolidRegular)})));
  m_line = static_cast<Box*>(addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Separator)})));
  addChild(ui::label({.out = &m_title, .text = i18n::tr("player.up-next.title"), .fontSize = Tokens::typeBody.size * s,
                      .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1}));
  addChild(ui::button({.out = &m_clear, .text = i18n::tr("player.up-next.clear"), .fontSize = Tokens::typeFootnote.size * s,
                       .variant = ButtonVariant::Ghost, .paddingH = Tokens::spaceP8 * s, .height = Tokens::sizeControlS * s,
                       .onClick = [this] { m_host.clear(); }}));
  auto list = std::make_unique<VirtualListView>();
  list->setContentScale(s);
  list->scrollView().setViewportPaddingH(0.0F);
  list->scrollView().setViewportPaddingV(0.0F);
  list->scrollView().clearFill();
  list->scrollView().clearBorder();
  list->scrollView().setRadius(0.0F);
  list->setAdapter(m_rows.get());
  m_list = static_cast<VirtualListView*>(addChild(std::move(list)));
  m_empty = addChild(ui::emptyState({.glyph = "playlist", .title = i18n::tr("player.up-next.empty"),
                                     .body = i18n::tr("player.up-next.empty-hint"), .scale = s}));
  auto focus = std::make_unique<InputArea>();
  focus->setZIndex(-1);
  focus->setFocusable(true);
  focus->setTabFocusKey("player.up-next");
  focus->setOnFocusGain([this] { syncFocus(); });
  focus->setOnFocusLoss([this] { syncFocus(); });
  focus->setOnFocusVisibleChange([this] { syncFocus(); });
  focus->accessibleState().role = AccessibleRole::List;
  focus->accessibleState().name = i18n::tr("player.up-next.title");
  m_focus = static_cast<InputArea*>(addChild(std::move(focus)));
}

QueuePane::~QueuePane() = default;

std::size_t QueuePane::songs() const {
  const std::size_t size = m_queue.items().size();
  return size > m_current + 1 ? size - m_current - 1 : 0;
}

std::size_t QueuePane::lines() const { return songs() + (songs() > m_added ? 1 : 0); }

std::optional<std::size_t> QueuePane::songOf(std::size_t line) const {
  if (line >= lines() || line == m_added) {
    return line < m_added ? std::optional(m_current + 1 + line) : std::nullopt;
  }
  return m_current + 1 + line - (line > m_added ? 1 : 0);
}

std::size_t QueuePane::lineOf(std::size_t index) const {
  const std::size_t song = index - m_current - 1;
  return song + (song >= m_added ? 1 : 0);
}

float QueuePane::rowHeight() const { return std::ceil(kRow * m_scale); }
float QueuePane::labelHeight() const { return std::ceil(kLabel * m_scale); }

float QueuePane::lineTop(std::size_t line) const {
  const bool label = line > m_added && songs() > m_added;
  return static_cast<float>(line - (label ? 1 : 0)) * rowHeight() + (label ? labelHeight() : 0.0F);
}

void QueuePane::update(std::size_t current) {
  m_current = current;
  m_added = m_queue.empty() ? 0 : m_queue.addedAfter(current);
  ++m_revision;
  if (m_cursor.has_value() && (*m_cursor <= current || *m_cursor >= m_queue.items().size())) {
    m_cursor.reset();
  }
  const bool any = songs() > 0;
  m_list->setVisible(any);
  m_clear->setVisible(any);
  m_empty->setVisible(!any);
  m_focus->setFocusable(any);
  m_list->notifyDataChanged();
  markLayoutDirty();
}

LayoutSize QueuePane::doMeasure(Renderer& /*renderer*/, const LayoutConstraints& constraints) {
  return constraints.constrain(LayoutSize{.width = constraints.hasMaxWidth ? constraints.maxWidth : width(),
                                          .height = constraints.hasMaxHeight ? constraints.maxHeight : height()});
}

void QueuePane::doLayout(Renderer& renderer) {
  const float s = m_scale;
  const float w = width();
  const float heading = kHeading * s;
  const float inset = Tokens::spaceP16 * s;
  m_fill->setSize(w, height());
  m_line->setSize(std::max(1.0F, std::round(s)), height());
  Node::doLayout(renderer);
  const LayoutConstraints natural;
  const LayoutSize clear = m_clear->measure(renderer, natural);
  m_clear->arrange(renderer, {.x = std::round(w - Tokens::spaceP8 * s - clear.width), .y = std::round((heading - clear.height) / 2.0F),
                              .width = clear.width, .height = clear.height});
  m_title->setPosition(inset, std::round((heading - m_title->height()) / 2.0F));
  const LayoutRect rest{.x = 0.0F, .y = heading, .width = w, .height = std::max(0.0F, height() - heading)};
  m_list->arrange(renderer, rest);
  m_empty->arrange(renderer, rest);
  m_focus->setPosition(0.0F, heading);
  m_focus->setSize(rest.width, rest.height);
}

void QueuePane::syncFocus() {
  const bool ring = FocusRing::wanted(m_focus);
  if (ring && !m_cursor.has_value() && songs() > 0) {
    setCursor(m_current + 1, true);
  }
  if (std::exchange(m_ring, ring) != ring) {
    m_list->markLayoutDirty();
  }
}

void QueuePane::setCursor(std::size_t index, bool reveal) {
  if (index <= m_current || index >= m_queue.items().size()) {
    return;
  }
  m_cursor = index;
  m_list->markLayoutDirty();
  if (!reveal) {
    return;
  }
  ScrollView& scroll = m_list->scrollView();
  const std::size_t line = lineOf(index);
  const float top = line == m_added + 1 ? lineTop(m_added) : lineTop(line); // the first song brings its heading along
  const float bottom = lineTop(line) + rowHeight();
  const float view = scroll.contentViewportHeight();
  if (top < scroll.scrollOffset()) {
    scroll.requestScrollToOffset(top);
  } else if (bottom > scroll.scrollOffset() + view) {
    scroll.requestScrollToOffset(bottom - view);
  }
}

bool QueuePane::onKey(const KeyboardEvent& event) {
  constexpr std::uint32_t kChord = KeyMod::Ctrl | KeyMod::Alt | KeyMod::Super;
  if (!event.pressed || event.preedit) {
    return false;
  }
  if (m_drag.has_value() && event.sym == XKB_KEY_Escape) {
    drop(true);
    return true;
  }
  const std::size_t first = m_current + 1;
  const std::size_t end = m_queue.items().size();
  const bool up = KeySymbol::isUp(event.sym);
  const bool down = KeySymbol::isDown(event.sym);
  if ((event.modifiers & kChord) == KeyMod::Alt && (up || down) && m_cursor.has_value()) {
    if (up ? *m_cursor > first : *m_cursor + 1 < end) {
      moveSong(*m_cursor, up ? *m_cursor - 1 : *m_cursor + 2);
    }
    return true;
  }
  if ((event.modifiers & kChord) != 0 || songs() == 0) {
    return false;
  }
  const auto step = [&](std::ptrdiff_t by) {
    const auto from = static_cast<std::ptrdiff_t>(m_cursor.value_or(first)) + (m_cursor.has_value() ? by : 0);
    setCursor(static_cast<std::size_t>(std::clamp(from, static_cast<std::ptrdiff_t>(first), static_cast<std::ptrdiff_t>(end) - 1)), true);
    return true;
  };
  const auto page = std::max<std::ptrdiff_t>(1, static_cast<std::ptrdiff_t>(m_list->scrollView().contentViewportHeight() / rowHeight()));
  if (up || down) {
    return step(up ? -1 : 1);
  }
  if (KeySymbol::isPageUp(event.sym) || KeySymbol::isPageDown(event.sym)) {
    return step(KeySymbol::isPageUp(event.sym) ? -page : page);
  }
  if (KeySymbol::isHome(event.sym) || KeySymbol::isEnd(event.sym)) {
    setCursor(KeySymbol::isHome(event.sym) ? first : end - 1, true);
    return true;
  }
  if (!m_cursor.has_value()) {
    return false;
  }
  if (event.sym == XKB_KEY_Delete) {
    const std::size_t at = *m_cursor;
    m_host.remove(at);
    // The song that moved up into the place, or the new last one.
    setCursor(std::min(at, m_queue.items().size() - 1), true);
    return true;
  }
  if (event.sym == XKB_KEY_Menu) {
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(m_list, x, y);
    m_host.menu(*m_cursor, x + Tokens::spaceP16 * m_scale, y + lineTop(lineOf(*m_cursor)) + rowHeight() - m_list->scrollView().scrollOffset());
    return true;
  }
  if (KeySymbol::isEnter(event.sym)) {
    if (!event.repeat) {
      m_host.play(*m_cursor);
    }
    return true;
  }
  return false;
}

void QueuePane::grab(std::size_t index, float sceneY) { m_drag = Drag{.from = index, .startY = sceneY, .to = std::nullopt}; }

void QueuePane::drag(float sceneY) {
  constexpr float kSlop = 4.0F;
  if (!m_drag.has_value() || (!m_drag->to.has_value() && std::abs(sceneY - m_drag->startY) < kSlop * m_scale)) {
    return;
  }
  float x = 0.0F;
  float top = 0.0F;
  Node::mapToScene(m_list, 0.0F, 0.0F, x, top);
  const float y = sceneY - top;
  ScrollView& scroll = m_list->scrollView();
  const float row = rowHeight();
  // Near an end of the list it goes on, half a row for each motion.
  if (y < row && scroll.scrollOffset() > 0.0F) {
    scroll.setScrollOffset(std::max(0.0F, scroll.scrollOffset() - row / 2.0F));
  } else if (y > m_list->height() - row) {
    scroll.setScrollOffset(scroll.scrollOffset() + row / 2.0F);
  }
  // The nearest edge between two songs.
  const float at = y + scroll.scrollOffset();
  const std::size_t count = songs();
  const std::size_t base = m_current + 1;
  const float list = count > m_added ? labelHeight() : 0.0F;
  const float addedEnd = static_cast<float>(m_added) * row;
  const float place = at < addedEnd + list / 2.0F ? std::min(std::round(at / row), static_cast<float>(m_added)) : std::round((at - list) / row);
  const auto song = static_cast<std::size_t>(std::clamp(place, 0.0F, static_cast<float>(count)));
  const bool below = song > m_added || (song == m_added && at >= addedEnd + list / 2.0F); // under the heading
  m_drag->to = base + song;
  m_drag->added = !below;
  if (m_dropLine == nullptr) {
    m_dropLine = static_cast<Box*>(addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Accent), .radius = m_scale})));
    m_dropLine->setParticipatesInLayout(false);
    m_dropLine->setHitTestVisible(false);
  }
  const float inset = Tokens::spaceP16 * m_scale;
  const float thick = 2.0F * m_scale;
  const float edge = static_cast<float>(song) * row + (below ? list : 0.0F);
  m_dropLine->setSize(std::max(0.0F, width() - 2.0F * inset), thick);
  m_dropLine->setPosition(inset, std::round(m_list->y() + edge - scroll.scrollOffset() - thick / 2.0F));
  m_dropLine->setVisible(true);
  markPaintDirty();
}

void QueuePane::drop(bool cancelled) {
  const auto drag = std::exchange(m_drag, std::nullopt);
  if (m_dropLine != nullptr) {
    m_dropLine->setVisible(false);
    markPaintDirty();
  }
  if (!cancelled && drag.has_value() && drag->to.has_value()) {
    moveSong(drag->from, *drag->to, drag->added);
  }
}

void QueuePane::moveSong(std::size_t from, std::size_t to, std::optional<bool> added) {
  m_host.move(from, to, added);
  setCursor(to > from ? to - 1 : to, true);
}
