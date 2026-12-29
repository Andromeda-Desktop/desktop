#include "notes_view.h"

#include "annotations.h"
#include "app/app_window.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "marks.h"
#include "reading_list.h"
#include "render/scene/input_area.h"
#include "tokens/sidebar.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/scroll_view.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <ctime>
#include <glib.h>
#include <utility>

namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
    constexpr float kRail = 120.0F; // the sidebar of a narrow window has less
    constexpr int kMostLines = 40;

    std::unique_ptr<Label> words(std::string text, ColorRole role, float s, float size, float width, int lines = 1,
                                 FontWeight weight = FontWeight::Normal) {
      return ui::label({.text = std::move(text), .fontSize = size * s, .fontWeight = weight, .color = colorSpecFromRole(role), .maxWidth = width,
                        .maxLines = lines, .ellipsize = TextEllipsize::End});
    }

    const char* glyphOf(std::uint32_t kind) {
      switch (kind) {
      case preview::kAnnotHighlight: return "highlight";
      case preview::kAnnotUnderline: return "underline";
      case preview::kAnnotStrike: return "strikethrough";
      case preview::kAnnotNote:
      case preview::kAnnotText: return "note";
      case preview::kAnnotInk: return "pencil";
      case preview::kAnnotArrow: return "arrow-up-right";
      case preview::kAnnotLine: return "line";
      case preview::kAnnotSquare: return "square";
      case preview::kAnnotCircle: return "circle";
      default: return "message";
      }
    }

    const char* nameOf(std::uint32_t kind) {
      switch (kind) {
      case preview::kAnnotHighlight: return "viewer.tools.highlight";
      case preview::kAnnotUnderline: return "viewer.tools.underline";
      case preview::kAnnotStrike: return "viewer.tools.strike";
      case preview::kAnnotNote:
      case preview::kAnnotText: return "viewer.tools.note";
      case preview::kAnnotInk: return "viewer.tools.drawing";
      case preview::kAnnotArrow: return "viewer.tools.arrow";
      case preview::kAnnotLine: return "viewer.tools.line";
      case preview::kAnnotSquare: return "viewer.tools.square";
      case preview::kAnnotCircle: return "viewer.tools.circle";
      default: return "viewer.notes.mark";
      }
    }

    std::string countOf(const char* one, const char* many, std::size_t count) {
      return count == 1 ? i18n::tr(one) : i18n::tr(many, "count", count);
    }
  } // namespace

  std::string dayText(std::int64_t time) {
    const auto then = static_cast<std::time_t>(time);
    const ReadOn on = readOn(then, std::time(nullptr));
    if (on == ReadOn::Today || on == ReadOn::Yesterday) {
      return i18n::tr(on == ReadOn::Today ? "viewer.keep-reading.today" : "viewer.keep-reading.yesterday");
    }
    const std::unique_ptr<GDateTime, decltype(&g_date_time_unref)> date(g_date_time_new_from_unix_local(time), g_date_time_unref);
    if (!date) {
      return {};
    }
    const std::unique_ptr<char, decltype(&g_free)> text(g_date_time_format(date.get(), on == ReadOn::ThisWeek ? "%A" : "%-e %B %Y"), g_free);
    return text ? text.get() : std::string();
  }

  NotesView::NotesView(Host host) : m_host(std::move(host)) {}
  NotesView::~NotesView() = default;

  void NotesView::ask(bool look) {
    preview::HelperClient* helper = m_host.helper();
    if (helper == nullptr || m_asking || (m_known && !m_stale)) {
      return;
    }
    m_asking = true;
    m_stale = false;
    helper->request({.op = preview::op::Remarks, .a = look ? 1U : 0U},
                    [this, alive = std::weak_ptr<bool>(m_alive)](const preview::HelperReply& reply) {
                      if (alive.expired()) {
                        return;
                      }
                      m_asking = false;
                      m_known = true;
                      m_remarks = reply.msg.op == preview::op::RemarksReply && reply.data != nullptr
                          ? readRemarks(reply.data->bytes(), reply.msg.b)
                          : std::vector<Remark>{};
                      kLog.info("{} marks in the document, {} done", m_remarks.size(), std::ranges::count_if(m_remarks, &Remark::done));
                      if (m_stale) {
                        ask(false); // a change came meanwhile
                        return;
                      }
                      for (auto& [id, then] : std::exchange(m_waiting, {})) {
                        then(find(id));
                      }
                      m_host.told();
                      refreshList();
                    });
  }

  void NotesView::changed() {
    m_stale = true;
    ask(false);
  }

  const Remark* NotesView::find(std::uint32_t id) const {
    const auto it = std::ranges::find(m_remarks, id, &Remark::id);
    return it != m_remarks.end() ? &*it : nullptr;
  }

  void NotesView::with(std::uint32_t id, std::function<void(const Remark*)> then) {
    if (m_known && !m_stale && !m_asking) {
      then(find(id));
      return;
    }
    m_waiting.emplace_back(id, std::move(then));
    ask(false);
  }

  void NotesView::finish(const Remark& remark, bool done) {
    kLog.info("mark {} is {}", remark.id, done ? "done" : "open again");
    m_host.change({.op = preview::op::RemarkDone, .b = remark.id, .c = done ? 1U : 0U}, {}, m_host.author());
  }

  void NotesView::send(const Remark& remark, const std::string& text) {
    if (text.find_first_not_of(" \t\n") == std::string::npos) {
      return;
    }
    m_draft.clear();
    m_focus = true;
    m_host.change({.op = preview::op::RemarkAnswer, .b = remark.id}, annot::answerBody(m_host.author(), text), {});
  }

  // ---- the list ----

  std::unique_ptr<Node> NotesView::buildList(float width) {
    const float s = m_host.window->uiScale();
    m_width = width;
    auto scroll = ui::scrollView({.out = &m_scroll, .scrollbarVisible = false, .viewportPaddingH = 0.0F, .viewportPaddingV = 0.0F,
                                  .onScrollChanged = [this](float at) { m_scrolled = at; }});
    scroll->content()->setGap(Tokens::spaceP2 * s);
    scroll->content()->setAlign(FlexAlign::Stretch);
    fillList();
    return scroll;
  }

  void NotesView::forgetList() {
    m_scroll = nullptr;
    m_naming = false;
  }

  void NotesView::select(std::uint32_t id) {
    if (std::exchange(m_selected, id) != id) {
      refreshList();
    }
  }

  void NotesView::refreshList() {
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
        m_host.window->input().forgetDetached();
        fillList();
      });
    });
  }

  void NotesView::fillList() {
    const float s = m_host.window->uiScale();
    const float pad = Tokens::spaceP8 * s;
    Flex* content = m_scroll->content();
    const RemarkOrder order = remarkOrder(m_remarks);
    for (const std::size_t i : order.open) {
      content->addChild(buildRow(m_remarks[i], m_width));
    }
    const bool rail = m_width < kRail * s;
    if (m_remarks.empty()) {
      if (!rail) {
        auto none = ui::row({.width = m_width}, words(i18n::tr("viewer.notes.none"), ColorRole::Label2, s, Style::fontSizeCaption, m_width - 2.0F * pad, 2));
        none->setPadding(pad);
        content->addChild(std::move(none));
      }
      return;
    }
    if (!order.done.empty()) {
      auto more = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s, .radius = Style::scaledRadius(Tokens::componentSidebarRowRadius, s),
                           .minHeight = Tokens::sizeControlM * s, .width = m_width, .onClick = [this] {
                             m_showDone = !m_showDone;
                             refreshList();
                           }, .hoverFill = colorSpecFromRole(ColorRole::Fill1)});
      more->setPadding(0.0F, pad);
      more->addChild(ui::glyph({.glyph = m_showDone ? "chevron-down" : "chevron-right", .glyphSize = Tokens::sizeSymbolInline * s,
                                .color = colorSpecFromRole(ColorRole::Label2)}));
      more->addChild(words(rail ? std::to_string(order.done.size()) : i18n::tr("viewer.notes.done-count", "count", order.done.size()), ColorRole::Label2, s,
                           Tokens::typeFootnote.size, m_width - 3.0F * pad - Tokens::sizeSymbolInline * s, 1, FontWeight::SemiBold));
      content->addChild(std::move(more));
      if (m_showDone) {
        for (const std::size_t i : order.done) {
          content->addChild(buildRow(m_remarks[i], m_width));
        }
      }
    }
    if (!rail) {
      // Under whose name the answers go into the file: seen before the first one is written, and changed here.
      const std::string name = m_host.author();
      if (m_naming) {
        Input* field = nullptr;
        auto line = ui::row({}, ui::input({.out = &field, .value = name, .placeholder = i18n::tr("viewer.notes.your-name"), .fontSize = Tokens::typeFootnote.size * s,
                                           .controlHeight = Tokens::sizeControlM * s, .width = m_width - 2.0F * pad,
                                           .onSubmit = [this](const std::string& text) {
                                             m_naming = false;
                                             m_host.setAuthor(text);
                                             refreshList();
                                             m_host.card();
                                           }}));
        line->setPadding(pad);
        content->addChild(std::move(line));
        DeferredCall::callLaterIfAlive(m_alive, [this, field] {
          if (m_naming && m_scroll != nullptr) {
            m_host.window->input().setFocus(field->inputArea());
          }
        });
      } else {
        auto line = ui::row({.align = FlexAlign::Center, .radius = Style::scaledRadius(Tokens::componentSidebarRowRadius, s),
                             .minHeight = Tokens::sizeControlM * s, .width = m_width, .onClick = [this] {
                               m_naming = true;
                               refreshList();
                             }, .hoverFill = colorSpecFromRole(ColorRole::Fill1)});
        line->setPadding(0.0F, pad);
        line->addChild(words(name.empty() ? i18n::tr("viewer.notes.nameless") : i18n::tr("viewer.notes.as", "name", name), ColorRole::Label2, s,
                             Tokens::typeFootnote.size, m_width - 2.0F * pad));
        content->addChild(std::move(line));
      }
    }
    m_scroll->setScrollOffset(m_scrolled);
  }

  std::unique_ptr<Node> NotesView::buildRow(const Remark& remark, float width) {
    const float s = m_host.window->uiScale();
    const float pad = Tokens::spaceP8 * s;
    const float symbol = Tokens::sizeSymbol * s;
    const float check = Tokens::sizeControlS * s;
    const bool rail = width < kRail * s;
    auto line = ui::row({.align = FlexAlign::Start, .gap = pad, .radius = Style::scaledRadius(Tokens::componentSidebarRowRadius, s), .width = width,
                         .onClick = [this, id = remark.id] {
                           if (const Remark* now = find(id)) {
                             m_host.show(Remark(*now)); // what it shows may read the marks again
                           }
                         }});
    line->setPadding(Tokens::spaceP4 * s, pad);
    if (remark.id == m_selected) {
      line->setFill(colorSpecFromRole(ColorRole::Lens));
      line->setBorder(colorSpecFromRole(ColorRole::LensEdge), 0.5F * s);
    }
    // The kind of the mark in its own colour, on a chip of the page's paper so that a light one shows too.
    auto chip = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .fill = fixedColorSpec(rgbHex(remark.rgb)),
                         .radius = Style::scaledRadius(Tokens::radiusR8, s), .width = symbol + 4.0F * s, .height = symbol + 4.0F * s});
    const float light = 0.299F * static_cast<float>(remark.rgb >> 16 & 255) + 0.587F * static_cast<float>(remark.rgb >> 8 & 255) +
                        0.114F * static_cast<float>(remark.rgb & 255);
    chip->addChild(ui::glyph({.glyph = std::string(glyphOf(remark.kind)), .glyphSize = Tokens::sizeSymbolInline * s,
                              .color = fixedColorSpec(rgbHex(light > 140.0F ? 0x1c1c1eU : 0xffffffU))}));
    if (remark.done) {
      chip->setOpacity(0.5F);
    }
    if (rail) {
      line->setJustify(FlexJustify::Center);
      line->addChild(std::move(chip));
      return line;
    }
    line->addChild(std::move(chip));
    const float room = width - 4.0F * pad - symbol - 4.0F * s - check;
    auto text = ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP2 * s, .width = room});
    const ColorRole role = remark.done ? ColorRole::Label2 : ColorRole::Label1;
    const std::string quote = remark.quote.empty() ? std::string{} : "“" + remark.quote + "”";
    if (!remark.text.empty()) {
      text->addChild(words(remark.text, role, s, Style::fontSizeCaption, room, 3));
    }
    if (!quote.empty()) {
      text->addChild(words(quote, remark.text.empty() ? role : ColorRole::Label2, s, Style::fontSizeCaption, room, remark.text.empty() ? 2 : 1));
    }
    if (remark.text.empty() && quote.empty()) {
      text->addChild(words(i18n::tr(nameOf(remark.kind)), role, s, Style::fontSizeCaption, room));
    }
    std::string about = i18n::tr("viewer.sidebar.page", "number", remark.page + 1);
    if (!remark.answers.empty()) {
      about += " · " + countOf("viewer.notes.answer", "viewer.notes.answers", remark.answers.size());
    }
    if (!remark.author.empty()) {
      about += " · " + remark.author;
    }
    text->addChild(words(about, ColorRole::Label2, s, Tokens::typeFootnote.size, room));
    line->addChild(std::move(text));
    auto tick = ui::button({.glyph = std::string(remark.done ? "circle-check" : "circle"), .glyphSize = Tokens::sizeSymbolInline * s,
                               .variant = ButtonVariant::Ghost, .tooltip = i18n::tr(remark.done ? "viewer.notes.open-again" : "viewer.notes.done"),
                               .radius = check / 2.0F, .width = check, .height = check,
                               .onClick = [this, id = remark.id, done = !remark.done] {
                                 if (const Remark* now = find(id)) {
                                   finish(*now, done);
                                 }
                               }});
    tick->setZIndex(2); // over the row's own area
    line->addChild(std::move(tick));
    return line;
  }

  // ---- the card ----

  void NotesView::openCard(bool focus) {
    m_draft.clear();
    m_editing.reset();
    m_focus = focus;
  }

  void NotesView::forgetCard() { m_field = nullptr; }

  void NotesView::focusCard() {
    if (std::exchange(m_focus, false) && m_field != nullptr) {
      m_host.window->input().setFocus(m_field->inputArea());
    }
  }

  bool NotesView::typing() const { return m_field != nullptr && m_host.window->input().focusedArea() == m_field->inputArea(); }

  bool NotesView::cancel() {
    if (!m_editing) {
      return false;
    }
    m_editing.reset();
    m_host.card();
    return true;
  }

  std::unique_ptr<Node> NotesView::buildSaid(const Remark& remark, std::uint32_t id, const std::string& author, const std::optional<std::int64_t>& time,
                                             const std::string& text, float width) {
    const float s = m_host.window->uiScale();
    const float side = Tokens::sizeControlS * s;
    const bool first = id == remark.id;
    auto said = ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP2 * s, .width = width});
    auto head = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s, .width = width});
    const float room = width - (first ? 2.0F : 1.0F) * (side + Tokens::spaceP4 * s);
    std::string who = author.empty() ? i18n::tr(first ? nameOf(remark.kind) : "viewer.notes.someone") : author;
    if (time) {
      who += " · " + dayText(*time);
    }
    auto name = ui::row({.align = FlexAlign::Center, .width = room - Tokens::spaceP4 * s},
                        words(std::move(who), ColorRole::Label2, s, Tokens::typeFootnote.size, room - Tokens::spaceP4 * s, 1, FontWeight::SemiBold));
    head->addChild(std::move(name));
    if (first) {
      head->addChild(ui::button({.glyph = std::string(remark.done ? "circle-check" : "circle"), .glyphSize = Tokens::sizeSymbolInline * s,
                                 .variant = ButtonVariant::Ghost, .tooltip = i18n::tr(remark.done ? "viewer.notes.open-again" : "viewer.notes.done"),
                                 .radius = side / 2.0F, .width = side, .height = side, .onClick = [this, id, done = !remark.done] {
                                   if (const Remark* now = find(id)) {
                                     finish(*now, done);
                                   }
                                 }}));
    }
    Button* dots = nullptr;
    auto menu = ui::button({.out = &dots, .glyph = std::string("dots"), .glyphSize = Tokens::sizeSymbolInline * s, .variant = ButtonVariant::Ghost,
                            .tooltip = i18n::tr("viewer.notes.more"), .radius = side / 2.0F, .width = side, .height = side});
    dots->setOnClick([this, dots, id, text, first] {
      enum : std::int32_t { kEdit = 1, kRemove };
      std::vector<ContextMenuControlEntry> entries;
      if (!text.empty()) {
        entries.push_back({.id = kEdit, .label = i18n::tr("viewer.notes.edit")});
      }
      entries.push_back({.id = kRemove, .label = i18n::tr(first ? "viewer.marks.remove" : "viewer.notes.remove-answer")});
      float x = 0.0F;
      float y = 0.0F;
      Node::mapToScene(dots, 0.0F, dots->height(), x, y);
      m_host.window->openContextMenu(std::move(entries), x, y, [this, id, text, alive = std::weak_ptr<bool>(m_alive)](std::int32_t pick) {
        if (alive.expired()) {
          return;
        }
        if (pick == kRemove) {
          m_host.remove(id);
        } else if (pick == kEdit) {
          m_editing = id;
          m_edited = text;
          m_focus = true;
          m_host.card();
        }
      }, AppWindow::ContextMenuOrigin::PopupButton);
    });
    head->addChild(std::move(menu));
    said->addChild(std::move(head));
    if (m_editing == id) {
      said->addChild(ui::input({.out = &m_field, .value = m_edited, .fontSize = Tokens::typeBody.size * s, .width = width,
                                .onChange = [this](const std::string& now) { m_edited = now; },
                                .onSubmit = [this, id, text](const std::string& now) {
                                  m_editing.reset();
                                  if (now == text || now.find_first_not_of(" \t\n") == std::string::npos) {
                                    m_host.card();
                                    return;
                                  }
                                  m_host.change({.op = preview::op::AnnotRewrite, .b = id}, {now.begin(), now.end()}, {});
                                }}));
    } else if (!text.empty()) {
      said->addChild(words(text, ColorRole::Label1, s, Tokens::typeBody.size, width, kMostLines));
    }
    return said;
  }

  std::unique_ptr<Flex> NotesView::buildCard(Renderer& renderer, const Remark& remark, float width, float most) {
    const float s = m_host.window->uiScale();
    const float pad = Tokens::spaceP12 * s;
    const float gap = Tokens::spaceP8 * s;
    const float room = width - 2.0F * pad;
    m_field = nullptr;
    auto card = ui::column({.align = FlexAlign::Stretch, .gap = gap, .padding = pad, .fill = colorSpecFromRole(ColorRole::Popover),
                            .radius = Style::scaledRadius(Tokens::radiusR12, s), .width = width});
    // A press on it is not one on the page under it.
    auto shield = std::make_unique<InputArea>();
    shield->setParticipatesInLayout(false);
    shield->setOnPress([](const InputArea::PointerData&) {});
    shield->setCursorShape(::CursorShape::Default);
    InputArea* under = shield.get();
    card->addChild(std::move(shield));
    card->setBorder(colorSpecFromRole(ColorRole::Stroke), 0.5F * s);
    auto thread = ui::column({.align = FlexAlign::Start, .gap = gap, .width = room});
    thread->addChild(buildSaid(remark, remark.id, remark.author, remark.time, remark.text, room));
    for (const Answer& answer : remark.answers) {
      thread->addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Separator), .width = room, .height = std::max(1.0F, 0.5F * s)}));
      thread->addChild(buildSaid(remark, answer.id, answer.author, answer.time, answer.text, room));
    }
    thread->layout(renderer);
    const float field = Tokens::sizeControlM * s;
    if (const float high = most - field - gap - 2.0F * pad; thread->height() > high) {
      auto scroll = ui::scrollView({.viewportPaddingH = 0.0F, .viewportPaddingV = 0.0F});
      const float all = thread->height();
      scroll->setSize(room, high);
      scroll->content()->addChild(std::move(thread));
      scroll->setScrollOffset(all); // the last answer
      card->addChild(std::move(scroll));
    } else {
      card->addChild(std::move(thread));
    }
    if (!m_editing) {
      const std::string name = m_host.author();
      const bool silent = remark.text.empty() && remark.answers.empty();
      card->addChild(ui::input({.out = &m_field, .value = m_draft,
                                .placeholder = silent          ? i18n::tr("viewer.notes.say")
                                               : name.empty() ? i18n::tr("viewer.notes.reply")
                                                              : i18n::tr("viewer.notes.reply-as", "name", name),
                                .fontSize = Tokens::typeBody.size * s, .controlHeight = field, .width = room,
                                .onChange = [this](const std::string& now) { m_draft = now; },
                                .onSubmit = [this, id = remark.id](const std::string& text) {
                                  if (const Remark* now = find(id)) {
                                    send(*now, text);
                                  }
                                }}));
    }
    card->layout(renderer); // its words set its height
    under->setSize(card->width(), card->height());
    return card;
  }

} // namespace viewer
