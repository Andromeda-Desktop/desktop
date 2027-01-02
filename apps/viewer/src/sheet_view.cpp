#include "sheet_view.h"

#include "annotations.h"
#include "app/app_window.h"
#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "core/log.h"
#include "core/text_clipboard.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "core/input/pointer_axis.h"
#include "render/core/texture_manager.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/image.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/scrollbar.h"
#include "ui/style.h"

#include <nlohmann/json.hpp>

#include <linux/input-event-codes.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <ranges>

namespace viewer {

  using nlohmann::json;
  using sheet::Cell;
  using sheet::Range;

  namespace {
    constexpr Logger kLog("viewer");
    constexpr int kDrawnAtOnce = 2;
    constexpr float kSmallest = 0.25F;
    constexpr float kLargest = 4.0F;
    constexpr std::array kZooms{0.25F, 0.33F, 0.5F, 0.67F, 0.75F, 0.8F, 0.9F, 1.0F, 1.1F, 1.25F, 1.5F, 1.75F, 2.0F, 2.5F, 3.0F, 4.0F};
    constexpr std::chrono::milliseconds kEdgeStep{40};
    constexpr float kGrip = 4.0F; // px on each side of the line between two headings
    constexpr std::size_t kMostText = 16U << 20;
    constexpr float kFieldPad = Style::spaceSm; // what a field of several lines keeps above and below them

    std::optional<std::uint32_t> color(const json& of, const char* name) {
      const auto it = of.find(name);
      if (it == of.end() || !it->is_string()) {
        return std::nullopt;
      }
      return static_cast<std::uint32_t>(std::strtoul(it->get_ref<const std::string&>().c_str(), nullptr, 16));
    }
    Cell cell(const json& at) { return {.row = at.at(0).get<std::uint32_t>(), .column = at.at(1).get<std::uint32_t>()}; }
    Range range(const json& at) {
      return {{at.at(0).get<std::uint32_t>(), at.at(1).get<std::uint32_t>()}, {at.at(2).get<std::uint32_t>(), at.at(3).get<std::uint32_t>()}};
    }
    void say(Label* label, const std::string& text) {
      if (label != nullptr && label->text() != text) {
        label->setText(text);
      }
    }
  } // namespace

  // The grid. It places everything in it itself, each time something moved.
  class SheetView::Pane final : public InputArea {
  public:
    explicit Pane(SheetView& view) : m_view(view), m_viewAlive(view.m_alive) {
      setFlexGrow(1.0F);
      setClipChildren(true);
    }

  protected:
    void doLayout(Renderer& renderer) override {
      if (!m_viewAlive.expired() && m_view.m_pane == this && width() > 0.0F && height() > 0.0F) {
        m_view.lay(renderer, width(), height());
      }
      for (const auto& child : children()) {
        child->layout(renderer);
      }
    }
    LayoutSize doMeasure(Renderer& /*renderer*/, const LayoutConstraints& constraints) override {
      return {.width = constraints.hasMaxWidth ? constraints.maxWidth : 0.0F, .height = constraints.hasMaxHeight ? constraints.maxHeight : 0.0F};
    }

  private:
    SheetView& m_view;
    std::weak_ptr<bool> m_viewAlive;
  };

  SheetView::SheetView(Host host) : m_host(std::move(host)) {}
  SheetView::~SheetView() = default;

  // --- what goes to the helper and comes back ---

  void SheetView::start() {
    m_asks.clear();
    m_asking = m_ready = false;
    m_changing = 0;
    m_linesAsked.reset();
    ++m_run;
    m_drawing = 0;
    for (auto& [key, tile] : m_tiles) {
      tile.asked = 0;
    }
    if (m_known) { // another helper of the same workbook: it opens on the sheet the file names
      ask({{{"do", "selection.set"}, {"with", at()}}});
    } else {
      ask(json::array());
    }
  }

  // What the first change needs is worked out once everything in view is drawn.
  void SheetView::getReady() {
    if (!m_ready && m_host.helper() != nullptr) {
      m_ready = true;
      m_host.helper()->request({.op = preview::op::SheetReady}, [](const preview::HelperReply&) {});
    }
  }

  void SheetView::changedBy() { ask(json::array(), true); }

  void SheetView::ask(json commands, bool reveal) {
    m_asks.emplace_back(commands.empty() ? std::string{} : commands.dump(), reveal);
    askNext();
  }

  void SheetView::askNext() {
    if (m_asking || m_asks.empty() || m_host.helper() == nullptr) {
      return;
    }
    m_asking = true;
    const auto [body, follow] = std::move(m_asks.front());
    m_asks.pop_front();
    auto answered = [this, follow, alive = std::weak_ptr<bool>(m_alive)](const preview::HelperReply& reply) {
      if (alive.expired()) {
        return;
      }
      m_asking = false;
      take(reply, follow && m_asks.empty());
      askNext();
    };
    if (body.empty()) {
      m_host.helper()->request({.op = preview::op::Sheet}, std::move(answered));
      return;
    }
    const int fd = annot::sealedMemfd({body.begin(), body.end()});
    m_host.helper()->request({.op = preview::op::Sheet}, fd, std::move(answered));
    if (fd >= 0) {
      close(fd);
    }
  }

  void SheetView::take(const preview::HelperReply& reply, bool reveal) {
    if (reply.msg.op != preview::op::SheetReply || reply.data == nullptr) {
      return;
    }
    const auto bytes = reply.data->bytes();
    const json said = json::parse(bytes.begin(), bytes.end(), nullptr, false);
    if (said.is_discarded() || !said.contains("state") || !said["state"].is_object()) {
      kLog.warn("the sheet's state can't be read");
      return;
    }
    try {
      const json& state = said["state"];
      const std::size_t was = m_sheet;
      m_sheet = state.at("sheet").get<std::size_t>();
      m_turn = state.at("turn").get<std::uint64_t>();
      const auto lines = state.at("lines").get<std::uint64_t>();
      m_sheets.clear();
      for (const json& s : state.at("sheets")) {
        m_sheets.push_back({.name = s.at("name").get<std::string>(), .hidden = s.at("hidden").get<bool>(), .color = color(s, "color"),
                            .frozenRows = s.at("freeze").at(0).get<std::uint32_t>(), .frozenColumns = s.at("freeze").at(1).get<std::uint32_t>(),
                            .headings = s.at("headings").get<bool>(), .lastRow = s.at("used").at(0).get<std::uint32_t>(),
                            .lastColumn = s.at("used").at(1).get<std::uint32_t>(), .guarded = s.at("guarded").get<bool>()});
      }
      m_active = cell(state.at("active"));
      m_chosen.clear();
      for (const json& r : state.at("chosen")) {
        m_chosen.push_back(range(r));
      }
      m_text = state.value("text", std::string{});
      m_formula = state.value("formula", false);
      m_mark.reset();
      if (const auto it = state.find("mark"); it != state.end() && it->is_object()) {
        m_mark = Mark{.sheet = it->at("sheet").get<std::size_t>(), .range = range(it->at("range"))};
      }
      m_sum.clear();
      if (const auto it = state.find("sum"); it != state.end()) {
        const auto part = [&](const char* name, const char* words) {
          if (const auto at = it->find(name); at != it->end() && at->is_string()) {
            m_sum += (m_sum.empty() ? "" : "    ") + i18n::tr(words, "value", at->get<std::string>());
          }
        };
        part("average", "viewer.sheet.average");
        if (const auto count = it->at("count").get<std::uint64_t>(); count > 0) {
          m_sum += (m_sum.empty() ? "" : "    ") + i18n::tr("viewer.sheet.count", "value", std::to_string(count));
        }
        part("sum", "viewer.sheet.sum");
      }
      if (const auto it = state.find("looks"); it != state.end()) {
        m_looks = {.bold = it->at("bold").get<bool>(), .italic = it->at("italic").get<bool>(), .underline = it->at("underline").get<bool>(),
                   .strike = it->at("strike").get<bool>(), .wrap = it->at("wrap").get<bool>(), .merged = it->at("merged").get<bool>(),
                   .size = it->at("size").get<float>(), .font = it->at("font").get<std::string>(), .side = it->at("side").get<std::string>(),
                   .upright = it->at("upright").get<std::string>(), .format = it->at("format").get<std::string>(), .color = color(*it, "color"),
                   .fill = color(*it, "fill")};
      }
      if (lines != m_lines) {
        m_lines = lines;
        m_layouts.clear();
        m_linesAsked.reset();
      }
      if (was != m_sheet || !m_known) {
        ++m_run;
        m_drawing = 0;
        m_tiles.clear(); // their nodes go with the next layout
        for (Node* part : m_parts) {
          while (part != nullptr && !part->children().empty()) {
            (void)part->removeChild(part->children().front().get());
          }
        }
        if (m_h && m_v) {
          const auto at = m_places.contains(m_sheet) ? m_places[m_sheet] : std::pair{0.0F, 0.0F};
          m_h->setRange(0.0F, std::max(m_h->last(), at.first));
          m_v->setRange(0.0F, std::max(m_v->last(), at.second));
          m_h->jump(at.first);
          m_v->jump(at.second);
        }
      }
      m_known = true;
      if (reveal) {
        m_reveal = {m_active, true};
      }
      if (const auto it = said.find("refused"); it != said.end() && it->is_string()) {
        m_host.say(it->get<std::string>());
      }
    } catch (const json::exception& e) {
      kLog.warn("the sheet's state can't be read: {}", e.what());
      return;
    }
    askLines();
    if (m_edit == Edit::None) {
      syncBar();
    }
    fillBottom();
    m_host.changed();
    dirty();
  }

  void SheetView::askLines() {
    const std::pair wanted{m_sheet, m_lines};
    if (m_host.helper() == nullptr || m_layouts.contains(m_sheet) || m_linesAsked == wanted) {
      return;
    }
    m_linesAsked = wanted;
    m_host.helper()->request({.op = preview::op::SheetLines, .a = static_cast<std::uint32_t>(m_sheet)},
                             [this, wanted, alive = std::weak_ptr<bool>(m_alive)](const preview::HelperReply& reply) {
                               if (alive.expired() || reply.msg.op != preview::op::SheetLinesReply || reply.data == nullptr || wanted.second != m_lines) {
                                 return;
                               }
                               if (auto read = sheet::readLayout(reply.data->bytes())) {
                                 m_layouts[wanted.first] = {wanted.second, std::move(*read)};
                                 dirty();
                               }
                             });
  }

  void SheetView::goTo(std::size_t to) {
    if (to >= m_sheets.size() || to == m_sheet) {
      return;
    }
    finish();
    if (m_h && m_v) {
      m_places[m_sheet] = {m_h->offset(), m_v->offset()};
    }
    ask({{{"do", "sheet.activate"}, {"with", {{"sheet", to}}}}});
  }

  json SheetView::at() const {
    std::string all;
    for (const Range& r : m_chosen) {
      all += (all.empty() ? "" : ",") + sheet::rangeName(r);
    }
    return {{"sheet", m_sheet}, {"range", all}, {"active", sheet::cellName(m_active)}};
  }

  // `typed`: what the editor held. A mistake in it goes back to the person, in the cell it was for.
  void SheetView::change(json commands, std::optional<std::string> typed) {
    if (!commands.empty() && !commands[0].contains("at")) {
      commands[0]["at"] = at();
    }
    ++m_changing;
    m_host.change(commands.dump(), [this, typed = std::move(typed), sheet = m_sheet, chosen = m_chosen, active = m_active,
                                    alive = std::weak_ptr<bool>(m_alive)](bool made) {
      if (alive.expired()) {
        return;
      }
      --m_changing;
      if (!made && typed && m_edit == Edit::None && sheet == m_sheet) {
        m_chosen = chosen;
        m_active = active;
        ask({{{"do", "selection.set"}, {"with", at()}}});
        begin(Edit::Place, typed);
        return;
      }
      changedBy();
    });
  }

  void SheetView::change(const std::string& command, json with) { change(json::array({{{"do", command}, {"with", std::move(with)}}})); }

  void SheetView::run(const std::string& command, const std::string& with) {
    finish();
    change(command, json::parse(with, nullptr, false));
  }

  void SheetView::select(const Range& chosen, Cell active, bool more) {
    if (!more) {
      m_chosen.clear();
    }
    m_chosen.push_back(chosen);
    m_active = active;
    dirty(); // at once: what is in the cell comes a moment later
    ask({{{"do", "selection.set"}, {"with", at()}}});
  }

  void SheetView::move(int rows, int columns, bool extend, bool jump) {
    ask({{{"do", "selection.move"}, {"with", {{"dr", rows}, {"dc", columns}, {"extend", extend}, {"jump", jump}}}}}, true);
  }

  void SheetView::step(bool forward, bool across) {
    const sheet::Layout* lines = layout();
    const bool many = m_chosen.size() > 1 || (!m_chosen.empty() && lines != nullptr && lines->whole(m_active) != m_chosen.front());
    if (many) {
      ask({{{"do", "selection.next"}, {"with", {{"forward", forward}, {"byRow", across}}}}}, true);
      return;
    }
    if (across) {
      if (!m_tabStart) {
        m_tabStart = m_active.column;
      }
      move(0, forward ? 1 : -1, false, false);
      return;
    }
    // Enter after a row of Tabs goes back under where they began.
    const int back = m_tabStart ? static_cast<int>(*m_tabStart) - static_cast<int>(m_active.column) : 0;
    m_tabStart.reset();
    move(forward ? 1 : -1, back, false, false);
  }

  // --- places ---

  double SheetView::pixel() const { return std::max(0.25F, m_host.window->pixelScale()); }
  double SheetView::scale() const { return std::round(static_cast<double>(m_zoom) * m_host.window->uiScale() * pixel() * 1000.0) / 1000.0; }
  const sheet::Layout* SheetView::layout() const {
    const auto it = m_layouts.find(m_sheet);
    return it == m_layouts.end() ? nullptr : &it->second.second;
  }
  const SheetView::Sheet* SheetView::current() const { return m_sheet < m_sheets.size() ? &m_sheets[m_sheet] : nullptr; }
  double SheetView::column(std::uint32_t c) const { return std::round(layout()->columns.start(c) * scale()); }
  double SheetView::row(std::uint32_t r) const { return std::round(layout()->rows.start(r) * scale()); }
  double SheetView::scrolledX() const { return m_h ? std::round(m_h->position() * pixel()) : 0.0; }
  double SheetView::scrolledY() const { return m_v ? std::round(m_v->position() * pixel()) : 0.0; }
  float SheetView::shownX(double x, bool scrolled) const { return static_cast<float>((scrolled ? x - m_frozenX - scrolledX() : x) / pixel()); }
  float SheetView::shownY(double y, bool scrolled) const { return static_cast<float>((scrolled ? y - m_frozenY - scrolledY() : y) / pixel()); }

  std::optional<RectF> SheetView::shown(const Range& r, int part) const {
    const bool right = (part & 1) != 0;
    const bool low = (part & 2) != 0;
    const RectF box{shownX(column(r.from.column), right), shownY(row(r.from.row), low),
                    shownX(r.to.column + 1 >= sheet::kColumns ? column(r.to.column) + 1e5 : column(r.to.column + 1), right),
                    shownY(r.to.row + 1 >= sheet::kRows ? row(r.to.row) + 1e5 : row(r.to.row + 1), low)};
    const Node* node = m_parts[part];
    if (node == nullptr || box.x1 <= -4.0F || box.y1 <= -4.0F || box.x0 > node->width() + 4.0F || box.y0 > node->height() + 4.0F) {
      return std::nullopt;
    }
    // A whole column is longer than what is drawn well.
    return RectF{std::max(box.x0, -64.0F), std::max(box.y0, -64.0F), std::min(box.x1, node->width() + 64.0F), std::min(box.y1, node->height() + 64.0F)};
  }

  Cell SheetView::cellAt(float x, float y) const {
    const sheet::Layout* lines = layout();
    if (lines == nullptr) {
      return m_active;
    }
    double px = (x - m_headWide) * pixel();
    double py = (y - m_headTall) * pixel();
    px += px >= m_frozenX ? scrolledX() : 0.0;
    py += py >= m_frozenY ? scrolledY() : 0.0;
    return {.row = lines->rows.at((py + 0.5) / scale()), .column = lines->columns.at((px + 0.5) / scale())};
  }

  SheetView::Hold SheetView::holdAt(float x, float y, std::uint32_t& line) const {
    if (layout() == nullptr) {
      return Hold::None;
    }
    const float s = m_host.window->uiScale();
    const Cell c = cellAt(std::max(x, m_headWide), std::max(y, m_headTall));
    if (y < m_headTall) {
      if (x < m_headWide) {
        return Hold::None;
      }
      const bool scrolled = (x - m_headWide) * pixel() >= m_frozenX;
      const float along = x - m_headWide - (scrolled ? static_cast<float>(m_frozenX / pixel()) : 0.0F);
      if (shownX(column(c.column + 1), scrolled) - along < kGrip * s) {
        line = c.column;
        return Hold::Width;
      }
      if (c.column > 0 && along - shownX(column(c.column), scrolled) < kGrip * s) {
        line = layout()->columns.shown(c.column - 1, false);
        return Hold::Width;
      }
      line = c.column;
      return Hold::Columns;
    }
    if (x < m_headWide) {
      const bool scrolled = (y - m_headTall) * pixel() >= m_frozenY;
      const float down = y - m_headTall - (scrolled ? static_cast<float>(m_frozenY / pixel()) : 0.0F);
      if (shownY(row(c.row + 1), scrolled) - down < kGrip * s) {
        line = c.row;
        return Hold::Height;
      }
      if (c.row > 0 && down - shownY(row(c.row), scrolled) < kGrip * s) {
        line = layout()->rows.shown(c.row - 1, false);
        return Hold::Height;
      }
      line = c.row;
      return Hold::Rows;
    }
    if (m_chosen.size() == 1 && m_edit == Edit::None) {
      const Range& r = m_chosen.front();
      const bool right = (x - m_headWide) * pixel() >= m_frozenX;
      const bool low = (y - m_headTall) * pixel() >= m_frozenY;
      const float cx = m_headWide + (right ? static_cast<float>(m_frozenX / pixel()) : 0.0F) + shownX(column(r.to.column + 1), right);
      const float cy = m_headTall + (low ? static_cast<float>(m_frozenY / pixel()) : 0.0F) + shownY(row(r.to.row + 1), low);
      if (!r.wholeRows() && !r.wholeColumns() && std::abs(x - cx) < 5.0F * s && std::abs(y - cy) < 5.0F * s) {
        return Hold::Fill;
      }
    }
    return Hold::Cells;
  }

  // --- the nodes ---

  void SheetView::dirty() {
    if (m_pane != nullptr && !m_laying) {
      m_pane->markLayoutDirty();
      m_host.window->invalidate();
    }
  }

  void SheetView::forget() {
    if (m_h && m_v) {
      m_places[m_sheet] = {m_h->offset(), m_v->offset()};
    }
    m_h.reset();
    m_v.reset();
    m_pane = nullptr;
    std::ranges::fill(m_parts, nullptr);
    std::ranges::fill(m_marks, nullptr);
    std::ranges::fill(m_columnHeads, nullptr);
    std::ranges::fill(m_rowHeads, nullptr);
    std::ranges::fill(m_bars, nullptr);
    m_corner = m_freezeX = m_freezeY = m_card = nullptr;
    m_editor = m_name = m_bar = nullptr;
    m_tabs = nullptr;
    m_sumLabel = m_zoomLabel = nullptr;
    m_hold = Hold::None;
    m_edge.stop();
    for (auto& [key, tile] : m_tiles) {
      tile.node = nullptr; // its pixels went with it
      tile.turn = tile.asked = 0;
    }
    ++m_run;
    m_drawing = 0;
  }

  void SheetView::repaint() {
    ++m_run;
    m_drawing = 0;
    for (auto& [key, tile] : m_tiles) {
      tile.turn = tile.asked = 0;
    }
    dirty();
  }

  std::unique_ptr<Node> SheetView::build(float width, float height) {
    forget();
    const float s = m_host.window->uiScale();
    const auto whileAlive = [this](auto handler) {
      return [alive = std::weak_ptr<bool>(m_alive), handler = std::move(handler)](const auto&... event) {
        using Result = decltype(handler(event...));
        return alive.expired() ? Result() : handler(event...);
      };
    };
    auto root = ui::column({.align = FlexAlign::Stretch, .width = width, .height = height});

    // What is in the cell, and where it is.
    const float tall = Tokens::sizeControlS * s;
    auto line = ui::row({.align = FlexAlign::Center, .gap = Style::spaceSm * s, .paddingV = Style::spaceXs * s, .paddingH = Style::spaceSm * s});
    line->addChild(ui::input({.out = &m_name, .fontSize = Tokens::typeFootnote.size * s, .controlHeight = tall, .horizontalPadding = Style::spaceSm * s,
                              .textAlign = TextAlign::Center, .width = 96.0F * s,
                              .onSubmit = whileAlive([this](const std::string& where) {
                                ask({{{"do", "edit.goTo"}, {"with", {{"reference", where}}}}}, true);
                                focus();
                              })}));
    line->addChild(ui::label({.text = std::string("fx"), .fontSize = Tokens::typeFootnote.size * s, .color = colorSpecFromRole(ColorRole::Label3), .maxLines = 1}));
    line->addChild(ui::input({.out = &m_bar, .fontSize = Tokens::typeBody.size * s, .controlHeight = tall, .horizontalPadding = Style::spaceSm * s, .flexGrow = 1.0F,
                              .onChange = whileAlive([this](const std::string& text) {
                                if (!m_setting) {
                                  if (m_edit == Edit::None) {
                                    begin(Edit::Place, std::nullopt);
                                  }
                                  m_inBar = true;
                                  m_setting = true;
                                  m_editor->setValue(text);
                                  m_setting = false;
                                  dirty();
                                }
                              }),
                              .onKeyEvent = whileAlive([this](std::uint32_t sym, std::uint32_t modifiers) {
                                m_inBar = true;
                                if (sym == XKB_KEY_Escape) {
                                  cancel();
                                  focus();
                                  return true;
                                }
                                if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter || sym == XKB_KEY_Tab || sym == XKB_KEY_ISO_Left_Tab) {
                                  const bool used = key(sym, modifiers);
                                  focus();
                                  return used;
                                }
                                return false;
                              })}));
    root->addChild(std::move(line));

    auto pane = std::make_unique<Pane>(*this);
    m_pane = pane.get();
    pane->setCursorShape(::CursorShape::Cell);
    pane->setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_RIGHT}));
    pane->setLocksScrollAxis(true);
    pane->setOnPress(whileAlive([this](const InputArea::PointerData& d) { d.pressed ? onPress(d) : onRelease(); }));
    pane->setOnMotion(whileAlive([this](const InputArea::PointerData& d) { onMotion(d); }));
    pane->setOnCancel(whileAlive([this] { onRelease(); }));
    pane->setOnAxisHandler(whileAlive([this](const InputArea::PointerData& d) { return onAxis(d); }));
    pane->setOnAxisStop(whileAlive([this](std::uint32_t axis) { return (axis == 0 ? m_v : m_h)->fingerUp(); }));
    m_h = std::make_unique<ScrollMotion>(*pane, whileAlive([this](bool) { dirty(); }));
    m_v = std::make_unique<ScrollMotion>(*pane, whileAlive([this](bool) { dirty(); }));
    const auto at = m_places.contains(m_sheet) ? m_places[m_sheet] : std::pair{0.0F, 0.0F};
    m_h->setRange(0.0F, at.first);
    m_v->setRange(0.0F, at.second);
    m_h->place(at.first);
    m_v->place(at.second);
    const auto part = [&](Node*& out) {
      out = pane->addChild(ui::node({.participatesInLayout = false, .hitTestVisible = false, .clipChildren = true}));
    };
    pane->addChild(ui::box({.fill = fixedColorSpec(rgbHex(m_host.paper())), .participatesInLayout = false, .configure = [&](Box& b) { m_freezeX = &b; }}));
    Box* ground = std::exchange(m_freezeX, nullptr);
    ground->setSize(8192.0F, 8192.0F);
    ground->setHitTestVisible(false);
    for (int i = 0; i < 4; ++i) {
      part(m_parts[i]);
    }
    for (int i = 0; i < 4; ++i) {
      part(m_marks[i]);
    }
    for (int i = 0; i < 2; ++i) {
      part(m_columnHeads[i]);
      part(m_rowHeads[i]);
    }
    const auto box = [&](Box*& out, const ColorSpec& fill) {
      out = static_cast<Box*>(pane->addChild(ui::box({.fill = fill, .participatesInLayout = false})));
      out->setHitTestVisible(false);
    };
    box(m_corner, colorSpecFromRole(ColorRole::View));
    box(m_freezeX, colorSpecFromRole(ColorRole::Stroke));
    box(m_freezeY, colorSpecFromRole(ColorRole::Stroke));

    box(m_card, fixedColorSpec(rgbHex(m_host.paper())));
    m_card->setHitTestVisible(true);
    m_card->setBorder(colorSpecFromRole(ColorRole::Accent), 2.0F * s);
    auto editor = ui::input({.out = &m_editor, .horizontalPadding = 0.0F, .frameVisible = false, .participatesInLayout = false,
                             .onChange = whileAlive([this](const std::string& text) { typed(text); }),
                             .onKeyEvent = whileAlive([this](std::uint32_t sym, std::uint32_t modifiers) {
                               m_inBar = false;
                               return key(sym, modifiers);
                             })});
    editor->setLines(Input::Lines::NoWrap);
    editor->setTextColorOverride(rgbHex(m_host.paper() == 0xFFFFFF ? 0x000000 : 0x808080), std::nullopt);
    editor->inputArea()->setCapturesTab(true);
    m_card->setClipChildren(true);
    m_card->addChild(std::move(editor));
    for (int i = 0; i < 2; ++i) {
      auto bar = std::make_unique<Scrollbar>();
      bar->setOrientation(i == 0 ? ScrollOrientation::Horizontal : ScrollOrientation::Vertical);
      bar->setContentScale(s);
      bar->setParticipatesInLayout(false);
      bar->setOnScrollChanged(whileAlive([this, i](float offset) { (i == 0 ? m_h : m_v)->jump(offset); }));
      m_bars[i] = static_cast<Scrollbar*>(pane->addChild(std::move(bar)));
    }
    root->addChild(std::move(pane));

    auto bottom = ui::row({.align = FlexAlign::Center, .gap = Style::spaceSm * s, .paddingV = Style::spaceXs * s, .paddingH = Style::spaceSm * s});
    bottom->addChild(ui::row({.out = &m_tabs, .align = FlexAlign::Center, .gap = Style::spaceXs * s, .clipChildren = true, .flexGrow = 1.0F}));
    bottom->addChild(ui::label({.out = &m_sumLabel, .fontSize = Tokens::typeFootnote.size * s, .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1}));
    bottom->addChild(ui::button({.glyph = std::string("minus"), .name = i18n::tr("viewer.commands.zoom-out"), .controlHeight = tall, .variant = ButtonVariant::Ghost,
                                 .onClick = whileAlive([this] { zoomBy(-1); })}));
    bottom->addChild(ui::label({.out = &m_zoomLabel, .fontSize = Tokens::typeFootnote.size * s, .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1}));
    bottom->addChild(ui::button({.glyph = std::string("plus"), .name = i18n::tr("viewer.commands.zoom-in"), .controlHeight = tall, .variant = ButtonVariant::Ghost,
                                 .onClick = whileAlive([this] { zoomBy(1); })}));
    root->addChild(std::move(bottom));
    fillBottom();
    syncBar();
    DeferredCall::callLaterIfAlive(m_alive, [this] { focus(); });
    return root;
  }

  void SheetView::focus() {
    if (m_editor != nullptr && !m_editor->inputArea()->focused()) {
      m_host.window->input().setFocus(m_editor->inputArea());
    }
  }

  void SheetView::syncBar() {
    if (m_bar == nullptr) {
      return;
    }
    m_setting = true;
    if (m_bar->value() != m_text) {
      m_bar->setValue(m_text);
    }
    std::string where = sheet::cellName(m_active);
    if (const sheet::Layout* lines = layout(); m_hold != Hold::None && m_chosen.size() == 1 && lines != nullptr && lines->whole(m_active) != m_chosen.front()) {
      const Range& r = m_chosen.front();
      where = std::format("{} × {}", r.to.row - r.from.row + 1, r.to.column - r.from.column + 1);
    }
    if (m_name->value() != where) {
      m_name->setValue(where);
    }
    m_setting = false;
  }

  void SheetView::fillBottom() {
    if (m_tabs == nullptr) {
      return;
    }
    const float s = m_host.window->uiScale();
    say(m_sumLabel, m_sum);
    say(m_zoomLabel, std::format("{} %", std::lround(m_zoom * 100.0F)));
    while (!m_tabs->children().empty()) {
      (void)m_tabs->removeChild(m_tabs->children().front().get());
    }
    for (std::size_t i = 0; i < m_sheets.size(); ++i) {
      if (m_sheets[i].hidden) {
        continue;
      }
      m_tabs->addChild(ui::button({.text = m_sheets[i].name, .fontSize = Tokens::typeFootnote.size * s, .controlHeight = Tokens::sizeControlS * s, .selected = i == m_sheet,
                                   .variant = ButtonVariant::Ghost,
                                   .onClick = [this, i, alive = std::weak_ptr<bool>(m_alive)] {
                                     DeferredCall::callLaterIfAlive(alive, [this, i] {
                                       goTo(i);
                                       focus();
                                     });
                                   }}));
    }
    m_host.window->input().forgetDetached();
  }

  void SheetView::lay(Renderer& renderer, float width, float height) {
    const sheet::Layout* lines = layout();
    const Sheet* now = current();
    if (lines == nullptr || now == nullptr) {
      return;
    }
    m_laying = true;
    const float s = m_host.window->uiScale();
    const float ps = static_cast<float>(pixel());
    m_width = width;
    m_height = height;
    const auto whole = [ps](float v) { return std::round(v * ps) / ps; };
    m_headTall = now->headings ? whole(22.0F * s) : 0.0F;
    m_frozenX = now->frozenColumns > 0 ? column(now->frozenColumns) : 0.0;
    m_frozenY = now->frozenRows > 0 ? row(now->frozenRows) : 0.0;
    // The headings are as wide as the highest number in view.
    const auto lastRow = lines->rows.at((m_frozenY + scrolledY() + height * ps) / scale()) + 1;
    m_headWide = now->headings ? whole((14.0F + 7.5F * static_cast<float>(std::max<std::size_t>(2, std::to_string(lastRow).size()))) * s) : 0.0F;
    // Frozen cells leave room for the others.
    m_frozenX = std::min(m_frozenX, std::floor(std::max(0.0, (width - m_headWide) * ps * 0.8)));
    m_frozenY = std::min(m_frozenY, std::floor(std::max(0.0, (height - m_headTall) * ps * 0.8)));
    const float left = m_headWide + static_cast<float>(m_frozenX / ps);
    const float top = m_headTall + static_cast<float>(m_frozenY / ps);
    const float viewWide = std::max(1.0F, width - left);
    const float viewTall = std::max(1.0F, height - top);

    // As far as there is something and a good way more, or as far as somebody went.
    const auto extent = [&](double used, double all, float view, const ScrollMotion& motion) {
      const double more = std::max(used + view * 0.6, static_cast<double>(motion.offset()) + view);
      return static_cast<float>(std::max<double>(0.0, std::min(more, all) - view));
    };
    const double wideAll = (column(sheet::kColumns) - m_frozenX) / ps;
    const double tallAll = (row(sheet::kRows) - m_frozenY) / ps;
    m_h->setViewport(viewWide);
    m_v->setViewport(viewTall);
    float lastX = extent((column(now->lastColumn + 1) - m_frozenX) / ps, wideAll, viewWide, *m_h);
    float lastY = extent((row(now->lastRow + 1) - m_frozenY) / ps, tallAll, viewTall, *m_v);
    if (const auto to = std::exchange(m_reveal, std::nullopt)) {
      const Range cells = lines->whole(to->first);
      const auto bring = [&](ScrollMotion& motion, double from, double end, float view, float& last, double all) {
        const auto a = static_cast<float>(from / ps);
        const auto b = static_cast<float>(end / ps);
        const float at = motion.target();
        const float goal = a < at || b - a > view ? a : b > at + view ? b - view : at;
        if (goal != at) {
          last = std::min(std::max(last, goal), static_cast<float>(std::max(0.0, all - view)));
          motion.setRange(0.0F, last);
          // A step to the next cell is at once: a hand on the arrow keys is ahead of any glide.
          std::abs(goal - at) < view * 0.5F || !to->second ? motion.jump(goal) : motion.glideTo(goal);
        }
      };
      if (cells.from.column >= now->frozenColumns) {
        bring(*m_h, column(cells.from.column) - m_frozenX, column(cells.to.column + 1) - m_frozenX, viewWide, lastX, wideAll);
      }
      if (cells.from.row >= now->frozenRows) {
        bring(*m_v, row(cells.from.row) - m_frozenY, row(cells.to.row + 1) - m_frozenY, viewTall, lastY, tallAll);
      }
    }
    m_h->setRange(0.0F, lastX);
    m_v->setRange(0.0F, lastY);
    m_h->fit();
    m_v->fit();

    for (int i = 0; i < 4; ++i) {
      const bool right = (i & 1) != 0;
      const bool low = (i & 2) != 0;
      const float x = right ? left : m_headWide;
      const float y = low ? top : m_headTall;
      for (Node* node : {m_parts[i], m_marks[i]}) {
        node->setPosition(x, y);
        node->setFrameSize(std::max(0.0F, right ? viewWide : left - m_headWide), std::max(0.0F, low ? viewTall : top - m_headTall));
      }
    }
    m_freezeX->setVisible(m_frozenX > 0.0);
    m_freezeX->setPosition(left - 1.0F / ps, 0.0F);
    m_freezeX->setSize(1.0F / ps, height);
    m_freezeY->setVisible(m_frozenY > 0.0);
    m_freezeY->setPosition(0.0F, top - 1.0F / ps);
    m_freezeY->setSize(width, 1.0F / ps);
    m_corner->setSize(m_headWide, m_headTall);
    placeTiles(renderer);
    placeHeadings();
    placeMarks();
    placeEditor(renderer);
    const float thick = m_bars[0]->restThickness() + 2.0F * Style::scrollbarGap;
    m_bars[0]->setPosition(left, height - thick);
    m_bars[0]->setFrameSize(viewWide - thick, thick);
    m_bars[0]->update(viewWide, viewWide + lastX, m_h->offset());
    m_bars[1]->setPosition(width - thick, top);
    m_bars[1]->setFrameSize(thick, viewTall - thick);
    m_bars[1]->update(viewTall, viewTall + lastY, m_v->offset());
    m_laying = false;
  }

  void SheetView::placeTiles(Renderer& renderer) {
    const double ps = pixel();
    m_wanted.clear();
    std::vector<Key> ahead;
    std::map<Key, bool> keep;
    for (int part = 0; part < 4; ++part) {
      const bool right = (part & 1) != 0;
      const bool low = (part & 2) != 0;
      const Node* node = m_parts[part];
      const double wide = node->width() * ps;
      const double tall = node->height() * ps;
      if (wide < 1.0 || tall < 1.0) {
        continue;
      }
      const double x = right ? std::max(0.0, scrolledX()) : 0.0;
      const double y = low ? std::max(0.0, scrolledY()) : 0.0;
      const auto from = [](double v, std::uint32_t size) { return static_cast<std::int64_t>(std::floor(v / size)); };
      const std::int64_t x0 = from(x, kTileWide);
      const std::int64_t x1 = from(x + wide - 1.0, kTileWide);
      const std::int64_t y0 = from(y, kTileTall);
      const std::int64_t y1 = from(y + tall - 1.0, kTileTall);
      for (std::int64_t ty = std::max<std::int64_t>(0, y0 - (low ? 1 : 0)); ty <= y1 + (low ? 1 : 0); ++ty) {
        for (std::int64_t tx = std::max<std::int64_t>(0, x0); tx <= x1; ++tx) {
          const Key key{part, static_cast<std::uint32_t>(tx), static_cast<std::uint32_t>(ty)};
          keep[key] = true;
          const auto it = m_tiles.find(key);
          if (it == m_tiles.end() || (it->second.turn != m_turn && it->second.asked != m_turn)) {
            (ty >= y0 && ty <= y1 ? m_wanted : ahead).push_back(key);
          }
        }
      }
    }
    for (auto it = m_tiles.begin(); it != m_tiles.end();) {
      if (!keep.contains(it->first) && it->second.asked == 0) {
        if (it->second.node != nullptr) {
          (void)m_parts[std::get<0>(it->first)]->removeChild(it->second.node);
        }
        it = m_tiles.erase(it);
      } else {
        ++it;
      }
    }
    for (auto& [key, tile] : m_tiles) {
      const auto [part, tx, ty] = key;
      if (!tile.pixels.empty()) {
        if (tile.node == nullptr) {
          tile.node = static_cast<Image*>(m_parts[part]->addChild(ui::image({.fit = ImageFit::Stretch, .participatesInLayout = false})));
        }
        tile.node->setSourceRaw(renderer, tile.pixels.data(), tile.pixels.size(), static_cast<int>(tile.wide), static_cast<int>(tile.tall),
                                static_cast<int>(tile.wide) * 4, PixmapFormat::BGRA);
        tile.pixels = {};
      }
      if (tile.node != nullptr) {
        tile.node->setPosition(static_cast<float>((static_cast<double>(tx) * kTileWide - ((part & 1) != 0 ? scrolledX() : 0.0)) / ps),
                               static_cast<float>((static_cast<double>(ty) * kTileTall - ((part & 2) != 0 ? scrolledY() : 0.0)) / ps));
        tile.node->setSize(static_cast<float>(tile.wide / ps), static_cast<float>(tile.tall / ps));
      }
    }
    m_wanted.insert(m_wanted.end(), ahead.begin(), ahead.end());
    askTiles();
  }

  void SheetView::askTiles() {
    preview::HelperClient* helper = m_host.helper();
    while (helper != nullptr && m_drawing < kDrawnAtOnce && !m_wanted.empty()) {
      const Key key = m_wanted.front();
      m_wanted.erase(m_wanted.begin());
      const auto [part, tx, ty] = key;
      const auto x = static_cast<std::uint32_t>(tx * kTileWide + ((part & 1) != 0 ? m_frozenX : 0.0));
      const auto y = static_cast<std::uint32_t>(ty * kTileTall + ((part & 2) != 0 ? m_frozenY : 0.0));
      m_tiles[key].asked = m_turn;
      ++m_drawing;
      helper->request({.op = preview::op::SheetTile, .a = static_cast<std::uint32_t>(m_sheet), .b = x, .c = y, .d = kTileWide << 16U | kTileTall,
                       .e = static_cast<std::uint32_t>(std::lround(scale() * 1000.0))},
                      [this, key, turn = m_turn, run = m_run, alive = std::weak_ptr<bool>(m_alive)](const preview::HelperReply& reply) {
                        if (alive.expired() || run != m_run) {
                          return;
                        }
                        --m_drawing;
                        const auto it = m_tiles.find(key);
                        const auto& m = reply.msg;
                        if (it != m_tiles.end()) {
                          Tile& tile = it->second;
                          tile.turn = turn;
                          tile.asked = 0;
                          if (m.op == preview::op::Page && reply.data != nullptr && m.b > 0 && m.c > 0 && m.b <= kTileWide && m.c <= kTileTall && m.d == 4 * m.b
                              && static_cast<std::uint64_t>(m.d) * m.c <= reply.data->bytes().size()) {
                            const auto bytes = reply.data->bytes();
                            tile.pixels.assign(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(static_cast<std::size_t>(m.d) * m.c));
                            tile.wide = m.b;
                            tile.tall = m.c;
                          }
                        }
                        askTiles();
                        dirty();
                        if (m_drawing == 0) {
                          getReady();
                        }
                      });
    }
  }

  void SheetView::placeHeadings() {
    const sheet::Layout* lines = layout();
    const float s = m_host.window->uiScale();
    const float ps = static_cast<float>(pixel());
    const float size = Tokens::typeCaption.size * s;
    const auto chosen = [&](std::uint32_t line, bool columns) {
      int how = 0;
      for (const Range& r : m_chosen) {
        if (columns ? line >= r.from.column && line <= r.to.column : line >= r.from.row && line <= r.to.row) {
          how = std::max(how, (columns ? r.wholeColumns() : r.wholeRows()) ? 2 : 1);
        }
      }
      return how;
    };
    // Each heading is a box with a label and the line after it; those there are get other words.
    const auto fill = [&](Node* strip, bool columns, bool scrolled) {
      const float length = columns ? strip->width() : strip->height();
      const float across = columns ? m_headTall : m_headWide;
      std::size_t used = 0;
      if (length > 0.0F && across > 0.0F) {
        const sheet::Lines& of = columns ? lines->columns : lines->rows;
        const double begin = columns ? (scrolled ? m_frozenX + scrolledX() : 0.0) : (scrolled ? m_frozenY + scrolledY() : 0.0);
        for (std::uint32_t line = of.at(begin / scale()); line < of.count(); ++line) {
          const float a = columns ? shownX(column(line), scrolled) : shownY(row(line), scrolled);
          const float b = columns ? shownX(column(line + 1), scrolled) : shownY(row(line + 1), scrolled);
          if (a >= length) {
            break;
          }
          if (b - a < 0.5F / ps) {
            const std::uint32_t next = of.shown(line, true);
            if (next == line && of.size(line) <= 0.0F) {
              break; // none of the rest shows
            }
            line = next == line ? line : next - 1;
            continue;
          }
          if (used == strip->children().size()) {
            auto box = ui::box({.participatesInLayout = false});
            auto label = ui::label({.fontSize = size, .maxLines = 1, .textAlign = TextAlign::Center, .participatesInLayout = false});
            box->addChild(std::move(label));
            box->addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Separator), .participatesInLayout = false}));
            strip->addChild(std::move(box));
          }
          auto* box = static_cast<Box*>(strip->children()[used++].get());
          // The rectangle of a box is its own first child.
          auto* label = static_cast<Label*>(box->children()[box->children().size() - 2].get());
          auto* edge = static_cast<Box*>(box->children().back().get());
          const int how = chosen(line, columns);
          box->setVisible(true);
          box->setFill(how == 2 ? scaleAlpha(colorSpecFromRole(ColorRole::Accent), 0.35F) : how == 1 ? scaleAlpha(colorSpecFromRole(ColorRole::Accent), 0.16F)
                                                                                                     : colorSpecFromRole(ColorRole::View));
          say(label, columns ? sheet::columnName(line) : std::to_string(line + 1));
          label->setColor(colorSpecFromRole(how > 0 ? ColorRole::Label1 : ColorRole::Label2));
          box->setPosition(columns ? a : 0.0F, columns ? 0.0F : a);
          box->setSize(columns ? b - a : across, columns ? across : b - a);
          const float wide = columns ? b - a : across;
          const float tall = columns ? across : b - a;
          label->setMinWidth(wide);
          label->setMaxWidth(wide);
          label->setSize(wide, size * 1.3F);
          label->setPosition(0.0F, std::round((tall - size * 1.3F) / 2.0F));
          label->setVisible(columns ? wide > size : tall > size * 0.9F);
          edge->setPosition(columns ? wide - 1.0F / ps : 0.0F, columns ? 0.0F : tall - 1.0F / ps);
          edge->setSize(columns ? 1.0F / ps : wide, columns ? tall : 1.0F / ps);
        }
      }
      for (std::size_t i = used; i < strip->children().size(); ++i) {
        strip->children()[i]->setVisible(false);
      }
    };
    for (int i = 0; i < 2; ++i) {
      const bool scrolled = i == 1;
      m_columnHeads[i]->setPosition(m_parts[i]->x(), 0.0F);
      m_columnHeads[i]->setFrameSize(m_parts[i]->width(), m_headTall);
      fill(m_columnHeads[i], true, scrolled);
      m_rowHeads[i]->setPosition(0.0F, m_parts[2 * i]->y());
      m_rowHeads[i]->setFrameSize(m_headWide, m_parts[2 * i]->height());
      fill(m_rowHeads[i], false, scrolled);
    }
  }

  void SheetView::placeMarks() {
    const float s = m_host.window->uiScale();
    const sheet::Layout* lines = layout();
    const ColorSpec accent = colorSpecFromRole(ColorRole::Accent);
    for (int part = 0; part < 4; ++part) {
      Node* layer = m_marks[part];
      while (!layer->children().empty()) {
        (void)layer->removeChild(layer->children().front().get());
      }
      if (layer->width() <= 0.0F || layer->height() <= 0.0F) {
        continue;
      }
      const auto put = [&](const RectF& box, std::optional<ColorSpec> fill, float opacity, float line = 0.0F, const ColorSpec& ink = {}) {
        if (box.x1 <= box.x0 || box.y1 <= box.y0) {
          return;
        }
        auto node = ui::box({.fill = fill, .opacity = opacity, .participatesInLayout = false});
        if (line > 0.0F) {
          node->setBorder(ink, line);
        }
        node->setPosition(box.x0, box.y0);
        node->setSize(box.x1 - box.x0, box.y1 - box.y0);
        layer->addChild(std::move(node));
      };
      const Range at = lines->whole(m_active);
      const auto active = shown(at, part);
      for (const Range& r : m_chosen) {
        const auto box = shown(r, part);
        if (!box) {
          continue;
        }
        if (r != at) {
          // The cell that is typed in stays clear.
          if (active && r.holds(m_active)) {
            put({box->x0, box->y0, box->x1, active->y0}, accent, 0.16F);
            put({box->x0, active->y1, box->x1, box->y1}, accent, 0.16F);
            put({box->x0, active->y0, active->x0, active->y1}, accent, 0.16F);
            put({active->x1, active->y0, box->x1, active->y1}, accent, 0.16F);
          } else {
            put(*box, accent, 0.16F);
          }
        }
        if (m_chosen.size() == 1) {
          put({box->x0 - 1.0F * s, box->y0 - 1.0F * s, box->x1 + 0.5F * s, box->y1 + 0.5F * s}, std::nullopt, 1.0F, 2.0F * s, accent);
          if (!r.wholeRows() && !r.wholeColumns() && m_edit == Edit::None) {
            put({box->x1 - 4.0F * s, box->y1 - 4.0F * s, box->x1 + 3.0F * s, box->y1 + 3.0F * s}, accent, 1.0F, 1.0F * s, fixedColorSpec(rgbHex(m_host.paper())));
          }
        }
      }
      if (m_chosen.size() != 1 && active) {
        put(*active, std::nullopt, 1.0F, 2.0F * s, accent);
      }
      if (m_mark && m_mark->sheet == m_sheet) {
        if (const auto box = shown(m_mark->range, part)) {
          put(*box, std::nullopt, 0.75F, 1.5F * s, accent);
        }
      }
      if (m_fillTo) {
        if (const auto box = shown(*m_fillTo, part)) {
          put(*box, std::nullopt, 0.6F, 2.0F * s, accent);
        }
      }
      if (m_sized && m_hold == Hold::Width && (part == 2 || part == 3) && part == (m_heldLine >= current()->frozenColumns ? 3 : 2)) {
        const float x = shownX(column(m_heldLine), (part & 1) != 0) + static_cast<float>(*m_sized * scale() / pixel());
        put({x - 1.0F * s, -4096.0F, x, layer->height()}, accent, 0.8F);
      }
      if (m_sized && m_hold == Hold::Height && (part == 1 || part == 3) && part == (m_heldLine >= current()->frozenRows ? 3 : 1)) {
        const float y = shownY(row(m_heldLine), (part & 2) != 0) + static_cast<float>(*m_sized * scale() / pixel());
        put({-4096.0F, y - 1.0F * s, layer->width(), y}, accent, 0.8F);
      }
    }
  }

  void SheetView::placeEditor(Renderer& renderer) {
    const float s = m_host.window->uiScale();
    const Sheet* now = current();
    const Range at = layout()->whole(m_active);
    const bool right = m_active.column >= now->frozenColumns;
    const bool low = m_active.row >= now->frozenRows;
    const int part = (right ? 1 : 0) + (low ? 2 : 0);
    const float x = m_parts[part]->x() + shownX(column(at.from.column), right);
    const float y = m_parts[part]->y() + shownY(row(at.from.row), low);
    const float wide = shownX(column(at.to.column + 1), right) - shownX(column(at.from.column), right);
    const float tall = shownY(row(at.to.row + 1), low) - shownY(row(at.from.row), low);
    const bool open = m_edit != Edit::None;
    m_card->setOpacity(open ? 1.0F : 0.0F);
    m_card->setHitTestVisible(open);
    m_editor->setCaretShown(open && !m_inBar);
    const float size = std::max(6.0F, m_looks.size * 96.0F / 72.0F * m_zoom * s);
    const FontWeight weight = m_looks.bold ? FontWeight::Bold : FontWeight::Normal;
    m_editor->setFontSize(size);
    m_editor->setFontFamily(m_looks.font);
    m_editor->setFontWeight(weight);
    // It grows with what is typed, to the edge of the view.
    const TextFont font{.weight = weight, .family = m_looks.font};
    float needs = 0.0F;
    float rows = 0.0F;
    for (const auto part : std::views::split(std::string_view(m_editor->value()), '\n')) {
      needs = std::max(needs, renderer.measureText(std::string_view(part.begin(), part.end()), size, font).width);
      rows += 1.0F;
    }
    const float lines = std::max(1.0F, rows) * renderer.fontRowExtent(size, font);
    const float w = std::max(wide, open ? std::min(needs + 8.0F * s, std::max(wide, m_width - x - 8.0F * s)) : wide);
    const float h = std::max(tall, lines + 2.0F * s);
    // The words stay where the cell has them.
    const float top = m_looks.upright == "top" ? 1.0F * s : m_looks.upright == "bottom" ? h - lines - 1.0F * s : (h - lines) * 0.5F;
    const float frame = 2.0F * s;
    m_card->setPosition(x - frame, y - frame);
    m_card->setSize(w + 2.0F * frame, h + 2.0F * frame);
    m_editor->setPosition(frame, std::round(frame + top - kFieldPad));
    m_editor->setControlHeight(lines + 2.0F * kFieldPad + 2.0F);
    m_editor->setSize(w, lines + 2.0F * kFieldPad + 2.0F);
  }

  // --- the pointer ---

  bool SheetView::onAxis(const InputArea::PointerData& data) {
    if (!m_h || !m_v) {
      return false;
    }
    const bool sideways = (data.axis != 0) != ((m_host.window->keyboardModifiers() & KeyMod::Shift) != 0 && data.axisSource != AxisSource::Finger);
    if ((m_host.window->keyboardModifiers() & KeyMod::Ctrl) != 0) {
      if (const int steps = static_cast<int>(data.scrollSteps()); steps != 0) {
        zoomBy(-steps);
      }
      return true;
    }
    ScrollMotion& motion = sideways ? *m_h : *m_v;
    const float delta = data.scrollDelta(60.0F * m_host.window->uiScale());
    data.axisSource == AxisSource::Finger ? motion.fingerMove(delta) : motion.step(delta, data.axisLines);
    return true;
  }

  void SheetView::onPress(const InputArea::PointerData& data) {
    if (layout() == nullptr) {
      return;
    }
    const float x = data.localX;
    const float y = data.localY;
    const std::uint32_t keys = m_host.window->keyboardModifiers();
    const bool shift = (keys & KeyMod::Shift) != 0;
    const bool ctrl = (keys & KeyMod::Ctrl) != 0;
    const int count = m_clicks.press(data.time, x, y);
    std::uint32_t line = 0;
    const Hold hold = holdAt(x, y, line);
    m_pointer = {x, y};
    m_tabStart.reset();
    finish();
    focus();
    if (data.button != BTN_LEFT) {
      return;
    }
    if (hold == Hold::None) {
      if (x < m_headWide && y < m_headTall) {
        select({{0, 0}, {sheet::kRows - 1, sheet::kColumns - 1}}, cellAt(m_headWide, m_headTall));
      }
      return;
    }
    m_hold = hold;
    m_heldLine = line;
    const Cell c = cellAt(x, y);
    switch (hold) {
    case Hold::Width:
    case Hold::Height: {
      if (count == 2) {
        m_hold = Hold::None;
        const bool wide = hold == Hold::Width;
        const Range r = wide ? Range{{0, line}, {sheet::kRows - 1, line}} : Range{{line, 0}, {line, sheet::kColumns - 1}};
        change(wide ? "home.autofitColumnWidth" : "home.autofitRowHeight", {{wide ? "cols" : "rows", sheet::rangeName(r)}});
        return;
      }
      m_sized = hold == Hold::Width ? layout()->columns.size(line) : layout()->rows.size(line);
      m_grip = hold == Hold::Width ? x : y;
      break;
    }
    case Hold::Columns:
    case Hold::Rows: {
      const bool columns = hold == Hold::Columns;
      const std::uint32_t from = shift ? (columns ? m_active.column : m_active.row) : line;
      m_from = columns ? Cell{0, from} : Cell{from, 0};
      const Range r = columns ? Range{{0, std::min(from, line)}, {sheet::kRows - 1, std::max(from, line)}}
                              : Range{{std::min(from, line), 0}, {std::max(from, line), sheet::kColumns - 1}};
      select(r, shift ? m_active : columns ? Cell{layout()->rows.at(0.0), line} : Cell{line, layout()->columns.at(0.0)}, ctrl);
      break;
    }
    case Hold::Fill:
      m_fillFrom = m_chosen.front();
      m_fillTo = m_fillFrom;
      if (count == 2) {
        m_hold = Hold::None;
        m_fillTo.reset();
        change("edit.autoFill", {{"source", sheet::rangeName(m_fillFrom)}});
      }
      break;
    default:
      if (count == 2) {
        m_hold = Hold::None;
        begin(Edit::Place, std::nullopt);
        return;
      }
      if (shift) {
        m_from = m_active;
        select(layout()->whole(Range::between(m_from, c)), m_active);
      } else {
        m_from = c;
        const Range r = layout()->whole(c);
        select(r, r.from, ctrl);
      }
      break;
    }
  }

  void SheetView::onMotion(const InputArea::PointerData& data) {
    m_pointer = {data.localX, data.localY};
    if (m_hold != Hold::None) {
      drag(data.localX, data.localY);
      return;
    }
    std::uint32_t line = 0;
    const Hold hold = holdAt(data.localX, data.localY, line);
    m_pane->setCursorShape(hold == Hold::Width ? ::CursorShape::ColResize : hold == Hold::Height ? ::CursorShape::RowResize : hold == Hold::Fill ? ::CursorShape::Crosshair
                           : hold == Hold::Cells                                                   ? ::CursorShape::Cell
                                                                                                   : ::CursorShape::Default);
  }

  void SheetView::drag(float x, float y) {
    const sheet::Layout* lines = layout();
    if (lines == nullptr) {
      return;
    }
    if (m_hold == Hold::Width || m_hold == Hold::Height) {
      const bool wide = m_hold == Hold::Width;
      const float was = wide ? lines->columns.size(m_heldLine) : lines->rows.size(m_heldLine);
      m_sized = std::round(std::max(0.0F, was + static_cast<float>(((wide ? x : y) - m_grip) * pixel() / scale())));
      dirty();
      return;
    }
    // Past an edge the sheet moves along under the pointer.
    const bool out = x < m_headWide || x > m_width || y < m_headTall || y > m_height;
    if (out && !m_edge.active()) {
      m_edge.startRepeating(kEdgeStep, [this] {
        const auto [px, py] = m_pointer;
        const float dx = m_hold == Hold::Rows ? 0.0F : px > m_width ? px - m_width : px < m_headWide ? px - m_headWide : 0.0F;
        const float dy = m_hold == Hold::Columns ? 0.0F : py > m_height ? py - m_height : py < m_headTall ? py - m_headTall : 0.0F;
        if (m_hold == Hold::None || (dx == 0.0F && dy == 0.0F)) {
          m_edge.stop();
          return;
        }
        const auto go = [](ScrollMotion& motion, float by) {
          if (by != 0.0F) {
            motion.setRange(0.0F, std::max(motion.last(), motion.offset() + by));
            motion.jump(std::max(0.0F, motion.offset() + std::clamp(by, -120.0F, 120.0F)));
          }
        };
        go(*m_h, dx);
        go(*m_v, dy);
        drag(px, py);
      });
    }
    const Cell c = cellAt(std::clamp(x, m_headWide, m_width - 1.0F), std::clamp(y, m_headTall, m_height - 1.0F));
    Range r;
    if (m_hold == Hold::Columns) {
      r = {{0, std::min(m_from.column, c.column)}, {sheet::kRows - 1, std::max(m_from.column, c.column)}};
    } else if (m_hold == Hold::Rows) {
      r = {{std::min(m_from.row, c.row), 0}, {std::max(m_from.row, c.row), sheet::kColumns - 1}};
    } else if (m_hold == Hold::Fill) {
      // One way only: the one the pointer went farther.
      const Range& f = m_fillFrom;
      const auto past = [](std::uint32_t at, std::uint32_t a, std::uint32_t b) { return at < a ? a - at : at > b ? at - b : 0; };
      const std::uint32_t down = past(c.row, f.from.row, f.to.row);
      const std::uint32_t across = past(c.column, f.from.column, f.to.column);
      r = f.with(down >= across ? Range{{c.row, f.from.column}, {c.row, f.from.column}} : Range{{f.from.row, c.column}, {f.from.row, c.column}});
      if (m_fillTo != r) {
        m_fillTo = r;
        dirty();
      }
      return;
    } else {
      r = lines->whole(Range::between(m_from, c));
    }
    if (m_chosen.empty() || m_chosen.back() != r) {
      if (!m_chosen.empty()) {
        m_chosen.pop_back();
      }
      // Only the last of those that wait counts.
      while (!m_asks.empty()) {
        m_asks.pop_back();
      }
      select(r, m_active, true);
      syncBar();
    }
  }

  void SheetView::onRelease() {
    m_edge.stop();
    const Hold hold = std::exchange(m_hold, Hold::None);
    if (const auto size = std::exchange(m_sized, std::nullopt); size && (hold == Hold::Width || hold == Hold::Height)) {
      const bool wide = hold == Hold::Width;
      const float was = wide ? layout()->columns.size(m_heldLine) : layout()->rows.size(m_heldLine);
      if (std::abs(was - *size) >= 1.0F) {
        // All that are chosen take it when this is one of them.
        Range r = wide ? Range{{0, m_heldLine}, {sheet::kRows - 1, m_heldLine}} : Range{{m_heldLine, 0}, {m_heldLine, sheet::kColumns - 1}};
        for (const Range& c : m_chosen) {
          if (wide ? c.wholeColumns() && c.holds({0, m_heldLine}) : c.wholeRows() && c.holds({m_heldLine, 0})) {
            r = c;
          }
        }
        change(wide ? "home.columnWidth" : "home.rowHeight", {{wide ? "cols" : "rows", sheet::rangeName(r)}, {wide ? "width" : "height", *size}});
      }
    }
    if (const auto to = std::exchange(m_fillTo, std::nullopt); to && hold == Hold::Fill && *to != m_fillFrom) {
      change("edit.autoFill", {{"source", sheet::rangeName(m_fillFrom)}, {"target", sheet::rangeName(*to)}});
    }
    if (hold != Hold::None) {
      syncBar();
      dirty();
    }
  }

  // --- the keys and the editor ---

  bool SheetView::onKey(const KeyboardEvent& event) {
    // The editor has them while it has the focus; without it they bring it back.
    if (m_editor == nullptr || m_editor->inputArea()->focused() || (m_bar != nullptr && m_bar->inputArea()->focused())
        || (m_name != nullptr && m_name->inputArea()->focused())) {
      return false;
    }
    focus();
    return event.pressed && key(event.sym, event.modifiers);
  }

  bool SheetView::key(std::uint32_t sym, std::uint32_t modifiers) {
    const bool shift = (modifiers & KeyMod::Shift) != 0;
    const bool ctrl = (modifiers & KeyMod::Ctrl) != 0;
    const bool alt = (modifiers & KeyMod::Alt) != 0;
    const bool open = m_edit != Edit::None;
    if (m_editor != nullptr && m_editor->composing()) {
      return false;
    }
    switch (sym) {
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
      if (open && alt) {
        // A line inside the cell.
        std::string text = m_editor->value();
        const std::size_t at = std::min(m_editor->caret(), text.size());
        text.insert(at, "\n");
        m_setting = true;
        m_editor->setValue(text);
        m_editor->selectRange(at + 1, at + 1);
        m_setting = false;
        dirty();
        return true;
      }
      if (open) {
        ctrl ? commit(0, 0, true) : commit(shift ? -1 : 1, 0);
      } else {
        step(!shift, false);
      }
      return true;
    case XKB_KEY_Tab:
    case XKB_KEY_ISO_Left_Tab:
      open ? commit(0, shift || sym == XKB_KEY_ISO_Left_Tab ? -1 : 1) : step(!shift && sym == XKB_KEY_Tab, true);
      return true;
    case XKB_KEY_Escape:
      if (open) {
        cancel();
        return true;
      }
      if (m_mark) {
        ask({{{"do", "edit.clearClipboard"}}});
        return true;
      }
      return false;
    default: break;
    }
    if (m_edit == Edit::Place) {
      if (sym == XKB_KEY_F2) {
        m_edit = Edit::Type;
        return true;
      }
      return false;
    }
    const int page = [&] {
      const sheet::Layout* lines = layout();
      if (lines == nullptr) {
        return 20;
      }
      const double top = m_frozenY + scrolledY();
      const auto first = lines->rows.at(top / scale());
      const auto last = lines->rows.at((top + (m_height - m_headTall) * pixel() - m_frozenY) / scale());
      return std::max(1, static_cast<int>(last - first) - 1);
    }();
    int rows = 0;
    int columns = 0;
    switch (sym) {
    case XKB_KEY_Left:
    case XKB_KEY_KP_Left: columns = -1; break;
    case XKB_KEY_Right:
    case XKB_KEY_KP_Right: columns = 1; break;
    case XKB_KEY_Up:
    case XKB_KEY_KP_Up: rows = -1; break;
    case XKB_KEY_Down:
    case XKB_KEY_KP_Down: rows = 1; break;
    case XKB_KEY_Page_Up:
    case XKB_KEY_KP_Page_Up: rows = -page; break;
    case XKB_KEY_Page_Down:
    case XKB_KEY_KP_Page_Down: rows = page; break;
    default: break;
    }
    if (rows != 0 || columns != 0) {
      if (ctrl && std::abs(rows) > 1) {
        ask({{{"do", rows > 0 ? "sheet.next" : "sheet.previous"}}});
        return true;
      }
      if (open) {
        commit(rows, columns);
        return true;
      }
      m_tabStart.reset();
      move(rows, columns, shift, ctrl);
      return true;
    }
    if (open) {
      if (sym == XKB_KEY_F2) {
        m_edit = Edit::Place;
        return true;
      }
      return false;
    }
    if (sym == XKB_KEY_Home || sym == XKB_KEY_KP_Home) {
      const Sheet* now = current();
      const Cell to{ctrl && now != nullptr ? now->frozenRows : m_active.row, now != nullptr ? now->frozenColumns : 0};
      select(shift ? Range::between(m_active, to) : Range{to, to}, shift ? m_active : to);
      m_reveal = {to, true};
      return true;
    }
    if (sym == XKB_KEY_End || sym == XKB_KEY_KP_End) {
      const Sheet* now = current();
      const Cell to{ctrl && now != nullptr ? now->lastRow : m_active.row, now != nullptr ? now->lastColumn : 0};
      select(shift ? Range::between(m_active, to) : Range{to, to}, shift ? m_active : to);
      m_reveal = {to, true};
      return true;
    }
    if (ctrl && !alt) {
      switch (sym) {
      case XKB_KEY_c: copy(); return true;
      case XKB_KEY_x: copy(true); return true;
      case XKB_KEY_v: paste(); return true;
      case XKB_KEY_a: selectAll(); return true;
      case XKB_KEY_z: m_host.history(shift); return true;
      case XKB_KEY_Z:
      case XKB_KEY_y: m_host.history(true); return true;
      case XKB_KEY_b: change("home.bold", json::object()); return true;
      case XKB_KEY_i: change("home.italic", json::object()); return true;
      case XKB_KEY_u: change("home.underline", json::object()); return true;
      case XKB_KEY_d: change("edit.fillDown", json::object()); return true;
      case XKB_KEY_r: change("edit.fillRight", json::object()); return true;
      case XKB_KEY_space: ask({{{"do", "selection.column"}}}); return true;
      default: return false;
      }
    }
    switch (sym) {
    case XKB_KEY_Delete:
    case XKB_KEY_KP_Delete: change("edit.clearContents", json::object()); return true;
    case XKB_KEY_BackSpace: begin(Edit::Type, std::string{}); return true;
    case XKB_KEY_F2: begin(Edit::Place, std::nullopt); return true;
    case XKB_KEY_space:
      if (shift) {
        ask({{{"do", "selection.row"}}});
        return true;
      }
      return false;
    case XKB_KEY_equal:
      if (alt) {
        change("formulas.autoSum", json::object());
        return true;
      }
      return false;
    default: return false;
    }
  }

  void SheetView::begin(Edit how, std::optional<std::string> text) {
    if (m_editor == nullptr) {
      return;
    }
    m_edit = how;
    m_inBar = false;
    m_setting = true;
    m_editor->setValue(text.value_or(m_text));
    m_editor->selectRange(m_editor->value().size(), m_editor->value().size());
    m_bar->setValue(m_editor->value());
    m_setting = false;
    m_reveal = {m_active, false};
    dirty();
  }

  void SheetView::typed(const std::string& text) {
    if (m_setting) {
      return;
    }
    if (m_edit == Edit::None) {
      m_edit = Edit::Type; // what came first is in it already
      m_reveal = {m_active, false};
    }
    m_setting = true;
    m_bar->setValue(text);
    m_setting = false;
    dirty();
  }

  void SheetView::commit(int rows, int columns, bool everywhere) {
    const std::string text = m_editor->value();
    const bool other = text != m_text;
    m_edit = Edit::None;
    m_setting = true;
    m_editor->setValue("");
    m_setting = false;
    if (other || everywhere) {
      change(json::array({{{"do", everywhere ? "range.fill" : "cell.set"}, {"with", {{"input", text}}}}}), text);
    }
    if (rows != 0 || columns != 0) {
      std::abs(rows) + std::abs(columns) == 1 && (rows == 0 || columns == 0) ? step(rows + columns > 0, columns != 0) : move(rows, columns, false, false);
    }
    syncBar();
    dirty();
  }

  void SheetView::finish() {
    if (m_edit != Edit::None) {
      commit(0, 0);
    }
  }

  void SheetView::cancel() {
    m_edit = Edit::None;
    m_setting = true;
    if (m_editor != nullptr) {
      m_editor->setValue("");
    }
    m_setting = false;
    syncBar();
    dirty();
  }

  void SheetView::copy(bool cut) {
    preview::HelperClient* helper = m_host.helper();
    TextClipboard* clipboard = Input::textClipboard();
    if (helper == nullptr || clipboard == nullptr) {
      return;
    }
    const std::string body = json::array({{{"do", cut ? "edit.cut" : "edit.copy"}}}).dump();
    const int fd = annot::sealedMemfd({body.begin(), body.end()});
    helper->request({.op = preview::op::Sheet}, fd, [this, alive = std::weak_ptr<bool>(m_alive)](const preview::HelperReply& reply) {
      TextClipboard* board = Input::textClipboard();
      if (alive.expired() || board == nullptr) {
        return;
      }
      if (reply.msg.op == preview::op::SheetReply && reply.data != nullptr) {
        const auto bytes = reply.data->bytes();
        const json said = json::parse(bytes.begin(), bytes.end(), nullptr, false);
        if (!said.is_discarded() && said.contains("answer") && said["answer"].is_object() && said["answer"].contains("text")) {
          board->setClipboardText(said["answer"]["text"].get<std::string>());
        }
      }
      take(reply, false);
    });
    if (fd >= 0) {
      close(fd);
    }
  }

  void SheetView::paste() {
    if (TextClipboard* clipboard = Input::textClipboard()) {
      clipboard->requestClipboardText([this, alive = std::weak_ptr<bool>(m_alive)](const std::optional<std::string>& text) {
        if (!alive.expired() && text && !text->empty() && text->size() <= kMostText) {
          change("edit.paste", {{"text", *text}});
        }
      });
    }
  }

  void SheetView::selectAll() {
    if (m_edit != Edit::None) {
      m_editor->selectAll();
      return;
    }
    ask({{{"do", "edit.selectAll"}}});
  }

  void SheetView::setZoom(float zoom) {
    zoom = std::clamp(zoom, kSmallest, kLargest);
    if (zoom == m_zoom) {
      return;
    }
    const float by = zoom / m_zoom;
    m_zoom = zoom;
    ++m_run;
    m_drawing = 0;
    // What stands at the corner stays there.
    for (ScrollMotion* motion : {m_h.get(), m_v.get()}) {
      if (motion != nullptr) {
        const float to = motion->offset() * by;
        motion->setRange(0.0F, std::max(motion->last(), to));
        motion->jump(to);
      }
    }
    for (auto& [key, tile] : m_tiles) {
      if (tile.node != nullptr) {
        (void)m_parts[std::get<0>(key)]->removeChild(tile.node);
      }
    }
    m_tiles.clear();
    say(m_zoomLabel, std::format("{} %", std::lround(m_zoom * 100.0F)));
    dirty();
  }

  void SheetView::zoomBy(int steps) {
    const auto at = static_cast<std::ptrdiff_t>(std::ranges::min_element(kZooms, {}, [&](float z) { return std::abs(z - m_zoom); }) - kZooms.begin());
    setZoom(kZooms[static_cast<std::size_t>(std::clamp<std::ptrdiff_t>(at + steps, 0, static_cast<std::ptrdiff_t>(kZooms.size()) - 1))]);
  }

} // namespace viewer
