#include "flow_view.h"

#include "app/app_window.h"
#include "copy_sheet.h"
#include "core/deferred_call.h"
#include "picture_node.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <linux/input-event-codes.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace viewer {

  namespace {
    constexpr float kLetters = 17.0F;    // the usual size
    constexpr float kColumn = 36.0F;     // the widest column, in the size of its letters
    constexpr float kLineSpacing = 1.3F; // of what the font has
    constexpr float kFilePoints = 11.0F; // the usual size on a page: a figure grows with the text around it
    constexpr std::uint32_t kLargestTile = 2048;
    constexpr int kAskedAtOnce = 2;
    constexpr std::uint32_t kDoubleClick = 400;

    std::uint32_t packed(const Color& c) {
      const auto byte = [](float v) { return static_cast<std::uint32_t>(std::lround(std::clamp(v, 0.0F, 1.0F) * 255.0F)); };
      return byte(c.r) << 24U | byte(c.g) << 16U | byte(c.b) << 8U | byte(c.a);
    }
  } // namespace

  // It is as large as the text is, and places its rows itself.
  class FlowView::Canvas final : public InputArea {
  public:
    void setExtent(float width, float height) {
      m_width = width;
      m_height = height;
      setSize(width, height);
    }

  protected:
    LayoutSize doMeasure(Renderer& /*renderer*/, const LayoutConstraints& constraints) override {
      return constraints.constrain(LayoutSize{.width = m_width, .height = m_height});
    }
    void doLayout(Renderer& /*renderer*/) override {}
    void doArrange(Renderer& /*renderer*/, const LayoutRect& rect) override {
      setPosition(rect.x, rect.y);
      setSize(m_width, m_height);
    }

  private:
    float m_width = 0.0F;
    float m_height = 0.0F;
  };

  class FlowView::Pane final : public Flex {
  public:
    explicit Pane(FlowView& view) : m_view(view), m_viewAlive(view.m_alive) {
      setDirection(FlexDirection::Vertical);
      setAlign(FlexAlign::Stretch);
      setFillWidth(true);
      setFlexGrow(1.0F);
    }

  protected:
    void doLayout(Renderer& renderer) override {
      if (!m_viewAlive.expired() && m_view.m_pane == this && width() > 0.0F && height() > 0.0F) {
        m_view.lay(renderer, width(), height());
      }
      Flex::doLayout(renderer);
    }
    LayoutSize doMeasure(Renderer& /*renderer*/, const LayoutConstraints& constraints) override {
      return {.width = constraints.hasMaxWidth ? constraints.maxWidth : 0.0F, .height = constraints.hasMaxHeight ? constraints.maxHeight : 0.0F};
    }
    void doArrange(Renderer& renderer, const LayoutRect& rect) override { arrangeByLayout(renderer, rect); }

  private:
    FlowView& m_view;
    std::weak_ptr<bool> m_viewAlive; // the view can go first: its nodes stay until the pane is built again
  };

  FlowView::FlowView(Host host) : m_host(std::move(host)) {}
  FlowView::~FlowView() = default;

  float FlowView::factor(int step) {
    constexpr std::array kFactors{0.7F, 0.8F, 0.9F, 1.0F, 1.1F, 1.25F, 1.5F, 1.75F, 2.0F, 2.5F};
    static_assert(kFactors.size() == kLargest - kSmallest + 1 && kFactors[-kSmallest] == 1.0F);
    return kFactors[static_cast<std::size_t>(std::clamp(step, kSmallest, kLargest) - kSmallest)];
  }

  void FlowView::start(std::size_t page, float above, std::size_t block) {
    m_pages.resize(m_host.pages());
    m_from.reset();
    m_to.reset();
    m_goal = Goal{.page = std::min(page, m_pages.empty() ? 0 : m_pages.size() - 1), .row = block > 0 ? std::optional(block) : std::nullopt, .above = above};
    m_at = {.page = m_goal->page};
    dirty();
  }

  bool FlowView::known(std::size_t page) const {
    const auto ready = [this](std::size_t i) { return i >= m_host.pages() || (i < m_pages.size() && m_pages[i].state == Page::State::Ready); };
    return ready(page) && (ready(page + 1) || !m_pages[page].rows.empty());
  }

  void FlowView::read(std::size_t page, std::function<void()> ready) {
    m_pages.resize(m_host.pages());
    m_reading = page;
    m_read = std::move(ready);
    for (std::size_t i = page; i < std::min(page + 2, m_pages.size()); ++i) {
      ask(i);
    }
  }

  std::unique_ptr<Node> FlowView::build(float below) {
    m_below = below;
    m_pages.resize(m_host.pages());
    const auto whileAlive = [this](auto handler) {
      return [alive = std::weak_ptr<bool>(m_alive), handler = std::move(handler)](const auto&... event) {
        using Result = decltype(handler(event...));
        return alive.expired() ? Result() : handler(event...);
      };
    };
    auto pane = std::make_unique<Pane>(*this);
    m_pane = pane.get();
    auto scroll = ui::scrollView({.viewportPaddingH = 0.0F, .viewportPaddingV = 0.0F});
    scroll->setFlexGrow(1.0F);
    m_scroll = scroll.get();
    auto canvas = std::make_unique<Canvas>();
    m_canvas = canvas.get();
    m_sheet = canvas->addChild(ui::box({.fill = m_host.paper(), .participatesInLayout = false}));
    canvas->setCursorShape(::CursorShape::Text);
    canvas->setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_RIGHT}));
    canvas->setOnPress(whileAlive([this](const InputArea::PointerData& d) {
      if (d.button == BTN_LEFT) {
        onPress(d);
      }
    }));
    canvas->setOnMotion(whileAlive([this](const InputArea::PointerData& d) { onMotion(d); }));
    canvas->setOnCancel(whileAlive([this] { m_edge.reset(); }));
    canvas->setOnClick(whileAlive([this](const InputArea::PointerData& d) {
      if (d.button != BTN_RIGHT) {
        return;
      }
      const auto caret = caretAt(d.localX, d.localY);
      if (!caret) {
        return;
      }
      if (const auto chosen = m_from && m_to ? std::optional(std::minmax(*m_from, *m_to)) : std::nullopt;
          !chosen || *caret < chosen->first || *caret > chosen->second) {
        const Row& row = m_pages[caret->page].rows[caret->row];
        const auto [start, end] = row.block.kind == flowing::Kind::Figure ? std::pair<std::size_t, std::size_t>{} : flowing::wordAt(row.block.text, caret->byte);
        m_from = Caret{caret->page, caret->row, start};
        m_to = Caret{caret->page, caret->row, end};
        m_host.selected();
        repaint();
      }
      const spoken::Word* word = wordAt(*caret);
      const flowing::Block& block = m_pages[caret->page].rows[caret->row].block;
      m_host.menu(word != nullptr ? Place{word->page, word->area} : Place{block.page, block.area}, d.sceneX, d.sceneY);
    }));
    scroll->content()->addChild(std::move(canvas));
    scroll->setContentScale(m_host.window->uiScale());
    scroll->setAxisFilter(whileAlive(m_host.wheel));
    scroll->setOnScrollChanged(whileAlive([this](float offset) {
      if (m_laying || std::abs(offset - m_placed) < 1.0F) {
        return; // it goes where lay() sent it
      }
      m_placed = -1e6F;
      m_goal.reset();
      keepPlace(offset);
      if (offset < m_laid.first || offset + m_viewHeight > m_laid.second) {
        dirty();
      }
      followPointer();
      m_host.scrolled();
    }));
    pane->addChild(std::move(scroll));
    m_shown.clear();
    m_laid = {};
    if (!m_goal) {
      // The very line: a rebuild keeps what is read where it was.
      m_goal = Goal{.page = m_at.page, .row = m_at.row, .down = m_at.down};
    }
    return pane;
  }

  void FlowView::forget() {
    m_pane = nullptr;
    m_scroll = nullptr;
    m_canvas = nullptr;
    m_sheet = nullptr;
    m_shown.clear();
    m_laid = {};
  }

  void FlowView::changed() {
    ++m_run;
    m_asking = 0;
    const At at = m_at;
    m_pages.assign(m_host.pages(), {});
    m_from.reset();
    m_to.reset();
    m_at = at;
    m_at.page = std::min(at.page, m_pages.empty() ? 0 : m_pages.size() - 1);
    if (!m_goal || m_goal->page >= m_pages.size()) {
      m_goal = Goal{.page = m_at.page, .row = m_at.row, .down = m_at.down};
    }
    if (m_canvas != nullptr) {
      for (const auto& [key, shown] : m_shown) {
        (void)m_canvas->removeChild(shown.node);
      }
    }
    m_shown.clear();
    m_laid = {};
    dirty();
  }

  void FlowView::dirty() {
    if (m_pane != nullptr) {
      m_pane->markLayoutDirty();
      m_host.window->invalidate();
    }
  }

  void FlowView::repaint() {
    m_repaint = true;
    dirty();
  }

  void FlowView::relook() {
    m_laid = {};
    dirty();
  }

  void FlowView::setSize(int step) {
    if (step != m_size) {
      m_size = step;
      dirty();
    }
  }

  // --- what stands where ---

  float FlowView::letters(const flowing::Block& block) const {
    switch (block.kind) {
    case flowing::Kind::Heading: return m_em * (block.level == 1 ? 1.75F : block.level == 2 ? 1.4F : block.level == 3 ? 1.18F : 1.0F);
    case flowing::Kind::Note: return 0.84F * m_em;
    default: return m_em;
    }
  }

  float FlowView::gap(const flowing::Block* before, const flowing::Block& block) const {
    using enum flowing::Kind;
    if (before == nullptr) {
      return 0.0F;
    }
    if (block.kind == Heading) {
      return m_em * (before->kind == Heading && before->page == block.page ? 0.7F : block.level == 1 ? 2.0F : block.level == 2 ? 1.7F : 1.4F);
    }
    if (before->kind == Heading) {
      return m_em * (before->level == 1 ? 0.8F : 0.5F);
    }
    if (block.kind == Figure || before->kind == Figure) {
      return 1.1F * m_em;
    }
    if (block.kind == Note) {
      return m_em * (before->kind == Note ? 0.4F : 1.4F);
    }
    return m_em * (block.kind == Item && before->kind == Item ? 0.55F : before->kind == Note ? 1.6F : 1.05F);
  }

  TextAlign FlowView::alignOf(const flowing::Block& block) {
    if (block.align == flowing::Align::Center) {
      return TextAlign::Center;
    }
    // The text engine starts a line that runs from right to left at its right side.
    return block.align == flowing::Align::Right && !flowing::rightToLeft(block.text) ? TextAlign::End : TextAlign::Start;
  }

  TextFont FlowView::font(const Row& row) const {
    const flowing::Block& block = row.block;
    const float size = letters(block);
    const bool heading = block.kind == flowing::Kind::Heading;
    TextFont font{.weight = heading ? FontWeight::SemiBold : FontWeight::Normal, .tracking = dynamicTracking(size),
                  .lineSpacing = heading ? 1.1F : kLineSpacing};
    auto spans = std::make_shared<TextSpans>();
    for (const flowing::Span& span : block.spans) {
      spans->push_back({.first = static_cast<std::uint32_t>(span.start), .last = static_cast<std::uint32_t>(span.end), .size = size,
                        .weight = span.bold ? FontWeight::SemiBold : font.weight, .tracking = font.tracking, .italic = span.italic});
    }
    // Links in their colour. The words of one link are one span.
    const std::uint32_t link = packed(m_host.link());
    TextSpans links;
    for (const spoken::Word& word : block.words) {
      const RectF at = m_host.shown(word.page, word.area);
      if (!m_host.isLink(word.page, (at.x0 + at.x1) / 2.0F, (at.y0 + at.y1) / 2.0F)) {
        continue;
      }
      const auto start = static_cast<std::uint32_t>(word.start);
      if (!links.empty() && links.back().last + 1 >= start) {
        links.back().last = static_cast<std::uint32_t>(word.end);
      } else {
        links.push_back({.first = start, .last = static_cast<std::uint32_t>(word.end), .ink = link});
      }
    }
    spans->insert(spans->end(), links.begin(), links.end());
    if (row.indent > 0.0F) {
      spans->push_back({.first = 0, .last = 1, .hang = row.indent});
    }
    if (!spans->empty()) {
      std::ranges::stable_sort(*spans, {}, &TextSpan::first);
      font.spans = std::move(spans);
    }
    return font;
  }

  void FlowView::measure(Renderer& renderer, std::size_t index) {
    Page& page = m_pages[index];
    float y = 0.0F;
    const flowing::Block* before = nullptr;
    // A page may have nothing to say of its own.
    for (std::size_t i = index; i > 0 && before == nullptr && m_pages[i - 1].state == Page::State::Ready; --i) {
      before = m_pages[i - 1].rows.empty() ? nullptr : &m_pages[i - 1].rows.back().block;
    }
    for (Row& row : page.rows) {
      y += gap(before, row.block);
      row.y = y;
      row.bytes.clear();
      row.stops.clear();
      if (row.block.kind == flowing::Kind::Figure) {
        const RectF area = m_host.shown(row.block.page, row.block.area);
        const float wide = std::max(1.0F, area.x1 - area.x0);
        const float scale = std::min({m_width / wide, m_em / kFilePoints, static_cast<float>(kLargestTile) / m_host.window->pixelScale() / std::max(wide, area.y1 - area.y0)});
        row.height = std::max(1.0F, (area.y1 - area.y0) * scale);
        row.indent = (m_width - wide * scale) / 2.0F;
      } else {
        const float size = letters(row.block);
        const std::size_t sign = flowing::signOf(row.block);
        row.indent = 0.0F;
        if (sign > 0) {
          row.indent = renderer.measureText(row.block.text.substr(0, sign), size, {.tracking = dynamicTracking(size)}).width;
        }
        const TextMetrics text = renderer.measureText(row.block.text, size, font(row), m_width, 0, alignOf(row.block));
        row.height = std::max(1.0F, text.bottom - text.top);
        row.from = alignOf(row.block) == TextAlign::Start ? text.alignOffsetX : 0.0F;
      }
      y += row.height;
      before = &row.block;
    }
    page.height = y;
    page.measured = true;
  }

  void FlowView::needStops(Renderer& renderer, Row& row) {
    if (!row.stops.empty() || row.block.kind == flowing::Kind::Figure) {
      return;
    }
    row.bytes = flowing::stops(row.block.text, 0, row.block.text.size());
    renderer.measureTextCursorStopsWrapped(row.block.text, letters(row.block), row.bytes, m_width, row.stops, font(row));
    row.stops.resize(row.bytes.size());
    if (alignOf(row.block) == TextAlign::Start) {
      return;
    }
    // The stops are those of lines that begin at the left.
    for (std::size_t i = 0; i < row.stops.size();) {
      std::size_t end = i;
      float right = 0.0F;
      while (end < row.stops.size() && std::abs(row.stops[end].y - row.stops[i].y) < 1.0F) {
        right = std::max(right, row.stops[end++].x);
      }
      const float over = m_width - right;
      const float by = alignOf(row.block) == TextAlign::Center ? over / 2.0F : over;
      for (; i < end; ++i) {
        row.stops[i].x += by;
      }
    }
  }

  std::vector<RectF> FlowView::boxes(const Row& row, std::size_t from, std::size_t to) const {
    std::vector<RectF> out;
    for (std::size_t i = 0; i + 1 < row.stops.size(); ++i) {
      if (row.bytes[i] < from || row.bytes[i] >= to) {
        continue;
      }
      const TextCursorStop& a = row.stops[i];
      const TextCursorStop& b = row.stops[i + 1];
      if (std::abs(a.y - b.y) > 1.0F) {
        continue; // the space at the end of a line
      }
      const RectF box{std::min(a.x, b.x), a.y, std::max(a.x, b.x), a.y + a.height};
      if (!out.empty() && std::abs(out.back().y0 - box.y0) < 1.0F && box.x0 <= out.back().x1 + 1.0F && box.x1 >= out.back().x0 - 1.0F) {
        out.back().x0 = std::min(out.back().x0, box.x0);
        out.back().x1 = std::max(out.back().x1, box.x1);
      } else {
        out.push_back(box);
      }
    }
    return out;
  }

  // --- laying out ---

  void FlowView::lay(Renderer& renderer, float width, float height) {
    if (m_pages.empty()) {
      return;
    }
    m_laying = true;
    const float s = m_host.window->uiScale();
    const float em = kLetters * s * factor(m_size);
    const float text = renderer.textScale();
    const float side = std::clamp(0.06F * width, Tokens::spaceP20 * s, Tokens::spaceP40 * s + Tokens::spaceP16 * s);
    const float column = std::floor(std::min(width - 2.0F * side, kColumn * em * text));
    if (em != m_em || column != m_width || text != m_textScale || renderer.textMetricsGeneration() != m_metrics) {
      m_em = em;
      m_width = column;
      m_textScale = text;
      m_metrics = renderer.textMetricsGeneration();
      for (Page& page : m_pages) {
        page.measured = false;
      }
      m_laid = {};
    }
    m_viewHeight = height;
    m_margin = side;
    m_left = std::floor((width - column) / 2.0F);
    const float above = Tokens::spaceP40 * s; // the first line stands clear of the edge

    // Where it goes.
    float over = m_at.down;
    bool glide = false;
    if (m_goal && m_pages[m_goal->page].state == Page::State::Ready) {
      const Goal goal = *std::exchange(m_goal, std::nullopt);
      Page& page = m_pages[goal.page];
      if (!page.measured) {
        measure(renderer, goal.page);
      }
      At at{.page = goal.page};
      if (goal.area) {
        if (const auto found = find({goal.page, *goal.area})) {
          at.page = found->first.first;
          at.row = found->first.second;
          if (!m_pages[at.page].measured) {
            measure(renderer, at.page);
          }
          Row& row = m_pages[at.page].rows[at.row];
          needStops(renderer, row);
          if (const auto lines = boxes(row, found->second.first, found->second.second); !lines.empty()) {
            at.down = lines.front().y0 / row.height;
          }
        }
        over = at.down;
        glide = goal.glide;
        if (!page.rows.empty()) { // a third of the view stands above it
          at.down -= (glide ? height / 3.0F : height / 4.0F) / std::max(1.0F, m_pages[at.page].rows[at.row].height);
        }
        over = at.down;
      } else if (goal.end) {
        at.row = page.rows.empty() ? 0 : page.rows.size() - 1;
        over = 1.0F;
      } else if (goal.row) {
        at.row = std::min(*goal.row, page.rows.empty() ? 0 : page.rows.size() - 1);
        over = goal.down;
      } else if (goal.above > 0.0F) {
        while (at.row + 1 < page.rows.size() && page.rows[at.row].block.area.y1 <= goal.above) {
          ++at.row;
        }
        over = 0.0F;
      } else {
        over = 0.0F;
      }
      m_at = at;
    }
    m_at.page = std::min(m_at.page, m_pages.size() - 1);

    // The pages around the view get their height, the others a guess.
    const auto ready = [&](std::size_t i) { return m_pages[i].state == Page::State::Ready; };
    if (m_at.whole && ready(m_at.page)) { // as far down in what it turned out to be
      if (!m_pages[m_at.page].measured) {
        measure(renderer, m_at.page);
      }
      const Page& page = m_pages[m_at.page];
      const float y = m_at.down * page.height;
      m_at = {.page = m_at.page};
      while (m_at.row + 1 < page.rows.size() && page.rows[m_at.row].y + page.rows[m_at.row].height <= y) {
        ++m_at.row;
      }
      over = m_at.down = page.rows.empty() ? 0.0F : (y - page.rows[m_at.row].y) / page.rows[m_at.row].height;
    }
    float room = 2.5F * height;
    for (std::size_t i = m_at.page; i < m_pages.size() && room > 0.0F && ready(i); ++i) {
      if (!m_pages[i].measured) {
        measure(renderer, i);
      }
      // What stands above the view counts for nothing.
      room -= m_pages[i].height - (i == m_at.page && m_at.row < m_pages[i].rows.size() ? m_pages[i].rows[m_at.row].y + over * m_pages[i].rows[m_at.row].height : 0.0F);
    }
    room = 1.5F * height;
    for (std::size_t i = m_at.page; i > 0 && room > 0.0F && ready(i - 1); --i) {
      if (!m_pages[i - 1].measured) {
        measure(renderer, i - 1);
      }
      room -= m_pages[i - 1].height;
    }
    float sum = 0.0F;
    std::size_t count = 0;
    for (const Page& page : m_pages) {
      if (page.measured) {
        sum += page.height;
        ++count;
      }
    }
    const float guess = count > 0 ? std::max(0.3F * height, sum / static_cast<float>(count)) : 1.5F * height;
    float y = above;
    for (std::size_t i = 0; i < m_pages.size(); ++i) {
      m_pages[i].top = y;
      y += m_pages[i].measured ? m_pages[i].height : guess;
    }
    m_total = y + above + m_below;

    const Page& at = m_pages[m_at.page];
    float offset = at.top;
    if (at.measured && m_at.row < at.rows.size()) {
      offset += at.rows[m_at.row].y + over * at.rows[m_at.row].height;
    } else if (m_at.whole) {
      offset += over * guess;
    }
    // The top of a page has the room above it.
    if (over == 0.0F) {
      offset -= m_at.page == 0 && m_at.row == 0 ? above : 0.8F * em;
    }
    const float wanted = offset;
    // Short of it, as the pages below are not all there yet: the place to go to stays the same.
    const bool held = offset > m_total - height + 1.0F && std::ranges::any_of(m_pages.begin() + static_cast<std::ptrdiff_t>(m_at.page), m_pages.end(), [](const Page& p) { return !p.measured; });
    offset = std::clamp(offset, 0.0F, std::max(0.0F, m_total - height));

    const float paper = std::min(width, column + 2.0F * std::max(side, Tokens::spaceP40 * s + Tokens::spaceP16 * s));
    const bool narrow = width - paper < Tokens::spaceP40 * s; // the paper is all there is
    m_canvas->setExtent(width, std::max(m_total, height));
    auto* sheet = static_cast<Box*>(m_sheet);
    sheet->setFill(m_host.paper());
    sheet->setBorder(colorSpecFromRole(ColorRole::Separator), narrow ? 0.0F : std::max(1.0F, 0.5F * s));
    sheet->setPosition(narrow ? 0.0F : (width - paper) / 2.0F, 0.0F);
    sheet->setSize(narrow ? width : paper, std::max(m_total, height));
    m_margin = m_left - sheet->x();

    const float now = m_scroll->scrollOffset();
    if (glide && std::abs(offset - now) < 3.0F * height) {
      DeferredCall::callLaterIfAlive(m_alive, [this, offset] {
        if (m_scroll != nullptr) {
          m_scroll->glideTo(offset);
        }
      });
      offset = now;
    } else if (std::abs(offset - now) > 0.5F) {
      m_placed = offset;
      m_scroll->requestScrollToOffset(offset);
    }

    // The rows in view and a little beyond.
    const float from = offset - 0.75F * height;
    const float to = offset + 1.75F * height;
    const bool again = m_laid == std::pair{0.0F, 0.0F};
    std::map<Key, Shown> before = std::exchange(m_shown, {});
    for (std::size_t i = 0; i < m_pages.size(); ++i) {
      Page& page = m_pages[i];
      if (!page.measured || page.top + page.height < from) {
        continue;
      }
      if (page.top > to) {
        break;
      }
      for (std::size_t r = 0; r < page.rows.size(); ++r) {
        const Row& row = page.rows[r];
        const float top = page.top + row.y;
        if (top + row.height < from || top > to) {
          continue;
        }
        Shown shown;
        const auto it = before.find({i, r});
        const bool keep = it != before.end() && !again;
        if (keep) {
          shown = it->second;
          before.erase(it);
        } else {
          auto node = buildRow(renderer, i, r);
          shown.node = m_canvas->addChild(std::move(node));
          shown.tints = shown.node->children().front().get();
        }
        shown.node->setPosition(m_left, top);
        if (!keep || m_repaint) {
          paint(renderer, i, r, *shown.tints);
        }
        if (!keep || shown.node->layoutDirty()) {
          shown.node->layout(renderer);
        }
        m_shown.emplace(Key{i, r}, shown);
      }
    }
    for (const auto& [key, shown] : before) {
      (void)m_canvas->removeChild(shown.node);
    }
    m_repaint = false;
    m_laid = {std::max(0.0F, offset - 0.4F * height), offset + 1.4F * height};
    if (offset <= 0.0F) {
      m_laid.first = 0.0F;
    }
    if (m_laid == std::pair{0.0F, 0.0F}) {
      m_laid.second = 1.0F;
    }
    // Where it was sent is where it is. Read from the offset again it would be the page above, whose gap shows first, and
    // one further back with every layout.
    if (offset != wanted && !held) {
      keepPlace(offset);
    }
    m_laying = false;
    askNear();
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      if (m_pane != nullptr) {
        if (m_moved) {
          followPointer(); // rows came into view
        }
        m_host.scrolled();
      }
    });
  }

  std::unique_ptr<Node> FlowView::buildRow(Renderer& /*renderer*/, std::size_t p, std::size_t r) {
    Row& row = m_pages[p].rows[r];
    auto out = ui::node({.width = m_width, .height = row.height, .participatesInLayout = false});
    out->addChild(ui::node({.width = m_width, .height = row.height, .participatesInLayout = false}));
    const float s = m_host.window->uiScale();
    if (row.block.kind == flowing::Kind::Figure) {
      const float w = m_width - 2.0F * row.indent;
      auto picture = std::make_unique<PictureNode>(w, row.height, ImageFit::Stretch, 2.0F * s);
      picture->setParticipatesInLayout(false);
      picture->setPosition(row.indent, 0.0F);
      if (!row.pixels.empty()) {
        picture->show(row.pixels, row.pixelsWide, row.pixelsHigh);
      } else if (const TextureHandle whole = m_host.picture(row.block.page); whole.valid()) {
        // A large photo takes long to draw: what the page showed of it stands there meanwhile.
        const RectF area = m_host.shown(row.block.page, row.block.area);
        const PageSize size = m_host.size(row.block.page);
        const float scale = w / std::max(1.0F, area.x1 - area.x0);
        picture->stand(whole, {-area.x0 * scale, -area.y0 * scale, (size.width - area.x0) * scale, (size.height - area.y0) * scale});
      }
      out->addChild(std::move(picture));
      askFigure(p, r);
    } else {
      const TextFont look = font(row);
      auto label = ui::label({.text = row.block.text, .fontSize = letters(row.block), .fontWeight = look.weight, .color = m_host.ink(), .maxWidth = m_width,
                              .maxLines = 0, .textAlign = alignOf(row.block), .participatesInLayout = false});
      label->setLineSpacing(look.lineSpacing);
      label->setSpans(look.spans);
      label->setMinWidth(m_width);
      label->setSize(m_width, row.height);
      label->setPosition(row.from, 0.0F); // a label begins with its widest line
      out->addChild(std::move(label));
    }
    // Which page of the file this is, where the margin has room for it.
    if (row.first && m_pages.size() > 1 && m_margin >= Tokens::spaceP40 * s) {
      auto number = ui::label({.text = std::to_string(row.block.page + 1), .fontSize = Tokens::typeCaption.size * s, .color = m_host.ink(),
                               .maxLines = 1, .opacity = 0.45F, .participatesInLayout = false});
      number->setPosition(m_width + Tokens::spaceP16 * s, 0.35F * (letters(row.block) - Tokens::typeCaption.size * s));
      out->addChild(std::move(number));
    }
    return out;
  }

  void FlowView::paint(Renderer& renderer, std::size_t p, std::size_t r, Node& layer) {
    while (!layer.children().empty()) {
      (void)layer.removeChild(layer.children().front().get());
    }
    Row& row = m_pages[p].rows[r];
    const float s = m_host.window->uiScale();
    const auto put = [&](std::size_t from, std::size_t to, const ColorSpec& color, float opacity, float line = 0.0F) {
      needStops(renderer, row);
      for (const RectF& box : boxes(row, from, to)) {
        const float slack = 1.0F * s;
        if (line > 0.0F) {
          auto node = ui::box({.fill = color, .width = box.x1 - box.x0, .height = std::max(1.0F, 0.06F * (box.y1 - box.y0)), .opacity = opacity, .participatesInLayout = false});
          node->setPosition(box.x0, box.y0 + line * (box.y1 - box.y0));
          layer.addChild(std::move(node));
          continue;
        }
        auto node = ui::box({.fill = color, .radius = 3.0F * s, .width = box.x1 - box.x0 + 2.0F * slack, .height = box.y1 - box.y0, .opacity = opacity,
                             .participatesInLayout = false});
        node->setPosition(box.x0 - slack, box.y0);
        layer.addChild(std::move(node));
      }
    };
    const bool figure = row.block.kind == flowing::Kind::Figure;
    // Its words can be of two pages.
    const std::size_t last = row.block.words.empty() ? row.block.page : row.block.words.back().page;
    std::vector<std::pair<std::pair<std::size_t, std::size_t>, Tint>> over;
    for (std::size_t page = row.block.page; page <= last; ++page) {
      for (Tint& tint : m_host.tints(page)) {
        for (const RectF& area : tint.areas) {
          if (figure) {
            continue;
          }
          // The areas are of the page as it shows, the words of the page in the file.
          flowing::Block here{.text = {}, .words = {}, .spans = {}};
          std::optional<std::pair<std::size_t, std::size_t>> range;
          if (m_host.turned(page) == page) {
            range = flowing::touched(row.block, page, area, tint.what);
          } else {
            here.text = row.block.text;
            here.words = row.block.words;
            for (spoken::Word& word : here.words) {
              word.area = m_host.shown(word.page, word.area);
            }
            range = flowing::touched(here, page, area, tint.what);
          }
          if (!range) {
            continue;
          }
          if (tint.over) {
            over.emplace_back(*range, tint);
          } else {
            put(range->first, range->second, tint.color, tint.opacity, tint.line);
          }
        }
      }
    }
    for (const auto& [range, tint] : over) {
      put(range.first, range.second, tint.color, tint.opacity);
    }
    if (m_from && m_to) {
      const auto [a, b] = std::minmax(*m_from, *m_to);
      const Key key{p, r};
      if (key >= Key{a.page, a.row} && key <= Key{b.page, b.row} && a != b) {
        const std::size_t from = key == Key{a.page, a.row} ? a.byte : 0;
        const std::size_t to = key == Key{b.page, b.row} ? b.byte : row.block.text.size();
        if (figure) {
          auto node = ui::box({.fill = colorSpecFromRole(ColorRole::Accent), .radius = 4.0F * s, .width = m_width - 2.0F * row.indent + 8.0F * s,
                               .height = row.height + 8.0F * s, .opacity = 0.28F, .participatesInLayout = false});
          node->setPosition(row.indent - 4.0F * s, -4.0F * s);
          layer.addChild(std::move(node));
        } else {
          put(from, to, colorSpecFromRole(ColorRole::Accent), 0.28F);
        }
      }
    }
    layer.markLayoutDirty();
  }

  // --- what the helper reads ---

  void FlowView::askNear() {
    if (m_goal) {
      ask(m_goal->page);
    }
    float room = 3.0F * m_viewHeight;
    for (std::size_t i = m_at.page; i < m_pages.size() && room > 0.0F; ++i) {
      ask(i);
      const Page& page = m_pages[i];
      const bool here = i == m_at.page && page.measured && m_at.row < page.rows.size();
      room -= !page.measured ? 0.6F * m_viewHeight : page.height - (here ? page.rows[m_at.row].y + m_at.down * page.rows[m_at.row].height : 0.0F);
    }
    room = 1.5F * m_viewHeight;
    for (std::size_t i = m_at.page; i > 0 && room > 0.0F; --i) {
      ask(i - 1);
      room -= m_pages[i - 1].measured ? m_pages[i - 1].height : m_viewHeight;
    }
  }

  void FlowView::ask(std::size_t index) {
    preview::HelperClient* helper = m_host.helper();
    if (helper == nullptr || m_asking >= kAskedAtOnce || m_pages[index].state != Page::State::Unread) {
      return;
    }
    m_pages[index].state = Page::State::Asked;
    ++m_asking;
    m_host.near(index);
    helper->request({.op = preview::op::Flowing, .a = static_cast<std::uint32_t>(index)},
                    [this, index, run = m_run, alive = std::weak_ptr<bool>(m_alive)](const preview::HelperReply& reply) {
                      if (alive.expired() || run != m_run || index >= m_pages.size()) {
                        return;
                      }
                      --m_asking;
                      Page& page = m_pages[index];
                      page.state = Page::State::Ready;
                      std::optional<flowing::Blocks> blocks;
                      if (reply.msg.op == preview::op::FlowingReply) {
                        blocks = flowing::read(reply.data != nullptr ? reply.data->bytes() : std::span<const std::uint8_t>{}, reply.msg.b, index);
                      }
                      if (!blocks) { // it shows as it is
                        const PageSize size = m_host.size(index);
                        blocks = flowing::Blocks{{.kind = flowing::Kind::Figure, .page = index, .area = {0.0F, 0.0F, size.width, size.height}}};
                      }
                      // A sentence that began on the page before goes behind its beginning.
                      if (index > 0 && m_pages[index - 1].state == Page::State::Ready) {
                        Page& before = m_pages[index - 1];
                        flowing::Blocks held;
                        for (Row& row : before.rows) {
                          held.push_back(std::move(row.block));
                        }
                        const bool joined = flowing::join(held, *blocks);
                        for (std::size_t i = 0; i < held.size(); ++i) {
                          before.rows[i].block = std::move(held[i]);
                        }
                        if (joined) {
                          before.measured = false;
                          m_laid = {};
                        }
                      }
                      for (std::size_t i = index + 1; i < m_pages.size() && m_pages[i].measured; ++i) {
                        m_pages[i].measured = false; // the gap above it
                        m_laid = {};
                        if (!m_pages[i].rows.empty()) {
                          break;
                        }
                      }
                      for (flowing::Block& block : *blocks) {
                        page.rows.push_back({.block = std::move(block), .first = page.rows.empty()});
                      }
                      dirty();
                      if (m_read && known(m_reading)) {
                        DeferredCall::callLaterIfAlive(m_alive, std::exchange(m_read, nullptr));
                      }
                    });
  }

  void FlowView::askFigure(std::size_t p, std::size_t r) {
    Row& row = m_pages[p].rows[r];
    preview::HelperClient* helper = m_host.helper();
    const std::size_t of = row.block.page;
    const RectF area = m_host.shown(of, row.block.area);
    const PageSize size = m_host.size(of);
    const float scale = (m_width - 2.0F * row.indent) / std::max(1.0F, area.x1 - area.x0) * m_host.window->pixelScale();
    const auto wide = static_cast<std::uint32_t>(std::max(1L, std::lround(size.width * scale)));
    if (helper == nullptr || row.asked == wide) {
      return;
    }
    row.asked = wide;
    const auto px = [scale](float points) { return static_cast<std::uint32_t>(std::max(0.0F, std::round(points * scale))); };
    const std::uint32_t w = std::clamp(px(area.x1) - px(area.x0), 1U, kLargestTile);
    const std::uint32_t h = std::clamp(px(area.y1) - px(area.y0), 1U, kLargestTile);
    helper->request({.op = preview::op::RenderTile, .a = m_host.turned(of), .b = wide, .c = px(area.x0), .d = px(area.y0), .e = w << 16U | h},
                    [this, p, r, wide, w, h, run = m_run, alive = std::weak_ptr<bool>(m_alive)](const preview::HelperReply& reply) {
                      if (alive.expired() || run != m_run || p >= m_pages.size() || r >= m_pages[p].rows.size() || m_pages[p].rows[r].asked != wide) {
                        return;
                      }
                      const auto& m = reply.msg;
                      if (m.op != preview::op::Page || reply.data == nullptr || m.b != w || m.c != h || m.d < 4 * m.b
                          || static_cast<std::uint64_t>(m.d) * m.c > reply.data->bytes().size()) {
                        return;
                      }
                      Row& drawn = m_pages[p].rows[r];
                      const bool first = drawn.pixels.empty();
                      drawn.pixels.resize(static_cast<std::size_t>(w) * h * 4);
                      for (std::uint32_t y = 0; y < h; ++y) {
                        std::memcpy(drawn.pixels.data() + static_cast<std::size_t>(y) * w * 4, reply.data->bytes().data() + static_cast<std::size_t>(y) * m.d, w * 4);
                      }
                      drawn.pixelsWide = w;
                      drawn.pixelsHigh = h;
                      if (const auto it = m_shown.find({p, r}); it != m_shown.end()) {
                        PictureNode& picture = figure(it->second);
                        picture.show(drawn.pixels, w, h);
                        if (first && !picture.stands()) {
                          fadeIn(&picture);
                        }
                        it->second.node->markLayoutDirty();
                        dirty();
                      }
                    });
  }

  PictureNode& FlowView::figure(const Shown& shown) { return static_cast<PictureNode&>(*shown.node->children()[1]); }

  void FlowView::giveBack(Renderer& renderer, std::span<const TextureHandle> gone) {
    for (const auto& [key, shown] : m_shown) {
      const flowing::Block& block = m_pages[key.first].rows[key.second].block;
      if (block.kind != flowing::Kind::Figure) {
        continue;
      }
      PictureNode& picture = figure(shown);
      if (picture.stands() && std::ranges::any_of(gone, [&](const TextureHandle& one) { return one.id == picture.stands()->id; })) {
        picture.standNow(renderer, m_host.picture(block.page));
      }
    }
  }

  // --- places ---

  void FlowView::keepPlace(float offset) {
    if (m_pages.empty()) {
      return;
    }
    const float s = m_host.window->uiScale();
    // What the reader sees first, not a line that is nearly gone.
    const float line = offset + (offset > 0.0F ? 0.0F : Tokens::spaceP40 * s);
    const auto next = std::ranges::upper_bound(m_pages, line, {}, &Page::top);
    std::size_t p = next == m_pages.begin() ? 0 : static_cast<std::size_t>(next - m_pages.begin()) - 1;
    // Nothing of a page may be left on it but the gap below.
    while (p + 1 < m_pages.size() && m_pages[p].measured && m_pages[p].rows.empty()) {
      ++p;
    }
    m_at = {.page = p};
    const Page& page = m_pages[p];
    const float in = line - page.top;
    if (!page.measured) {
      const float height = (p + 1 < m_pages.size() ? m_pages[p + 1].top : m_total) - page.top;
      m_at.whole = true;
      m_at.down = std::clamp(in / std::max(1.0F, height), 0.0F, 1.0F);
      return;
    }
    if (page.rows.empty()) {
      return;
    }
    std::size_t r = 0;
    while (r + 1 < page.rows.size() && page.rows[r].y + page.rows[r].height <= in) {
      ++r;
    }
    m_at.row = r;
    m_at.down = offset <= 0.0F ? 0.0F : (in - page.rows[r].y) / page.rows[r].height;
  }

  FlowView::Place FlowView::top() const {
    if (m_at.page >= m_pages.size() || m_at.row >= m_pages[m_at.page].rows.size()) {
      return {.page = m_at.page};
    }
    const Row& row = m_pages[m_at.page].rows[m_at.row];
    // The first word of its first line in view.
    if (m_at.down > 0.0F && !row.block.words.empty()) {
      const float at = std::clamp(m_at.down, 0.0F, 1.0F) * static_cast<float>(row.block.text.size());
      for (const spoken::Word& word : row.block.words) {
        if (static_cast<float>(word.start) >= at) {
          return {word.page, word.area};
        }
      }
    }
    return {row.block.page, row.block.area};
  }

  std::optional<std::pair<FlowView::Key, std::pair<std::size_t, std::size_t>>> FlowView::find(const Place& place) const {
    // Its words can stand with those of the page before.
    std::optional<std::pair<Key, std::pair<std::size_t, std::size_t>>> close;
    float least = 1e9F;
    for (const std::size_t p : {place.page, place.page > 0 ? place.page - 1 : place.page}) {
      if (p >= m_pages.size()) {
        continue;
      }
      for (std::size_t r = 0; r < m_pages[p].rows.size(); ++r) {
        const flowing::Block& block = m_pages[p].rows[r].block;
        if (const auto range = flowing::touched(block, place.page, place.area)) {
          return std::pair{Key{p, r}, *range};
        }
        if (block.page != place.page) {
          continue;
        }
        const float away = std::max({0.0F, block.area.y0 - place.area.y0, place.area.y0 - block.area.y1});
        if (away < least) {
          least = away;
          close = std::pair{Key{p, r}, std::pair<std::size_t, std::size_t>{0, 0}};
        }
      }
    }
    return close;
  }

  bool FlowView::inView(const Place& place) const {
    const auto found = find(place);
    if (!found || m_scroll == nullptr || !m_pages[found->first.first].measured) {
      return false;
    }
    const Row& row = m_pages[found->first.first].rows[found->first.second];
    float top = m_pages[found->first.first].top + row.y;
    float bottom = top + row.height;
    if (const auto lines = boxes(row, found->second.first, found->second.second); !lines.empty()) {
      bottom = top + lines.back().y1;
      top += lines.front().y0;
    } else if (row.height > 0.5F * m_viewHeight) {
      return false;
    }
    const float at = m_scroll->scrollTarget();
    return top >= at && bottom <= at + m_viewHeight - m_below;
  }

  void FlowView::show(const Place& place, bool always) {
    if (place.page >= m_pages.size() || (!always && inView(place))) {
      return;
    }
    const bool whole = place.area.y1 <= 0.0F && place.area.y0 <= 0.0F; // the page
    m_goal = Goal{.page = place.page, .area = whole ? std::nullopt : std::optional(place.area), .glide = !whole};
    dirty();
  }

  void FlowView::turnScreen(int screens) {
    if (m_scroll != nullptr) {
      // Two lines stay, to go on from.
      m_scroll->glideTo(std::clamp(m_scroll->scrollTarget() + static_cast<float>(screens) * (m_viewHeight - m_below - 3.0F * m_em), 0.0F, m_scroll->maxScrollOffset()));
    }
  }

  void FlowView::toEnd(bool last) {
    if (m_pages.empty()) {
      return;
    }
    m_goal = Goal{.page = last ? m_pages.size() - 1 : 0, .end = last};
    dirty();
  }

  // --- the pointer ---

  std::optional<FlowView::Key> FlowView::rowAt(float y) const {
    std::optional<Key> close;
    float least = 1e9F;
    for (const auto& [key, shown] : m_shown) {
      const Page& page = m_pages[key.first];
      const Row& row = page.rows[key.second];
      const float top = page.top + row.y;
      const float away = y < top ? top - y : std::max(0.0F, y - top - row.height);
      if (away < least) {
        least = away;
        close = key;
      }
    }
    return close;
  }

  std::optional<FlowView::Caret> FlowView::caretAt(float x, float y) const {
    const auto key = rowAt(y);
    if (!key) {
      return std::nullopt;
    }
    Row& row = const_cast<Row&>(m_pages[key->first].rows[key->second]); // its stops are made when they are first needed
    Caret out{key->first, key->second, 0};
    if (row.block.kind == flowing::Kind::Figure) {
      return out;
    }
    if (row.stops.empty()) {
      m_host.window->updateInPlace([&](Renderer& renderer) { const_cast<FlowView*>(this)->needStops(renderer, row); });
    }
    const float in = y - m_pages[key->first].top - row.y;
    const float across = x - m_left;
    float line = 1e9F;
    float best = 1e9F;
    for (std::size_t i = 0; i < row.stops.size(); ++i) {
      const TextCursorStop& stop = row.stops[i];
      const float down = in < stop.y ? stop.y - in : std::max(0.0F, in - stop.y - stop.height);
      const float away = std::abs(stop.x - across);
      if (down < line - 0.5F || (down <= line + 0.5F && away < best)) {
        best = down < line - 0.5F ? away : std::min(best, away);
        line = std::min(line, down);
        out.byte = row.bytes[i];
      }
    }
    return out;
  }

  const spoken::Word* FlowView::wordAt(const Caret& caret) const {
    const flowing::Block& block = m_pages[caret.page].rows[caret.row].block;
    for (const spoken::Word& word : block.words) {
      if (caret.byte >= word.start && caret.byte <= word.end) {
        return &word;
      }
    }
    return nullptr;
  }

  void FlowView::onPress(const InputArea::PointerData& data) {
    const float x = data.localX;
    const float y = data.localY;
    const bool pressed = data.pressed;
    const std::uint32_t time = data.time;
    m_edge.reset();
    m_pointer = {data.sceneX, data.sceneY};
    if (pressed) {
      m_pressSceneY = data.sceneY;
    }
    const auto caret = caretAt(x, y);
    if (pressed) {
      m_host.window->input().setFocus(nullptr); // the keys are for the text
      if (!caret) {
        return;
      }
      const bool twice = time - m_pressTime < kDoubleClick && std::abs(x - m_pressed.first) + std::abs(y - m_pressed.second) < 8.0F;
      m_pressTime = twice ? 0 : time;
      m_pressed = {x, y};
      m_moved = twice;
      m_selecting = !twice;
      m_from = m_to = caret;
      if (twice) {
        const auto [start, end] = flowing::wordAt(m_pages[caret->page].rows[caret->row].block.text, caret->byte);
        m_from->byte = start;
        m_to->byte = end;
      }
      m_host.selected();
      repaint();
      return;
    }
    if (!std::exchange(m_selecting, false) || m_moved || !caret) {
      m_host.selected();
      return;
    }
    m_from.reset();
    m_to.reset();
    repaint();
    const Row& row = m_pages[caret->page].rows[caret->row];
    if (row.block.kind == flowing::Kind::Figure) {
      const float in = y - m_pages[caret->page].top - row.y;
      if (in >= 0.0F && in <= row.height && x - m_left >= row.indent && x - m_left <= m_width - row.indent) {
        DeferredCall::callLaterIfAlive(m_alive, [this, place = Place{row.block.page, row.block.area}] { m_host.onPage(place); });
      }
      return;
    }
    if (const spoken::Word* word = wordAt(*caret)) {
      const RectF at = m_host.shown(word->page, word->area);
      const float mx = (at.x0 + at.x1) / 2.0F;
      const float my = (at.y0 + at.y1) / 2.0F;
      if (m_host.isLink(word->page, mx, my)) {
        DeferredCall::callLaterIfAlive(m_alive, [this, page = word->page, mx, my] { m_host.follow(page, mx, my); });
      }
    }
  }

  void FlowView::selectTo(float x, float y) {
    if (std::abs(x - m_pressed.first) + std::abs(y - m_pressed.second) > 4.0F) {
      m_moved = true;
    }
    if (const auto caret = m_moved ? caretAt(x, y) : std::nullopt; caret && m_to != caret) {
      m_to = caret;
      repaint();
    }
  }

  void FlowView::followPointer() {
    if (!m_selecting || !m_from || m_canvas == nullptr) {
      return;
    }
    float x = 0.0F;
    float y = 0.0F;
    (void)Node::mapFromScene(m_canvas, m_pointer.first, m_pointer.second, x, y);
    selectTo(x, y);
  }

  void FlowView::onMotion(const InputArea::PointerData& data) {
    const float x = data.localX;
    const float y = data.localY;
    if (m_selecting) {
      m_pointer = {data.sceneX, data.sceneY};
      selectTo(x, y);
      // Beyond the edge the text comes along.
      if (m_host.window->input().pointerCaptured()) {
        m_scroll->dragSelect(m_edge, data.sceneX, data.sceneY, m_pressSceneY, m_below);
      } else {
        m_edge.reset();
      }
      return;
    }
    const auto caret = caretAt(x, y);
    if (!caret) {
      return;
    }
    const Row& row = m_pages[caret->page].rows[caret->row];
    const float in = y - m_pages[caret->page].top - row.y;
    bool press = false;
    if (in >= 0.0F && in <= row.height) {
      if (row.block.kind == flowing::Kind::Figure) {
        press = x - m_left >= row.indent && x - m_left <= m_width - row.indent;
      } else if (const spoken::Word* word = wordAt(*caret)) {
        const RectF at = m_host.shown(word->page, word->area);
        press = m_host.isLink(word->page, (at.x0 + at.x1) / 2.0F, (at.y0 + at.y1) / 2.0F);
      }
    }
    m_canvas->setCursorShape(press ? ::CursorShape::Pointer : ::CursorShape::Text);
  }

  std::string FlowView::selected() const {
    if (!m_from || !m_to || *m_from == *m_to) {
      return {};
    }
    const auto [a, b] = std::minmax(*m_from, *m_to);
    std::string out;
    for (std::size_t p = a.page; p <= b.page && p < m_pages.size(); ++p) {
      const auto& rows = m_pages[p].rows;
      for (std::size_t r = p == a.page ? a.row : 0; r < rows.size() && Key(p, r) <= Key(b.page, b.row); ++r) {
        const std::string& text = rows[r].block.text;
        const std::size_t from = Key(p, r) == Key(a.page, a.row) ? std::min(a.byte, text.size()) : 0;
        const std::size_t to = Key(p, r) == Key(b.page, b.row) && rows[r].block.kind != flowing::Kind::Figure ? std::min(b.byte, text.size()) : text.size();
        if (to > from) {
          out += out.empty() ? "" : "\n";
          out += text.substr(from, to - from);
        }
      }
    }
    return out;
  }

  std::map<std::size_t, std::vector<RectF>> FlowView::selectedAreas() const {
    std::map<std::size_t, std::vector<RectF>> out;
    if (!m_from || !m_to || *m_from == *m_to) {
      return out;
    }
    const auto [a, b] = std::minmax(*m_from, *m_to);
    std::vector<spoken::Word> words;
    for (std::size_t p = a.page; p <= b.page && p < m_pages.size(); ++p) {
      const auto& rows = m_pages[p].rows;
      for (std::size_t r = p == a.page ? a.row : 0; r < rows.size() && Key(p, r) <= Key(b.page, b.row); ++r) {
        for (const spoken::Word& word : rows[r].block.words) {
          if ((Key(p, r) != Key(a.page, a.row) || word.end > a.byte) && (Key(p, r) != Key(b.page, b.row) || word.start < b.byte)) {
            words.push_back(word);
          }
        }
      }
    }
    for (const spoken::Line& line : spoken::lines(words)) {
      out[line.page].push_back(m_host.shown(line.page, line.area));
    }
    return out;
  }

  void FlowView::selectPage() {
    if (m_at.page < m_pages.size() && !m_pages[m_at.page].rows.empty()) {
      const auto& rows = m_pages[m_at.page].rows;
      m_from = Caret{m_at.page, 0, 0};
      m_to = Caret{m_at.page, rows.size() - 1, rows.back().block.text.size()};
      m_host.selected();
      repaint();
    }
  }

  bool FlowView::clearSelection() {
    if (!m_from) {
      return false;
    }
    m_from.reset();
    m_to.reset();
    repaint();
    return true;
  }

} // namespace viewer
