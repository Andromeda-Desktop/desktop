#include "points_view.h"

#include "core/deferred_call.h"
#include "core/input/key_symbols.h"
#include "i18n/i18n.h"
#include "line_ink.h"
#include "notes/note.h"
#include "notes_window.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "tokens/check.h"
#include "tokens/note.h"
#include "ui/builders.h"
#include "ui/style.h"
#include "util/string_utils.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>

namespace notes {

  using desk::notes::ListedLine;

  // Lays the cards out on every pass, as the scroll moves them.
  class PointsView::Surface final : public Node {
  public:
    explicit Surface(PointsView& owner) : m_owner(owner) {}

  protected:
    void doLayout(Renderer& renderer) override {
      m_owner.layout(renderer);
      Node::doLayout(renderer);
    }

  private:
    PointsView& m_owner;
  };

  // As tall as all the cards; an input area, so the pointer between two cards is on the cards.
  class PointsView::Canvas final : public InputArea {
  public:
    void setExtent(float width, float height) {
      if (width != m_extentWidth || height != m_extentHeight) {
        m_extentWidth = width;
        m_extentHeight = height;
        markLayoutDirty();
      }
    }

  protected:
    LayoutSize doMeasure(Renderer&, const LayoutConstraints& constraints) override {
      return constraints.constrain(LayoutSize{.width = m_extentWidth, .height = m_extentHeight});
    }
    void doLayout(Renderer&) override {}
    void doArrange(Renderer&, const LayoutRect& rect) override {
      setPosition(rect.x, rect.y);
      setSize(m_extentWidth, m_extentHeight);
    }

  private:
    float m_extentWidth = 0.0F;
    float m_extentHeight = 0.0F;
  };

  struct PointsView::Line {
    InputArea* row = nullptr;
    Box* hot = nullptr;
    std::vector<Box*> highlights;
    Label* text = nullptr;
    Box* strike = nullptr;
    InputArea* check = nullptr;
    Box* ring = nullptr;
    Glyph* tick = nullptr;
    Box* bullet = nullptr;
    Box* chipBack = nullptr;
    Label* chip = nullptr;
    std::size_t card = 0;
    std::size_t index = 0;
  };

  struct PointsView::CardNode {
    Node* root = nullptr;
    Box* back = nullptr;
    Box* dot = nullptr;
    Label* title = nullptr;
    Label* count = nullptr;
    std::vector<std::unique_ptr<Line>> lines;
    // What it shows.
    std::uint64_t version = 0;
    std::size_t card = 0;
    std::size_t first = 0;
    std::size_t end = 0;
    float width = 0.0F;
    bool bound = false;
  };

  namespace {

    float titleLine(float textScale) { return lineAtTextSize(Tokens::typeTitle3.line, textScale); }
    // A card's head grows with its title.
    float headHeight(float s, float textScale) {
      return (Tokens::spaceP48 + Tokens::spaceP4 + titleLine(textScale) - Tokens::typeTitle3.line) * s;
    }
    float rowHeight(float s, float textScale) { return noteRow(textScale) * s; }
    float tailHeight(float s) { return Tokens::spaceP16 * s; }

    std::unique_ptr<Label> text(const Tokens::Type& type, float s, ColorRole ink, FontWeight weight) {
      return ui::label({.fontSize = type.size * s,
                        .fontWeight = weight,
                        .color = colorSpecFromRole(ink),
                        .maxLines = 1,
                        .ellipsize = TextEllipsize::End});
    }

    template <typename T> T* adopt(Node& parent, std::unique_ptr<T> child) {
      return static_cast<T*>(parent.addChild(std::move(child)));
    }

  } // namespace

  PointsView::PointsView(InputDispatcher& input, Actions actions) : m_input(input), m_actions(std::move(actions)) {}

  PointsView::~PointsView() = default;

  std::unique_ptr<Node> PointsView::build(float scale) {
    const float s = scale;
    m_scale = s;
    m_pool.clear();
    m_cursor.reset();
    m_empty = -1;
    m_adding = false;
    auto root = std::make_unique<Surface>(*this);
    m_root = root.get();

    // The same plane as the page it takes the place of.
    m_plane = adopt(*root, ui::box({.fill = colorSpecFromRole(ColorRole::View)}));

    auto head = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
    head->setPadding(0.0F, Tokens::spaceP12 * s, 0.0F, Tokens::spaceP24 * s);
    m_title = adopt(*head, text(Tokens::typeTitle2, s, ColorRole::Label1, FontWeight::SemiBold));
    m_warning = adopt(*head, text(Tokens::typeFootnote, s, ColorRole::WarningText, FontWeight::Normal));
    m_warning->setFlexGrow(1.0F);
    m_head = adopt(*root, std::move(head));

    m_segmented = adopt(
        *root,
        ui::segmented({.options = std::vector<ui::SegmentedOption>{{.label = i18n::tr("notes.points.open")},
                                                                   {.label = i18n::tr("notes.points.due")},
                                                                   {.label = i18n::tr("notes.points.done")}},
                       .selectedIndex = static_cast<std::size_t>(0),
                       .scale = s,
                       .equalSegmentWidths = true,
                       .width = Tokens::componentNoteFilterWidth * s,
                       .height = Tokens::sizeControlM * s,
                       .onChange = [this](std::size_t index) {
                         const PointFilter filters[] = {PointFilter::Open, PointFilter::Due, PointFilter::Done};
                         m_actions.filter(filters[std::min<std::size_t>(index, 2)]);
                       }})
    );

    auto scroll = ui::scrollView({.contentScale = s});
    scroll->setViewportPaddingH(0.0F);
    scroll->setViewportPaddingV(0.0F);
    scroll->setOnScrollChanged([this](float) { m_root->markLocalLayoutDirty(); });
    auto canvas = std::make_unique<Canvas>();
    canvas->setOnLeave([this] { leftArea(); });
    m_canvas = adopt(*scroll->content(), std::move(canvas));
    m_scroll = adopt(*root, std::move(scroll));

    m_emptyHost = adopt(*root, ui::column({.align = FlexAlign::Stretch}));

    auto add = ui::inputArea({.focusable = true});
    add->setOnClick([this](const InputArea::PointerData&) { startAdding(); });
    add->setOnKeyDown([this](const InputArea::KeyData& key) {
      if (key.pressed && KeySymbol::isEnterOrSpace(key.sym)) {
        startAdding();
      }
    });
    auto addRow = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
    addRow->addChild(ui::glyph({.glyph = "plus", .glyphSize = Tokens::typeBody.size * s,
                                .color = colorSpecFromRole(ColorRole::Label2)}));
    auto addLabel = text(Tokens::typeBody, s, ColorRole::Label2, FontWeight::Normal);
    addLabel->setText(i18n::tr("notes.points.add"));
    addRow->addChild(std::move(addLabel));
    add->setAccessible({.role = AccessibleRole::Button, .name = i18n::tr("notes.points.add")});
    m_addRow = adopt(*add, std::move(addRow));
    m_addArea = adopt(*root, std::move(add));

    auto field = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
    m_addInput = adopt(
        *field,
        ui::input({.placeholder = i18n::tr("notes.points.add"),
                   .fontSize = Tokens::typeBody.size * s,
                   .controlHeight = Tokens::sizeControlM * s,
                   .onSubmit =
                       [this](const std::string& words) {
                         const std::string trimmed = StringUtils::trim(words);
                         // Nothing but a list mark is nothing to add either.
                         if (desk::notes::checkLine(trimmed).empty()) {
                           return;
                         }
                         m_addInput->setValue({});
                         m_actions.add(trimmed);
                       },
                   .onKeyEvent =
                       [this](std::uint32_t sym, std::uint32_t) {
                         if (!KeySymbol::isEscape(sym)) {
                           return false;
                         }
                         stopAdding();
                         return true;
                       }})
    );
    m_addInput->setFlexGrow(1.0F);
    m_addTarget = adopt(*field, ui::button({.text = std::string(),
                                            .fontSize = Tokens::typeBody.size * s,
                                            .variant = ButtonVariant::Ghost,
                                            .tooltip = i18n::tr("notes.points.choose"),
                                            .onClick = [this] { m_actions.chooseNote(m_addTarget); }}));
    m_addField = adopt(*root, std::move(field));
    showAddRow();
    return root;
  }

  void PointsView::resize(float width, float height, std::size_t columns) {
    if (m_root == nullptr) {
      return;
    }
    m_width = width;
    m_height = height;
    if (columns != m_columns) {
      m_columns = columns;
      changed();
    }
    m_root->setSize(width, height);
    m_root->markLayoutDirty();
  }

  void PointsView::show(const Content& content) {
    const bool same = m_catalogue != nullptr && content.place == m_place && content.filter == m_filter
        && content.query == m_query;
    const PointFilter filter = content.place == Place::Today ? PointFilter::Today : content.filter;
    std::vector<Card> cards = keyCards(*content.catalogue, filter, content.today, content.found);
    if (same && pointerOnCards()) {
      cards = keepPlaces(m_cards, std::move(cards), *content.catalogue);
    } else if (!same) {
      m_cursor.reset();
      if (m_scroll != nullptr) {
        m_scroll->setScrollOffset(0.0F);
      }
    }
    // Only now: the cards held in place point into the catalogue of before until here.
    m_cards = std::move(cards);
    m_catalogue = content.catalogue;
    m_place = content.place;
    m_filter = content.filter;
    m_query = content.query;
    m_today = content.today;
    m_clock = content.clock;
    if (m_cursor && *m_cursor >= lineCount()) {
      m_cursor = lineCount() == 0 ? std::nullopt : std::optional<std::size_t>(lineCount() - 1);
    }
    changed();
    if (m_root == nullptr) {
      return;
    }
    const bool today = m_place == Place::Today;
    m_title->setText(i18n::tr(today ? "notes.places.today" : "notes.places.key-points"));
    m_segmented->setSelectedIndex(m_filter == PointFilter::Due ? 1 : m_filter == PointFilter::Done ? 2 : 0);
    m_segmented->setVisible(!today);
    if (today) {
      stopAdding();
    }
    showAddRow();
    showEmpty();
  }

  void PointsView::setTarget(const std::string& title) {
    m_target = title;
    if (m_addTarget != nullptr) {
      showAddRow();
      m_root->markLayoutDirty();
    }
  }

  void PointsView::setWarning(const std::string& warning) {
    if (m_warning != nullptr) {
      m_warning->setText(warning);
      m_root->markLayoutDirty();
    }
  }

  void PointsView::changed() {
    m_places = placeCards(m_cards, m_columns, headHeight(m_scale, m_textScale), rowHeight(m_scale, m_textScale),
                          tailHeight(m_scale), Tokens::spaceP16 * m_scale);
    m_total = 0.0F;
    for (const CardPlace& place : m_places) {
      m_total = std::max(m_total, place.y + place.height);
    }
    ++m_version;
    if (m_root != nullptr) {
      m_root->markLayoutDirty();
    }
  }

  void PointsView::showAddRow() {
    // Today has no line to add one: a line added there has no day and would not show.
    const bool offered = m_place != Place::Today;
    m_addArea->setVisible(offered && !m_adding);
    m_addField->setVisible(offered && m_adding);
    m_addTarget->setVisible(!m_target.empty());
    m_addTarget->setText(m_target);
  }

  void PointsView::startAdding() {
    if (m_root == nullptr || m_place == Place::Today) {
      return;
    }
    m_adding = true;
    showAddRow();
    m_root->markLayoutDirty();
    m_input.setFocus(m_addInput->inputArea());
  }

  void PointsView::stopAdding() {
    if (!m_adding) {
      return;
    }
    m_adding = false;
    m_addInput->setValue({});
    m_input.setFocus(nullptr);
    showAddRow();
    m_root->markLayoutDirty();
  }

  void PointsView::showEmpty() {
    int kind = 0;
    if (m_cards.empty() && !m_catalogue->scanning) {
      if (!m_catalogue->readable) {
        kind = 6;
      } else if (!m_query.empty()) {
        kind = 1;
      } else if (m_place == Place::Today) {
        kind = 2;
      } else {
        kind = m_filter == PointFilter::Due ? 3 : m_filter == PointFilter::Done ? 4 : 5;
      }
    }
    if (kind == m_empty) {
      return;
    }
    m_empty = kind;
    while (!m_emptyHost->children().empty()) {
      (void)m_emptyHost->removeChild(m_emptyHost->children().front().get());
    }
    m_emptyHost->setVisible(kind != 0);
    if (kind == 0) {
      return;
    }
    const float s = m_scale;
    const auto button = [s](const char* key, std::function<void()> click) {
      return ui::button({.text = i18n::tr(key),
                         .fontSize = Tokens::typeBody.size * s,
                         .variant = ButtonVariant::Primary,
                         .onClick = std::move(click)});
    };
    ui::EmptyStateProps empty{.glyph = "notes", .title = {}, .body = {}, .action = nullptr, .scale = s};
    switch (kind) {
    case 1:
      empty.title = i18n::tr("notes.list.no-results");
      break;
    case 2:
      empty.title = i18n::tr("notes.points.none-today");
      empty.action = button("notes.points.show-all", [this] { m_actions.showAll(); });
      break;
    case 3:
      empty.title = i18n::tr("notes.points.none-due");
      empty.body = i18n::tr("notes.points.none-due-hint", "date", std::format("{:%F}", m_today));
      break;
    case 4:
      empty.title = i18n::tr("notes.points.none-done");
      break;
    case 6:
      empty.title = i18n::tr("notes.empty.unreadable");
      break;
    default:
      empty.title = i18n::tr("notes.points.none-open");
      empty.body = i18n::tr("notes.points.none-open-hint");
      empty.action = button("notes.points.add", [this] { startAdding(); });
      break;
    }
    m_emptyHost->addChild(ui::emptyState(std::move(empty)));
  }

  void PointsView::layout(Renderer& renderer) {
    const float s = m_scale;
    const float pad = Tokens::spaceP24 * s;
    const float top = NotesWindow::captionHeight() * s;
    const float control = Tokens::sizeControlM * s;
    const bool filtered = m_segmented->visible();
    const bool adds = m_place != Place::Today;
    if (m_textScale != renderer.textScale()) {
      m_textScale = renderer.textScale();
      changed();
    }

    m_plane->setPosition(0.0F, 0.0F);
    m_plane->setSize(m_width, m_height);
    m_head->setPosition(0.0F, 0.0F);
    m_head->setSize(m_width, top);
    float y = top + Tokens::spaceP4 * s;
    if (filtered) {
      m_segmented->setPosition(pad, y);
      m_segmented->setSize(Tokens::componentNoteFilterWidth * s, control);
      y += control + Tokens::spaceP12 * s;
    }
    const float bar = adds ? m_height - Tokens::spaceP16 * s - control : m_height;
    const float view = std::max(0.0F, bar - (adds ? Tokens::spaceP8 * s : 0.0F) - y);
    m_scroll->setPosition(0.0F, y);
    m_scroll->setSize(m_width, view);
    m_emptyHost->setPosition(0.0F, y);
    m_emptyHost->setSize(m_width, view);

    const float fieldWidth = std::max(0.0F, m_width - 2.0F * pad);
    m_addArea->setPosition(pad, bar);
    m_addArea->setSize(m_addRow->measure(renderer, LayoutConstraints{}).width, control);
    m_addRow->setSize(m_addArea->width(), control);
    m_addField->setPosition(pad, bar);
    m_addField->setSize(fieldWidth, control);

    buildCards(renderer);
  }

  void PointsView::buildCards(Renderer& renderer) {
    const float s = m_scale;
    const float pad = Tokens::spaceP24 * s;
    const float gap = Tokens::spaceP16 * s;
    const float above = Tokens::spaceP8 * s; // over the first cards
    const auto columns = static_cast<float>(m_columns);
    const float width = std::max(0.0F, std::floor((m_width - 2.0F * pad - gap * (columns - 1.0F)) / columns));
    m_canvas->setExtent(m_width, m_cards.empty() ? 0.0F : above + m_total + gap);

    // A card's height more than the view on each side, so a fling shows no hole.
    const float view = m_scroll->height();
    const float from = m_scroll->scrollOffset() - above - view * 0.5F;
    const float to = m_scroll->scrollOffset() - above + view * 1.5F;

    std::size_t used = 0;
    for (std::size_t card = 0; card < m_cards.size(); ++card) {
      const CardPlace& place = m_places[card];
      if (place.y + place.height < from || place.y > to) {
        continue;
      }
      const std::size_t count = m_cards[card].points.size();
      const auto lineFrom = [&](float at) {
        const float line = std::floor((at - place.y - headHeight(s, m_textScale)) / rowHeight(s, m_textScale));
        return static_cast<std::size_t>(std::clamp(line, 0.0F, static_cast<float>(count)));
      };
      const std::size_t first = lineFrom(from);
      const std::size_t end = std::min(count, lineFrom(to) + 2);
      if (used == m_pool.size()) {
        m_pool.push_back(makeCard());
      }
      CardNode& node = *m_pool[used++];
      node.root->setVisible(true);
      node.root->setPosition(pad + static_cast<float>(place.column) * (width + gap), above + place.y);
      node.root->setSize(width, place.height);
      if (!node.bound || node.version != m_version || node.card != card || node.first != first || node.end != end
          || node.width != width) {
        bind(renderer, node, card, first, end, width);
      }
    }
    for (std::size_t i = used; i < m_pool.size(); ++i) {
      m_pool[i]->root->setVisible(false);
      m_pool[i]->bound = false;
    }
  }

  std::unique_ptr<PointsView::CardNode> PointsView::makeCard() {
    const float s = m_scale;
    auto made = std::make_unique<CardNode>();
    auto root = ui::node({});
    made->back = adopt(*root, ui::box({.radius = Style::scaledRadius(Tokens::radiusR16, s)}));
    made->back->setFill(colorSpecFromRole(ColorRole::Fill1));
    made->back->setBorder(colorSpecFromRole(ColorRole::Separator), std::max(1.0F, std::round(s)));
    const float dot = Tokens::spaceP8 * s;
    made->dot = adopt(*root, ui::box({.radius = dot / 2.0F, .width = dot, .height = dot}));
    made->title = adopt(*root, text(Tokens::typeTitle3, s, ColorRole::Label1, FontWeight::SemiBold));
    made->count = adopt(*root, text(Tokens::typeFootnote, s, ColorRole::Label2, FontWeight::Normal));
    made->count->setFontFeatures("tnum");
    made->root = adopt(*m_canvas, std::move(root));
    return made;
  }

  void PointsView::makeLine(CardNode& card) {
    const float s = m_scale;
    auto line = std::make_unique<Line>();
    Line* kept = line.get();
    auto row = ui::inputArea({.cursorShape = CursorShape::Pointer});
    row->setOnClick([this, kept](const InputArea::PointerData&) {
      if (kept->card < m_cards.size() && kept->index < m_cards[kept->card].points.size()) {
        // Copies: the handler may replace the cards.
        const Card held = m_cards[kept->card];
        m_actions.open(held, *held.points[kept->index]);
      }
    });
    row->setOnEnter([kept](const InputArea::PointerData&) { kept->hot->setOpacity(1.0F); });
    row->setOnLeave([this, kept] {
      kept->hot->setOpacity(0.0F);
      leftArea();
    });
    line->hot = adopt(*row, ui::box({.radius = Style::scaledRadius(Tokens::radiusR8, s)}));
    line->hot->setFill(colorSpecFromRole(ColorRole::Fill1));
    line->hot->setOpacity(0.0F);
    line->text = adopt(*row, text(Tokens::typeReading, s, ColorRole::Label1, FontWeight::Normal));
    line->strike = adopt(*row, ui::box({}));
    line->strike->setFill(colorSpecFromRole(ColorRole::Label2));
    line->bullet = adopt(*row, ui::box({}));
    line->bullet->setFill(colorSpecFromRole(ColorRole::AccentText));
    line->chipBack = adopt(*row, ui::box({}));
    line->chip = adopt(*row, text(Tokens::typeFootnote, s, ColorRole::Label2, FontWeight::SemiBold));
    auto check = ui::inputArea({.cursorShape = CursorShape::Pointer});
    check->setOnClick([this, kept](const InputArea::PointerData&) {
      if (kept->card < m_cards.size() && kept->index < m_cards[kept->card].points.size()) {
        const Card held = m_cards[kept->card];
        m_actions.toggle(held, *held.points[kept->index]);
      }
    });
    check->setOnLeave([this] { leftArea(); });
    line->ring = adopt(*check, ui::box({}));
    line->tick = adopt(*check, ui::glyph({.glyph = "check"}));
    line->check = adopt(*row, std::move(check));
    line->row = adopt(*card.root, std::move(row));
    card.lines.push_back(std::move(line));
  }

  void PointsView::bind(
      Renderer& renderer, CardNode& node, std::size_t index, std::size_t first, std::size_t end, float width
  ) {
    const float s = m_scale;
    const float inset = Tokens::spaceP20 * s;
    const float dot = Tokens::spaceP8 * s;
    const Card& card = m_cards[index];
    node.back->setPosition(0.0F, 0.0F);
    node.back->setSize(width, m_places[index].height);

    node.count->setText(std::to_string(card.points.size()));
    node.count->measure(renderer);
    node.count->setPosition(width - inset - node.count->width(),
                            Tokens::spaceP16 * s + (titleLine(m_textScale) * s - node.count->height()) / 2.0F);
    const bool coloured = !card.note->notebook.empty();
    node.dot->setVisible(coloured);
    if (coloured) {
      node.dot->setFill(fixedColorSpec(rgbHex(notebookColour(card.note->notebook))));
    }
    const float middle = Tokens::spaceP16 * s + titleLine(m_textScale) * s / 2.0F;
    node.dot->setPosition(inset, std::round(middle - dot / 2.0F));
    const float titleX = coloured ? inset + dot + Tokens::spaceP8 * s : inset;
    node.title->setText(card.note->title);
    node.title->setMaxWidth(std::max(0.0F, width - titleX - inset - node.count->width() - Tokens::spaceP8 * s));
    node.title->measure(renderer);
    node.title->setPosition(titleX, std::round(middle - node.title->height() / 2.0F));

    while (node.lines.size() < end - first) {
      makeLine(node);
    }
    for (std::size_t i = 0; i < node.lines.size(); ++i) {
      Line& line = *node.lines[i];
      const bool used = first + i < end;
      line.row->setVisible(used);
      if (!used) {
        continue;
      }
      line.card = index;
      line.index = first + i;
      line.row->setPosition(
          0.0F,
          headHeight(s, m_textScale) - Tokens::spaceP8 * s
              + rowHeight(s, m_textScale) * static_cast<float>(line.index)
      );
      line.row->setSize(width, rowHeight(s, m_textScale));
      paintLine(renderer, line, card, line.index, width);
    }
    node.version = m_version;
    node.card = index;
    node.first = first;
    node.end = end;
    node.width = width;
    node.bound = true;
  }

  void PointsView::paintLine(Renderer& renderer, Line& line, const Card& card, std::size_t index, float width) {
    const float s = m_scale;
    const float inset = Tokens::spaceP20 * s;
    const float height = rowHeight(s, m_textScale);
    const float size = Tokens::componentCheckSize * s;
    const float textX = inset + Tokens::componentNoteIndent * s;
    const ListedLine& point = *card.points[index];
    const auto centred = [height](float tall) { return std::round((height - tall) / 2.0F); };

    std::size_t position = index;
    for (std::size_t before = 0; before < line.card; ++before) {
      position += m_cards[before].points.size();
    }
    const bool cursor = m_cursor == position;
    line.hot->setPosition(Tokens::spaceP8 * s, Tokens::spaceP2 * s);
    line.hot->setSize(width - 2.0F * Tokens::spaceP8 * s, height - 2.0F * Tokens::spaceP2 * s);
    line.hot->setFill(colorSpecFromRole(cursor ? ColorRole::Fill2 : ColorRole::Fill1));
    line.hot->setOpacity(cursor || line.row->hovered() ? 1.0F : 0.0F);

    line.check->setVisible(point.check);
    line.bullet->setVisible(!point.check && point.key);
    if (point.check) {
      line.check->setEnabled(card.note->editable);
      line.check->setPosition(inset, centred(size));
      line.check->setSize(size, size);
      paintCheck(renderer, *line.ring, *line.tick, point.done, s);
      line.check->setAccessible({.role = AccessibleRole::CheckBox, .name = point.text, .checked = point.done,
                                 .actionName = "toggle"});
    } else {
      const float mark = Tokens::componentNoteBullet * s;
      line.bullet->setPosition(inset + std::round((size - mark) / 2.0F), centred(mark));
      line.bullet->setSize(mark, mark);
      line.bullet->setRadius(Style::pillRadius(mark, mark));
    }

    float right = width - inset;
    line.chipBack->setVisible(point.when.has_value());
    line.chip->setVisible(point.when.has_value());
    if (point.when) {
      const std::string label = chipText(*point.when, m_today, m_clock);
      const float wide = chipWidth(renderer, label, s);
      const bool due = !point.done && std::chrono::sys_days(point.when->date) <= std::chrono::sys_days(m_today);
      paintChip(renderer, *line.chipBack, *line.chip, label, due, wide, s);
      right -= wide;
      line.chipBack->setPosition(right, centred(Tokens::componentNoteChipHeight * s));
      line.chip->setPosition(right + std::round((wide - line.chip->width()) / 2.0F), centred(line.chip->height()));
      right -= Tokens::componentNoteChipGap * s;
    }

    const ShownLine shown = shownLine(point);
    line.text->setText(shown.text);
    line.text->setColor(colorSpecFromRole(point.done ? ColorRole::Label2 : ColorRole::Label1));
    line.text->setMaxWidth(std::max(0.0F, right - textX));
    line.text->measure(renderer);
    line.text->setPosition(textX, centred(line.text->height()));
    line.row->setAccessible({.role = AccessibleRole::ListItem, .name = shown.text});

    std::vector<std::size_t> stops;
    for (const desk::notes::Range& range : shown.highlights) {
      stops.push_back(range.begin);
      stops.push_back(range.end);
    }
    std::vector<float> at;
    if (!stops.empty()) {
      TextFont font;
      renderer.measureTextCursorStops(shown.text, Tokens::typeReading.size * s, stops, at, font);
    }
    const float outset = Tokens::componentNoteHighlightOutset * s;
    const float tall = Tokens::componentNoteHighlightHeight * s;
    while (line.highlights.size() < shown.highlights.size()) {
      // Under the words.
      auto box = ui::box({.radius = Style::scaledRadius(Tokens::radiusR4, s)});
      line.highlights.push_back(static_cast<Box*>(line.row->insertChildAt(1, std::move(box))));
    }
    for (std::size_t i = 0; i < line.highlights.size(); ++i) {
      Box& box = *line.highlights[i];
      const bool used = i < shown.highlights.size() && 2 * i + 1 < at.size() && at[2 * i] < line.text->width();
      box.setVisible(used);
      if (used) {
        const float begin = at[2 * i];
        const float stop = std::min(at[2 * i + 1], line.text->width());
        box.setFill(highlightFill());
        box.setPosition(textX + begin - outset, centred(tall));
        box.setSize(stop - begin + 2.0F * outset, tall);
      }
    }
    const float stroke = std::max(1.0F, std::round(s));
    line.strike->setVisible(point.done);
    line.strike->setPosition(textX, centred(stroke) + stroke);
    line.strike->setSize(line.text->width(), stroke);
  }

  std::size_t PointsView::lineCount() const {
    std::size_t count = 0;
    for (const Card& card : m_cards) {
      count += card.points.size();
    }
    return count;
  }

  std::pair<std::size_t, std::size_t> PointsView::lineAt(std::size_t position) const {
    for (std::size_t card = 0; card < m_cards.size(); ++card) {
      if (position < m_cards[card].points.size()) {
        return {card, position};
      }
      position -= m_cards[card].points.size();
    }
    return {m_cards.size(), 0};
  }

  void PointsView::moveCursor(int step) {
    const std::size_t count = lineCount();
    if (count == 0) {
      return;
    }
    const std::size_t at = !m_cursor ? 0
        : step < 0                   ? (*m_cursor == 0 ? 0 : *m_cursor - 1)
                                     : std::min(*m_cursor + 1, count - 1);
    m_cursor = at;
    const auto [card, line] = lineAt(at);
    const float s = m_scale;
    // The first line brings its card's title with it.
    const float head = headHeight(s, m_textScale);
    const float row = rowHeight(s, m_textScale);
    const float top = m_places[card].y + (line == 0 ? 0.0F : head + row * static_cast<float>(line));
    const float bottom = m_places[card].y + head + row * static_cast<float>(line + 1);
    const float offset = m_scroll->scrollOffset();
    const float view = m_scroll->height();
    if (top < offset) {
      m_scroll->setScrollOffset(top);
    } else if (bottom > offset + view) {
      m_scroll->setScrollOffset(bottom - view);
    }
    ++m_version;
    m_root->markLayoutDirty();
  }

  bool PointsView::handleKey(std::uint32_t sym) {
    if (m_root == nullptr) {
      return false;
    }
    if (KeySymbol::isUp(sym) || KeySymbol::isDown(sym)) {
      moveCursor(KeySymbol::isUp(sym) ? -1 : 1);
      return true;
    }
    if (!m_cursor || !KeySymbol::isEnterOrSpace(sym)) {
      return false;
    }
    const auto [card, line] = lineAt(*m_cursor);
    if (card >= m_cards.size()) {
      return false;
    }
    const Card held = m_cards[card];
    const ListedLine& point = *held.points[line];
    if (KeySymbol::isEnter(sym)) {
      m_actions.open(held, point);
    } else if (point.check && held.note->editable) {
      m_actions.toggle(held, point);
    }
    return true;
  }

  bool PointsView::pointerOnCards() const {
    const Node* node = m_input.hoveredArea();
    while (node != nullptr && node != m_canvas) {
      node = node->parent();
    }
    return node != nullptr && m_canvas != nullptr;
  }

  void PointsView::leftArea() {
    // Leaving one area may enter the next: ask once the pointer has arrived.
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      if (!pointerOnCards() && m_catalogue != nullptr && m_root->visible()) {
        m_actions.filter(m_filter);
      }
    });
  }

} // namespace notes
