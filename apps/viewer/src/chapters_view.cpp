#include "chapters_view.h"

#include "app/app_window.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "core/input/key_modifiers.h"
#include "platform/input_events.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/selection_list.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "tokens/sidebar.h"
#include "tokens/split.h"

#include <algorithm>
#include <cmath>
#include <linux/input-event-codes.h>
#include <utility>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
    constexpr float kRail = 120.0F;       // the sidebar of a narrow window has less
    constexpr std::size_t kMany = 40;     // more begin folded
    constexpr std::uint32_t kSteps = 4;   // past that the name would have no room
    constexpr std::size_t kLongest = 400; // bytes of a name

    std::unique_ptr<Label> words(std::string text, ColorRole role, float s, float size, float width, int lines = 1) {
      return ui::label({.text = std::move(text), .fontSize = size * s, .color = colorSpecFromRole(role), .maxWidth = width, .maxLines = lines,
                        .ellipsize = TextEllipsize::End});
    }

    std::string trimmed(std::string text) {
      std::ranges::replace(text, '\n', ' ');
      const auto from = text.find_first_not_of(" \t");
      if (from == std::string::npos) {
        return {};
      }
      text = text.substr(from, text.find_last_not_of(" \t") - from + 1);
      if (text.size() > kLongest) {
        std::size_t end = kLongest;
        while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0U) == 0x80U) {
          --end;
        }
        text.resize(end);
      }
      return text;
    }
  } // namespace

  ChaptersView::ChaptersView(Host host) : m_host(std::move(host)) {}

  ChaptersView::~ChaptersView() = default;

  void ChaptersView::ask() {
    preview::HelperClient* helper = m_host.helper();
    if (helper == nullptr) {
      return;
    }
    helper->request({.op = preview::op::Outline}, [this, alive = std::weak_ptr<bool>(m_alive), version = ++m_version](const preview::HelperReply& reply) {
      if (alive.expired() || version != m_version || reply.msg.op != preview::op::OutlineReply) {
        return;
      }
      auto now = chapters::read(reply.data != nullptr ? reply.data->bytes() : std::span<const std::uint8_t>{}, reply.msg.b, m_host.pages());
      if (!now) {
        return;
      }
      const bool same = std::ranges::equal(*now, m_all, [](const Chapter& a, const Chapter& b) { return a.depth == b.depth && a.title == b.title; });
      m_all = std::move(*now);
      if (same) {
        select(false);
        return; // only its ids: nothing to draw, and a list being read stays
      }
      m_naming.reset();
      m_new = false;
      foldMany();
      refresh();
    });
  }

  std::unique_ptr<Node> ChaptersView::buildList(float width) {
    m_width = width;
    auto scroll = ui::scrollView({.out = &m_scroll, .scrollbarVisible = false, .viewportPaddingH = 0.0F, .viewportPaddingV = 0.0F,
                                  .onScrollChanged = [this](float at) { m_scrolled = at; }});
    scroll->content()->setAlign(FlexAlign::Stretch);
    fill();
    return scroll;
  }

  void ChaptersView::forgetList() {
    m_scroll = nullptr;
    m_list = nullptr;
    m_mark = nullptr;
    m_field = nullptr;
    m_rows.clear();
    m_drag.reset();
  }

  void ChaptersView::refresh() {
    if (m_scroll == nullptr) {
      return;
    }
    DeferredCall::callLaterIfAlive(m_alive, [this] { // after the event that asked: its row may be what goes
      if (m_scroll == nullptr) {
        return;
      }
      m_host.window->updateInPlace([this](Renderer&) {
        std::vector<std::unique_ptr<Node>> old;
        Flex* content = m_scroll->content();
        while (!content->children().empty()) {
          old.push_back(content->removeChild(content->children().back().get()));
        }
        m_field = nullptr;
        m_rows.clear();
        m_host.window->input().forgetDetached();
        fill();
      });
      if (m_field != nullptr) {
        m_host.window->input().setFocus(m_field->inputArea());
        m_field->selectAll();
      } else if (const auto focus = std::exchange(m_focus, std::nullopt)) {
        if (const auto row = std::ranges::find(m_rows, *focus, &Row::at); row != m_rows.end()) {
          m_byKey ? m_host.window->input().setKeyboardFocus(row->area) : m_host.window->input().setFocus(row->area);
          m_scroll->requestScrollIntoView(row->row);
        }
      }
    });
  }

  void ChaptersView::fill() {
    const float s = m_host.window->uiScale();
    Flex* content = m_scroll->content();
    m_list = nullptr;
    if (m_all.empty() || m_finding) {
      fillEmpty(*content);
      return;
    }
    const bool folds = std::ranges::any_of(m_all, [](const Chapter& c) { return c.depth > 0; });
    auto list = std::make_unique<SelectionList>(s);
    m_list = list.get();
    for (std::size_t i = 0; i < m_all.size(); i = open(i) ? i + 1 : chapters::end(m_all, i)) {
      list->addChild(buildRow(i, folds));
    }
    content->addChild(std::move(list));
    if (m_width >= kRail * s) {
      content->addChild(buildLine("plus", i18n::tr("viewer.chapters.add"), [this] { add(); }));
    }
    content->addChild(ui::box({.out = &m_mark, .fill = colorSpecFromRole(ColorRole::Accent), .radius = s, .height = 2.0F * s, .visible = false,
                               .participatesInLayout = false}));
    m_mark->setZIndex(2);
    m_scroll->setScrollOffset(m_scrolled);
    select(false);
  }

  void ChaptersView::fillEmpty(Flex& content) {
    const float s = m_host.window->uiScale();
    if (m_width < kRail * s) {
      return;
    }
    const float pad = Tokens::spaceP8 * s;
    const auto say = [&](std::string text) {
      auto row = ui::row({.width = m_width}, words(std::move(text), ColorRole::Label2, s, Style::fontSizeCaption, m_width - 2.0F * pad, 4));
      row->setPadding(pad);
      content.addChild(std::move(row));
    };
    if (m_finding) {
      say(i18n::tr("viewer.chapters.looking", "page", std::max(1U, *m_finding), "pages", m_host.pages()));
      content.addChild(buildLine("x", i18n::tr("viewer.chapters.stop"), [this] { cancel(); }));
      return;
    }
    say(i18n::tr(m_nothing ? "viewer.chapters.no-headings" : "viewer.chapters.none"));
    if (!m_nothing) {
      content.addChild(buildLine("wand", i18n::tr("viewer.chapters.find"), [this] { find(false); }));
    }
    content.addChild(buildLine("plus", i18n::tr("viewer.chapters.add"), [this] { add(); }));
  }

  std::unique_ptr<Flex> ChaptersView::buildLine(const char* glyph, std::string text, std::function<void()> run) {
    const float s = m_host.window->uiScale();
    const float pad = Tokens::spaceP8 * s;
    const float side = Tokens::sizeSymbolInline * s;
    auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s, .radius = Style::scaledRadius(Tokens::componentSidebarRowRadius, s),
                         .width = m_width, .height = Tokens::componentSidebarRow * s, .onClick = std::move(run),
                         .hoverFill = colorSpecFromRole(ColorRole::Fill1)});
    line->setPadding(0.0F, pad);
    line->addChild(ui::glyph({.glyph = glyph, .glyphSize = side, .color = colorSpecFromRole(ColorRole::Label1)}));
    line->addChild(words(std::move(text), ColorRole::Label1, s, Style::fontSizeCaption, m_width - 2.0F * pad - side - Tokens::spaceP4 * s));
    return line;
  }

  bool ChaptersView::parent(std::size_t at) const { return at + 1 < m_all.size() && m_all[at + 1].depth > m_all[at].depth; }

  bool ChaptersView::open(std::size_t at) const { return !m_folded.contains(at); }

  void ChaptersView::foldMany() {
    m_folded.clear();
    for (std::size_t i = 0; m_all.size() > kMany && i < m_all.size(); ++i) {
      if (parent(i)) {
        m_folded.insert(i);
      }
    }
  }

  void ChaptersView::fold(std::size_t at, bool open) {
    if (parent(at) && (open ? m_folded.erase(at) > 0 : m_folded.insert(at).second)) {
      m_focus = at;
      refresh();
    }
  }

  void ChaptersView::showUp(std::size_t at) {
    for (auto up = chapters::over(m_all, at); up; up = chapters::over(m_all, *up)) {
      m_folded.erase(*up);
    }
  }

  std::unique_ptr<Flex> ChaptersView::buildRow(std::size_t at, bool folds) {
    const float s = m_host.window->uiScale();
    const Chapter& chapter = m_all[at];
    const bool rail = m_width < kRail * s;
    const float pad = Tokens::spaceP8 * s;
    const float arrow = folds && !rail ? Tokens::sizeSymbolInline * s : 0.0F;
    const float gap = arrow > 0.0F ? Tokens::spaceP2 * s : 0.0F;
    const float left = (arrow > 0.0F ? Tokens::spaceP4 * s : pad) + (rail ? 0.0F : static_cast<float>(std::min(chapter.depth, kSteps)) * Tokens::spaceP12 * s);
    m_names = left + arrow + gap - static_cast<float>(std::min(chapter.depth, kSteps)) * Tokens::spaceP12 * s;
    auto row = ui::row({.align = FlexAlign::Center, .gap = gap,
                        .radius = Style::scaledRadius(Tokens::componentSidebarRowRadius, s), .width = m_width, .height = Tokens::componentSidebarRow * s});
    row->setPadding(0.0F, pad, 0.0F, left);
    if (arrow > 0.0F) {
      auto place = ui::row({.align = FlexAlign::Center, .width = arrow});
      if (parent(at)) {
        place->addChild(ui::glyph({.glyph = open(at) ? "chevron-down" : "chevron-right", .glyphSize = arrow * 0.85F, .color = colorSpecFromRole(ColorRole::Label2)}));
      }
      row->addChild(std::move(place));
    }
    if (m_naming == at) {
      row->addChild(ui::input({.out = &m_field, .value = chapter.title, .fontSize = Style::fontSizeCaption * s, .controlHeight = (Tokens::componentSidebarRow - Tokens::spaceP2) * s,
                               .horizontalPadding = Tokens::spaceP4 * s, .minLayoutWidth = 0.0F, .flexGrow = 1.0F,
                               .onSubmit = [this](const std::string& text) { named(text); },
                               .onKeyEvent = [this](std::uint32_t sym, std::uint32_t) { return sym == XKB_KEY_Escape && cancel(); }}));
      m_rows.push_back({.at = at, .row = row.get()});
      return row;
    }
    row->addChild(ui::label({.text = chapter.title, .fontSize = Style::fontSizeCaption * s, .color = colorSpecFromRole(chapter.page ? ColorRole::Label1 : ColorRole::Label2),
                             .maxLines = 1, .ellipsize = TextEllipsize::End, .flexGrow = 1.0F}));
    auto area = ui::inputArea({.acceptedButtons = InputArea::buttonMask({BTN_LEFT, BTN_RIGHT}), .focusable = true,
                               .tooltip = rail ? std::optional(chapter.title) : std::nullopt});
    Accessible& accessible = area->accessibleState();
    accessible.role = AccessibleRole::ListItem;
    accessible.name = chapter.title;
    accessible.actionName = "activate";
    accessible.expandable = parent(at);
    accessible.expanded = parent(at) && open(at);
    m_rows.push_back({.at = at, .row = row.get(), .area = area.get()});
    area->setOnPress([this, at](const InputArea::PointerData& d) {
      if (d.button != BTN_LEFT) {
        return;
      }
      if (d.pressed) {
        m_byKey = false;
        m_drag = Drag{.from = at, .x = d.sceneX, .y = d.sceneY};
      } else if (m_drag && m_drag->moving) {
        drop();
      }
    });
    area->setOnMotion([this](const InputArea::PointerData& d) {
      if (m_drag) {
        dragTo(d.sceneX, d.sceneY);
      }
    });
    area->setOnClick([this, at, turns = arrow > 0.0F && parent(at) ? left + arrow + gap : 0.0F](const InputArea::PointerData& d) {
      if (d.button == BTN_RIGHT) {
        menu(at, d.sceneX, d.sceneY);
        return;
      }
      const bool moved = !m_drag;
      m_drag.reset();
      if (moved || at >= m_all.size()) {
        return; // the end of a drag
      }
      if (d.localX < turns && d.localX > 0.0F) {
        fold(at, !open(at));
      } else if (m_clicks.press(d.time, d.sceneX, d.sceneY) == 2) {
        rename(at);
      } else {
        m_host.go(m_all[at]);
      }
    });
    const auto ring = [row = row.get(), area = area.get(), s] {
      const bool on = area->focused() && InputDispatcher::focusVisible();
      row->setBorder(on ? colorSpecFromRole(ColorRole::Accent) : clearColorSpec(), on ? 2.0F * s : 0.0F);
    };
    area->setOnFocusGain(ring);
    area->setOnFocusLoss([row = row.get()] { row->setBorder(clearColorSpec(), 0.0F); });
    area->setOnFocusVisibleChange(ring);
    row->setCover(std::move(area));
    return row;
  }

  bool ChaptersView::onKey(const KeyboardEvent& event) {
    const InputArea* focused = m_host.window->input().focusedArea();
    const auto row = std::ranges::find_if(m_rows, [focused](const Row& r) { return r.area != nullptr && r.area == focused; });
    m_byKey = row != m_rows.end();
    return m_byKey && key(row->at, event.sym, event.modifiers);
  }

  // The keys of a row, those of a file list: F2 names it, Alt and the arrows move it.
  bool ChaptersView::key(std::size_t at, std::uint32_t sym, std::uint32_t modifiers) {
    if (at >= m_all.size()) {
      return false;
    }
    Chapters next = m_all;
    if ((modifiers & KeyMod::Ctrl) != 0) {
      return false;
    }
    if ((modifiers & KeyMod::Alt) != 0) {
      std::optional<std::size_t> now = at;
      switch (sym) {
      case XKB_KEY_Right: now = chapters::moveIn(next, at) ? now : std::nullopt; break;
      case XKB_KEY_Left: now = chapters::moveOut(next, at) ? now : std::nullopt; break;
      case XKB_KEY_Up: now = chapters::step(next, at, true); break;
      case XKB_KEY_Down: now = chapters::step(next, at, false); break;
      default: return false;
      }
      if (now) {
        apply(std::move(next), now);
      }
      return true;
    }
    const auto row = std::ranges::find(m_rows, at, &Row::at);
    const auto focus = [&](auto to) {
      m_host.window->input().setKeyboardFocus(to->area);
      m_scroll->requestScrollIntoView(to->row);
    };
    switch (sym) {
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
    case XKB_KEY_space: m_host.go(m_all[at]); return true;
    case XKB_KEY_F2: rename(at); return true;
    case XKB_KEY_Delete:
      chapters::remove(next, at);
      apply(std::move(next), at < m_all.size() - 1 ? at : at > 0 ? std::optional(at - 1) : std::nullopt);
      return true;
    case XKB_KEY_Right: fold(at, true); return true;
    case XKB_KEY_Left:
      if (parent(at) && open(at)) {
        fold(at, false);
      } else if (const auto up = chapters::over(m_all, at)) {
        if (const auto to = std::ranges::find(m_rows, *up, &Row::at); to != m_rows.end()) {
          focus(to);
        }
      }
      return true;
    case XKB_KEY_Up:
      if (row != m_rows.end() && row != m_rows.begin()) {
        focus(std::prev(row));
      }
      return true;
    case XKB_KEY_Down:
      if (row != m_rows.end() && std::next(row) != m_rows.end()) {
        focus(std::next(row));
      }
      return true;
    default: return false;
    }
  }

  void ChaptersView::menu(std::size_t at, float sceneX, float sceneY) {
    enum : std::int32_t { kName = 1, kHere, kIn, kOut, kRemove, kAgain };
    std::vector<ContextMenuControlEntry> entries{{.id = kName, .label = i18n::tr("viewer.chapters.rename")},
                                                 {.id = kHere, .label = i18n::tr("viewer.chapters.here")},
                                                 {.separator = true},
                                                 {.id = kIn, .label = i18n::tr("viewer.chapters.in"), .enabled = chapters::canMoveIn(m_all, at)},
                                                 {.id = kOut, .label = i18n::tr("viewer.chapters.out"), .enabled = chapters::canMoveOut(m_all, at)},
                                                 {.separator = true},
                                                 {.id = kRemove, .label = i18n::tr("viewer.chapters.remove")},
                                                 {.id = kAgain, .label = i18n::tr("viewer.chapters.again")}};
    m_host.window->openContextMenu(std::move(entries), sceneX, sceneY, [this, at, alive = std::weak_ptr<bool>(m_alive), version = m_version](std::int32_t pick) {
      if (alive.expired() || version != m_version || at >= m_all.size()) {
        return;
      }
      Chapters next = m_all;
      switch (pick) {
      case kName: rename(at); return;
      case kHere:
        m_host.here([this, at, alive, version](const Chapter& here) {
          if (alive.expired() || version != m_version || at >= m_all.size()) {
            return;
          }
          Chapters now = m_all;
          now[at].page = here.page;
          now[at].down = here.down;
          apply(std::move(now), at);
        });
        return;
      case kIn: chapters::moveIn(next, at); break;
      case kOut: chapters::moveOut(next, at); break;
      case kRemove: chapters::remove(next, at); break;
      case kAgain: find(false); return;
      default: return;
      }
      apply(std::move(next), pick == kRemove ? std::nullopt : std::optional(at));
    });
  }

  // ---- moving by hand ----

  void ChaptersView::dragTo(float sceneX, float sceneY) {
    if (m_list == nullptr || m_naming || m_rows.empty()) {
      return;
    }
    const float s = m_host.window->uiScale();
    Drag& drag = *m_drag;
    const auto lifted = std::ranges::find(m_rows, drag.from, &Row::at);
    if (lifted == m_rows.end()) {
      return;
    }
    if (!drag.moving) {
      if (std::hypot(sceneX - drag.x, sceneY - drag.y) <= Tokens::spaceP4 * s) {
        return;
      }
      drag.moving = true;
      lifted->row->setOpacity(Tokens::componentSplitDragSourceOpacity);
    }
    float x = 0.0F;
    float y = 0.0F;
    if (!Node::mapFromScene(m_list, sceneX, sceneY, x, y)) {
      return;
    }
    const float height = Tokens::componentSidebarRow * s;
    const auto slot = static_cast<std::size_t>(std::clamp(std::round(y / height), 0.0F, static_cast<float>(m_rows.size())));
    drag.gap = slot < m_rows.size() ? m_rows[slot].at : m_all.size();
    // A gap inside what is moving is where it was.
    if (drag.gap > drag.from && drag.gap < chapters::end(m_all, drag.from)) {
      drag.gap = drag.from;
    }
    const auto [least, most] = chapters::depths(m_all, drag.from, drag.gap);
    // To the side it goes under the one above, or out again.
    const float steps = std::round((sceneX - drag.x) / (Tokens::spaceP12 * s));
    const float wanted = static_cast<float>(m_all[drag.from].depth) + steps;
    drag.depth = static_cast<std::uint32_t>(std::clamp(wanted, static_cast<float>(least), static_cast<float>(most)));
    const float left = m_names + static_cast<float>(std::min(drag.depth, kSteps)) * Tokens::spaceP12 * s;
    const auto at = drag.gap == drag.from ? static_cast<std::size_t>(lifted - m_rows.begin()) : slot;
    m_mark->setPosition(left, m_list->y() + static_cast<float>(at) * height - s);
    m_mark->setSize(std::max(0.0F, m_width - left - Tokens::spaceP8 * s), 2.0F * s);
    m_mark->setVisible(true);
    m_scroll->dragHover(m_hover, sceneX, sceneY);
    m_host.window->invalidate();
  }

  void ChaptersView::drop() {
    const Drag drag = *std::exchange(m_drag, std::nullopt);
    m_hover.reset();
    if (m_mark != nullptr) {
      m_mark->setVisible(false);
    }
    if (const auto lifted = std::ranges::find(m_rows, drag.from, &Row::at); lifted != m_rows.end()) {
      lifted->row->setOpacity(1.0F);
    }
    m_host.window->invalidate();
    Chapters next = m_all;
    if (const auto at = chapters::move(next, drag.from, drag.gap, drag.depth)) {
      apply(std::move(next), at);
    }
  }

  // ---- changing ----

  void ChaptersView::apply(Chapters next, std::optional<std::size_t> focus) {
    // What was folded stays so, wherever it went: an entry that is in the document has its id, and a new one is not folded.
    std::set<std::uint32_t> folded;
    for (const std::size_t i : m_folded) {
      if (i < m_all.size() && m_all[i].id != 0) {
        folded.insert(m_all[i].id);
      }
    }
    m_all = std::move(next);
    m_folded.clear();
    for (std::size_t i = 0; i < m_all.size(); ++i) {
      if (folded.contains(m_all[i].id) && parent(i)) {
        m_folded.insert(i);
      }
    }
    m_naming.reset();
    m_new = false;
    m_focus = focus;
    if (focus) {
      showUp(*focus);
    }
    refresh();
    ++m_version; // what was asked before this says how it was
    m_host.change(chapters::bytes(m_all), [this, alive = std::weak_ptr<bool>(m_alive)](bool made) {
      if (alive.expired()) {
        return;
      }
      if (!made) {
        kLog.warn("the document did not take its chapters");
        m_host.toast(i18n::tr("viewer.chapters.failed"), false);
      }
      ask(); // new ones have their ids now
    });
  }

  bool ChaptersView::rename() {
    if (m_list == nullptr || m_naming || m_width < kRail * m_host.window->uiScale()) {
      return false;
    }
    const auto at = chapters::at(m_all, m_page, m_down);
    if (at) {
      showUp(*at);
      rename(*at);
    }
    return at.has_value();
  }

  void ChaptersView::rename(std::size_t at) {
    if (m_width < kRail * m_host.window->uiScale()) {
      return;
    }
    m_naming = at;
    m_new = false;
    refresh();
  }

  void ChaptersView::named(const std::string& text) {
    if (!m_naming || *m_naming >= m_all.size()) {
      return;
    }
    const std::size_t at = *std::exchange(m_naming, std::nullopt);
    const std::string name = trimmed(text);
    if (!m_new && (name.empty() || name == m_all[at].title)) {
      m_focus = at;
      refresh();
      return;
    }
    Chapters next = m_all;
    if (!name.empty()) {
      next[at].title = name;
    }
    apply(std::move(next), at);
  }

  void ChaptersView::add() {
    if (m_naming) {
      return;
    }
    m_host.here([this, alive = std::weak_ptr<bool>(m_alive)](Chapter here) {
      if (alive.expired() || m_naming) {
        return;
      }
      // The places that follow move on by one.
      const std::size_t at = chapters::add(m_all, std::move(here));
      std::set<std::size_t> folded;
      for (const std::size_t i : m_folded) {
        folded.insert(i >= at ? i + 1 : i);
      }
      m_folded = std::move(folded);
      std::string& title = m_all[at].title = trimmed(m_all[at].title);
      // The one that is there already has the heading for its name.
      const auto twin = [&](const Chapter& c) { return c.page == m_all[at].page && c.title == title; };
      if (std::ranges::count_if(m_all, twin) > 1) {
        title = i18n::tr("viewer.sidebar.page", "number", m_all[at].page.value_or(0) + 1);
      }
      if (m_width < kRail * m_host.window->uiScale()) { // no room to type a name in
        apply(Chapters(m_all), at);
        return;
      }
      showUp(at);
      m_naming = at;
      m_new = true;
      ++m_version;
      refresh();
    });
  }

  bool ChaptersView::cancel() {
    if (m_finding) {
      m_finding.reset();
      ++m_version;
      refresh();
      return true;
    }
    if (m_drag && m_drag->moving) {
      const std::size_t from = std::exchange(m_drag, std::nullopt)->from;
      m_focus = from;
      refresh();
      return true;
    }
    if (!m_naming) {
      return false;
    }
    const std::size_t at = *std::exchange(m_naming, std::nullopt);
    if (std::exchange(m_new, false) && at < m_all.size()) {
      m_all.erase(m_all.begin() + static_cast<std::ptrdiff_t>(at));
      std::set<std::size_t> folded;
      for (const std::size_t i : m_folded) {
        folded.insert(i > at ? i - 1 : i);
      }
      m_folded = std::move(folded);
    } else {
      m_focus = at;
    }
    refresh();
    return true;
  }

  // ---- from the headings ----

  void ChaptersView::find(bool focus) {
    if (m_finding) {
      return;
    }
    m_naming.reset();
    m_new = false;
    m_takeKeys = focus;
    m_byKey = focus;
    m_nothing = false;
    m_finding = 0;
    ++m_version;
    refresh();
    findFrom(0);
  }

  void ChaptersView::findFrom(std::uint32_t page) {
    preview::HelperClient* helper = m_host.helper();
    if (helper == nullptr) {
      return;
    }
    helper->request({.op = preview::op::Headings, .a = page}, [this, page, alive = std::weak_ptr<bool>(m_alive), version = m_version](const preview::HelperReply& reply) {
      if (alive.expired() || version != m_version || !m_finding) {
        return;
      }
      if (reply.msg.op != preview::op::HeadingsReply || reply.msg.a <= page) {
        m_finding.reset();
        m_host.toast(i18n::tr("viewer.chapters.failed"), false);
        refresh();
        return;
      }
      if (reply.msg.a < m_host.pages()) {
        m_finding = reply.msg.a;
        refresh();
        findFrom(reply.msg.a);
        return;
      }
      m_finding.reset();
      auto found = chapters::read(reply.data != nullptr ? reply.data->bytes() : std::span<const std::uint8_t>{}, reply.msg.b, m_host.pages());
      if (!found || found->empty()) {
        m_nothing = m_all.empty();
        if (!m_nothing) {
          m_host.toast(i18n::tr("viewer.chapters.no-headings"), false);
        }
        refresh();
        return;
      }
      const std::size_t count = found->size();
      kLog.info("{} chapters from the headings", count);
      m_folded.clear();
      m_scrolled = 0.0F;
      m_all.clear();
      apply(std::move(*found), m_takeKeys ? std::optional<std::size_t>(0) : std::nullopt);
      foldMany(); // before the list is drawn
      m_host.toast(count == 1 ? i18n::tr("viewer.chapters.made-one") : i18n::tr("viewer.chapters.made", "count", count), true);
    });
  }

  // ---- where the reader is ----

  void ChaptersView::reading(std::size_t page, float down) {
    m_page = page;
    m_down = down;
    select(true);
  }

  void ChaptersView::select(bool animate) {
    if (m_list == nullptr) {
      return;
    }
    // The one that is read, or what it is folded under.
    Flex* row = nullptr;
    for (auto at = chapters::at(m_all, m_page, m_down); at && row == nullptr; at = chapters::over(m_all, *at)) {
      if (const auto shown = std::ranges::find(m_rows, *at, &Row::at); shown != m_rows.end()) {
        row = shown->row;
      }
    }
    m_list->setSelected(row, animate);
    for (const Row& r : m_rows) {
      if (r.area != nullptr) {
        r.area->accessibleState().selected = r.row == row;
      }
    }
  }

} // namespace viewer
