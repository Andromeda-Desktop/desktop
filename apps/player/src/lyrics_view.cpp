#include "lyrics_view.h"

#include "core/input/key_modifiers.h"
#include "core/input/key_symbols.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "solid_text.h"
#include "ui/builders.h"
#include "ui/controls/focus_ring.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <glib.h>
#include <utility>

namespace {
  constexpr double kLead = 0.15;     // a line lights up this long before it is sung: the eye needs it
  constexpr double kShiftStep = 0.2; // seconds of one press on Earlier or Later
  constexpr double kShiftMost = 30.0;
  constexpr float kPlace = 0.42F;    // of the height: where the sung line stands
  constexpr float kFooter = 44.0F;
  constexpr float kMessage = 340.0F;
  constexpr float kFade = 72.0F;
  constexpr float kSmallPlace = 0.36F;
  constexpr float kSmallFade = 28.0F;
  constexpr auto kComeBack = std::chrono::seconds(4);

  void reveal(Node& node, bool shown) {
    node.setVisible(shown);
    node.setParticipatesInLayout(shown);
  }

  // Label has a measure() of its own that hides this one.
  LayoutSize sizeOf(Node& node, Renderer& renderer) { return node.measure(renderer, LayoutConstraints{}); }

  // The first letter says which side a line starts from.
  bool fromTheRight(const std::string& text) {
    for (const char* at = text.c_str(); *at != '\0'; at = g_utf8_next_char(at)) {
      const gunichar c = g_utf8_get_char_validated(at, -1);
      if (c >= static_cast<gunichar>(-2)) {
        return false;
      }
      if (g_unichar_isalpha(c)) {
        switch (g_unichar_get_script(c)) {
        case G_UNICODE_SCRIPT_ARABIC:
        case G_UNICODE_SCRIPT_HEBREW:
        case G_UNICODE_SCRIPT_SYRIAC:
        case G_UNICODE_SCRIPT_THAANA:
        case G_UNICODE_SCRIPT_NKO: return true;
        default: return false;
        }
      }
    }
    return false;
  }

  std::string shiftText(double shift) {
    if (std::abs(shift) < kShiftStep / 2.0) {
      return i18n::tr("player.lyrics.on-time");
    }
    return i18n::tr(shift > 0.0 ? "player.lyrics.later-by" : "player.lyrics.earlier-by", "seconds", std::format("{:.1f}", std::abs(shift)));
  }
} // namespace

// A line. It keeps the height it has while it is sung, so the others stay where they are.
class LyricsView::Line final : public InputArea {
public:
  Line(LyricsView& view, std::size_t index, const Lyrics::Line& line)
      : m_view(view), m_index(index), m_timed(line.at >= 0.0), m_fromRight(fromTheRight(line.text)) {
    m_label = static_cast<Label*>(addChild(ui::label({.text = line.text.empty() ? std::string("•  •  •") : line.text,
                                                      .textAlign = m_fromRight ? TextAlign::End : TextAlign::Start})));
    if (!m_timed) {
      m_label->setFontSize((view.m_small ? Tokens::typeBody.size : Tokens::typeReading.size) * view.m_scale);
      m_label->setVisible(!line.text.empty()); // plain words: an empty line stands between two verses
      return;
    }
    m_label->setFontWeight(view.m_small ? FontWeight::Medium : FontWeight::SemiBold);
    setCursorShape(CursorShape::Pointer);
    setOnEnter([this](const PointerData&) {
      m_over = true;
      paint();
      if (m_view.m_host.over) {
        m_view.m_host.over();
      }
    });
    setOnLeave([this] { m_over = false; paint(); });
    setOnClick([this](const PointerData&) { m_view.press(m_index); });
    accessibleState().role = AccessibleRole::ListItem;
    accessibleState().name = line.text;
  }

  void paint() {
    if (!m_timed) {
      m_label->setColor(solidText(ColorRole::Label1));
      return;
    }
    const bool sung = m_view.m_sung == m_index;
    m_label->setFontSize(fontSize(sung));
    if (m_view.m_small) {
      m_label->setFontWeight(sung ? FontWeight::Bold : FontWeight::Medium);
    }
    m_label->setColor(solidText(sung ? ColorRole::Label1 : m_over || m_view.m_free ? ColorRole::Label2 : ColorRole::Label3));
    accessibleState().selected = sung;
    const bool ring = FocusRing::wanted(m_view.m_focus) && m_view.m_cursor == m_index;
    m_ring.sync(*this, ring, {.x = 0.0F, .y = 0.0F, .width = width(), .height = height(),
                              .radius = Style::scaledRadius(Tokens::radiusR8, m_view.m_scale)});
  }

protected:
  LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override {
    const float s = m_view.m_scale;
    const float wide = constraints.hasMaxWidth ? constraints.maxWidth : width();
    if (wide != m_slotWidth) {
      m_slotWidth = wide;
      m_label->setMaxWidth(std::max(1.0F, wide - 2.0F * Tokens::spaceP8 * s));
      if (m_timed) {
        m_label->setFontSize(fontSize(true));
      }
      m_slot = std::ceil(sizeOf(*m_label, renderer).height) + (m_timed ? Tokens::spaceP16 : Tokens::spaceP4) * s;
      if (m_timed) {
        m_label->setFontSize(fontSize(m_view.m_sung == m_index));
      }
    }
    return constraints.constrain(LayoutSize{.width = wide, .height = m_slot});
  }

  void doLayout(Renderer& renderer) override {
    InputArea::doLayout(renderer);
    const LayoutSize size = sizeOf(*m_label, renderer);
    const float inset = Tokens::spaceP8 * m_view.m_scale;
    m_label->arrange(renderer, {.x = m_fromRight ? std::max(inset, width() - inset - size.width) : inset,
                                .y = std::round((height() - size.height) / 2.0F), .width = size.width, .height = size.height});
  }

private:
  [[nodiscard]] float fontSize(bool sung) const {
    if (m_view.m_small) {
      return (sung ? Tokens::typeTitle2.size : Tokens::typeReading.size) * m_view.m_scale;
    }
    return (sung ? Tokens::typeTitle1.size : Tokens::typeTitle2.size) * m_view.m_scale;
  }

  LyricsView& m_view;
  std::size_t m_index;
  bool m_timed;
  bool m_fromRight;
  bool m_over = false;
  float m_slotWidth = -1.0F;
  float m_slot = 0.0F;
  Label* m_label = nullptr;
  FocusRing m_ring;
};

LyricsView::LyricsView(Host host, float scale, Size size) : m_host(std::move(host)), m_scale(scale), m_small(size == Size::Small) {
  const float s = scale;
  auto scroll = std::make_unique<ScrollView>();
  scroll->setContentScale(s);
  scroll->setViewportPaddingH(0.0F);
  scroll->setViewportPaddingV(0.0F);
  scroll->clearFill();
  scroll->clearBorder();
  scroll->setRadius(0.0F);
  scroll->setScrollbarVisible(false);
  scroll->setEdgeFade((m_small ? kSmallFade : kFade) * s);
  scroll->content()->setAlign(FlexAlign::Stretch);
  scroll->setOnScrollChanged([this](float) {
    if (!m_moving && !m_lines.empty() && std::abs(m_scroll->scrollTarget() - m_aim) > 1.0F) {
      letGo();
    }
  });
  m_scroll = static_cast<ScrollView*>(addChild(std::move(scroll)));

  m_message = static_cast<Flex*>(addChild(ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP8 * s})));

  addChild(ui::label({.out = &m_source, .fontSize = Tokens::typeFootnote.size * s, .color = colorSpecFromRole(ColorRole::Label3),
                      .maxLines = 1, .ellipsize = TextEllipsize::End}));
  const auto button = [&](Button** out, const char* text, std::function<void()> run) {
    return ui::button({.out = out, .text = i18n::tr(text), .fontSize = Tokens::typeFootnote.size * s, .variant = ButtonVariant::Ghost,
                       .paddingH = Tokens::spaceP8 * s, .height = Tokens::sizeControlS * s, .onClick = std::move(run)});
  };
  addChild(button(&m_offTime, "player.lyrics.off-time", [this] {
    m_timing = true;
    syncTiming();
  }));
  const float side = Tokens::sizeControlS * s;
  addChild(ui::button({.out = &m_more, .glyph = std::string("dots"), .glyphSize = Tokens::sizeSymbolInline * s,
                       .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("player.lyrics.more"), .padding = 0.0F, .radius = side / 2.0F,
                       .width = side, .height = side, .onClick = [this] {
                         float x = 0.0F;
                         float y = 0.0F;
                         Node::absolutePosition(m_more, x, y);
                         m_host.menu(x, y + m_more->height());
                       }}));
  auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s});
  const auto move = [this](double by) {
    m_host.shift(std::clamp(std::round((m_content.shift + by) / kShiftStep) * kShiftStep, -kShiftMost, kShiftMost));
  };
  row->addChild(button(nullptr, "player.lyrics.earlier", [move] { move(-kShiftStep); }));
  row->addChild(ui::label({.out = &m_shift, .fontSize = Tokens::typeFootnote.size * s, .fontFeatures = "tnum",
                           .color = colorSpecFromRole(ColorRole::Label2), .minWidth = 72.0F * s, .maxLines = 1,
                           .textAlign = TextAlign::Center}));
  row->addChild(button(nullptr, "player.lyrics.later", [move] { move(kShiftStep); }));
  row->addChild(button(nullptr, "player.lyrics.done", [this] {
    m_timing = false;
    syncTiming();
  }));
  m_timingRow = static_cast<Flex*>(addChild(std::move(row)));

  auto focus = std::make_unique<InputArea>();
  focus->setZIndex(-1);
  focus->setFocusable(true);
  focus->setTabFocusKey("player.lyrics");
  for (const auto hook : {&InputArea::setOnFocusGain, &InputArea::setOnFocusLoss}) {
    ((*focus).*hook)([this] { paint(); });
  }
  focus->setOnFocusVisibleChange([this] { paint(); });
  if (m_host.over) {
    focus->setOnEnter([this](const InputArea::PointerData&) { m_host.over(); });
  }
  focus->accessibleState().role = AccessibleRole::List;
  focus->accessibleState().name = i18n::tr("player.lyrics.title");
  m_focus = static_cast<InputArea*>(addChild(std::move(focus)));
  buildMessage();
  syncTiming();
  m_palette = paletteChanged().connect([this] { paint(); });
}

void LyricsView::show(Content content) {
  if (content == m_content) {
    return;
  }
  const bool words = content.phase != m_content.phase || content.lyrics != m_content.lyrics;
  m_content = std::move(content);
  if (words) {
    m_timing = false;
    m_free = false;
    m_back.stop();
    m_cursor.reset();
    buildWords();
    buildMessage();
  }
  m_sung = m_content.lyrics.timed ? m_content.lyrics.lineAt(m_seconds - m_content.shift + kLead) : std::nullopt;
  syncTiming();
  paint();
  if (words) {
    m_laidOutWidth = 0.0F; // the next layout goes to the sung line at once
  } else {
    follow(true);
  }
  markLayoutDirty();
}

void LyricsView::buildWords() {
  Flex* list = m_scroll->content();
  m_lines.clear();
  while (!list->children().empty()) {
    list->removeChild(list->children().back().get());
  }
  m_scroll->setScrollOffset(0.0F);
  if (m_content.phase == Phase::Words) {
    for (std::size_t i = 0; i < m_content.lyrics.lines.size(); ++i) {
      m_lines.push_back(static_cast<Line*>(list->addChild(std::make_unique<Line>(*this, i, m_content.lyrics.lines[i]))));
    }
  }
  m_focus->setFocusable(m_content.phase == Phase::Words && m_content.lyrics.timed);
}

void LyricsView::buildMessage() {
  const float s = m_scale;
  while (!m_message->children().empty()) {
    m_message->removeChild(m_message->children().back().get());
  }
  const auto title = [&](const char* key) {
    m_message->addChild(ui::label({.text = i18n::tr(key), .fontSize = (m_small ? Tokens::typeBody.size : Tokens::typeTitle2.size) * s, .fontWeight = FontWeight::SemiBold,
                                   .color = colorSpecFromRole(ColorRole::Label1), .maxWidth = kMessage * s}));
  };
  const auto body = [&](const char* key, ColorRole role = ColorRole::Label2) {
    if (m_small && role == ColorRole::Label3) {
      return; // a hint; the page has it
    }
    m_message->addChild(ui::label({.text = i18n::tr(key), .fontSize = (m_small ? Tokens::typeFootnote.size : Tokens::typeParagraph.size) * s, .color = colorSpecFromRole(role),
                                   .maxWidth = kMessage * s,
                                   .configure = [](Label& label) { label.setLineSpacing(1.15F); }}));
  };
  const auto buttons = [&](std::initializer_list<std::pair<const char*, bool>> which) {
    auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .paddingV = (m_small ? Tokens::spaceP2 : Tokens::spaceP8) * s});
    bool first = true;
    for (const auto& [key, always] : which) {
      row->addChild(ui::button({.text = i18n::tr(key), .variant = first ? ButtonVariant::Primary : ButtonVariant::Secondary,
                                .paddingH = Tokens::spaceP16 * s, .radius = Tokens::sizeControlM * s / 2.0F,
                                .height = Tokens::sizeControlM * s, .onClick = [this, always] { m_host.lookUp(always); }}));
      first = false;
    }
    m_message->addChild(std::move(row));
  };
  switch (m_content.phase) {
  case Phase::Loading:
  case Phase::Words: break;
  case Phase::Ask:
    title("player.lyrics.none-here");
    body("player.lyrics.ask");
    buttons({{"player.lyrics.look-up", false}, {"player.lyrics.always", true}});
    body("player.lyrics.drop", ColorRole::Label3);
    break;
  case Phase::Unnamed:
    title("player.lyrics.none-here");
    body("player.lyrics.unnamed");
    body("player.lyrics.drop", ColorRole::Label3);
    break;
  case Phase::Looking:
    m_message->addChild(ui::spinner({.color = colorSpecFromRole(ColorRole::Label2), .spinnerSize = Tokens::sizeSymbolL * s, .spinning = true}));
    body("player.lyrics.looking");
    break;
  case Phase::Missing:
    title("player.lyrics.missing");
    body("player.lyrics.missing-hint");
    body("player.lyrics.drop", ColorRole::Label3);
    break;
  case Phase::Instrumental:
    title("player.lyrics.instrumental");
    body("player.lyrics.instrumental-hint");
    break;
  case Phase::Failed:
    title("player.lyrics.failed");
    body("player.lyrics.failed-hint");
    buttons({{"player.lyrics.try-again", false}});
    break;
  case Phase::Busy:
    title("player.lyrics.busy");
    body("player.lyrics.busy-hint");
    buttons({{"player.lyrics.try-again", false}});
    break;
  }
}

void LyricsView::syncTiming() {
  const bool words = m_content.phase == Phase::Words;
  const bool timed = words && m_content.lyrics.timed;
  reveal(*m_scroll, words);
  reveal(*m_message, !words);
  m_source->setText(m_content.source);
  reveal(*m_source, words && !m_timing && !m_small);
  reveal(*m_offTime, timed && !m_timing && !m_small);
  m_offTime->setText(std::abs(m_content.shift) < kShiftStep / 2.0 ? i18n::tr("player.lyrics.off-time") : shiftText(m_content.shift));
  reveal(*m_timingRow, timed && m_timing);
  m_shift->setText(shiftText(m_content.shift));
  reveal(*m_more, m_content.phase != Phase::Loading && m_content.phase != Phase::Looking && !m_timing && !m_small);
  markLayoutDirty();
}

bool LyricsView::setTime(double seconds, bool playing) {
  m_seconds = seconds;
  m_playing = playing;
  if (m_content.phase != Phase::Words || !m_content.lyrics.timed) {
    return false;
  }
  const auto sung = m_content.lyrics.lineAt(seconds - m_content.shift + kLead);
  if (sung == m_sung) {
    return false;
  }
  m_sung = sung;
  paint();
  if (!m_free) {
    follow(true);
  }
  return true;
}

void LyricsView::paint() {
  for (Line* line : m_lines) {
    line->paint();
  }
}

void LyricsView::press(std::size_t line) {
  m_free = false;
  m_back.stop();
  m_host.seek(std::max(0.0, m_content.lyrics.lines[line].at + m_content.shift));
}

float LyricsView::place(std::size_t line) const {
  const Line& node = *m_lines[line];
  return std::clamp(node.y() + node.height() / 2.0F - m_scroll->height() * (m_small ? kSmallPlace : kPlace), 0.0F, m_scroll->maxScrollOffset());
}

void LyricsView::follow(bool glide) {
  if (m_lines.empty() || !m_content.lyrics.timed) {
    return;
  }
  m_aim = place(m_sung.value_or(0));
  m_moving = true;
  if (glide) {
    m_scroll->glideTo(m_aim);
  } else {
    m_scroll->setScrollOffset(m_aim);
  }
  m_moving = false;
}

void LyricsView::letGo() {
  if (!m_content.lyrics.timed) {
    return;
  }
  if (!std::exchange(m_free, true)) {
    paint();
  }
  m_back.start(kComeBack, [this] {
    if (!m_playing || m_scroll->dragging()) {
      letGo(); // reading while it is paused: it comes back when the song goes on
      return;
    }
    m_free = false;
    paint();
    follow(true);
  });
}

LayoutSize LyricsView::doMeasure(Renderer& /*renderer*/, const LayoutConstraints& constraints) {
  return constraints.constrain(LayoutSize{.width = constraints.hasMaxWidth ? constraints.maxWidth : width(),
                                          .height = constraints.hasMaxHeight ? constraints.maxHeight : height()});
}

void LyricsView::doLayout(Renderer& renderer) {
  const float s = m_scale;
  const float w = width();
  const float footer = m_small ? 0.0F : kFooter * s;
  const float inset = Tokens::spaceP8 * s; // the lines stand this far in
  const float list = std::max(0.0F, height() - footer);
  Flex* content = m_scroll->content();
  if (m_content.lyrics.timed) {
    // The first and the last line reach the place of the sung one.
    const float place = m_small ? kSmallPlace : kPlace;
    content->setPadding(std::round(list * place), 0.0F, std::round(list * (1.0F - place)), 0.0F);
  } else {
    const float fade = (m_small ? kSmallFade : kFade) * s / 2.0F;
    content->setPadding(fade, 0.0F, fade, 0.0F);
  }
  const bool resized = w != m_laidOutWidth || height() != m_laidOutHeight;
  const float before = m_scroll->scrollOffset();
  m_moving = true;
  Node::doLayout(renderer);
  if (m_scroll->visible()) {
    m_scroll->arrange(renderer, {.x = 0.0F, .y = 0.0F, .width = w, .height = list});
  }
  m_moving = false;
  if (resized && w > 0.0F && m_scroll->visible()) {
    if (m_laidOutWidth <= 0.0F || !m_free) {
      follow(false);
    }
    m_laidOutWidth = w;
    m_laidOutHeight = height();
  } else if (!m_free && before != m_scroll->scrollOffset()) {
    m_aim = m_scroll->scrollTarget();
  }
  if (m_message->visible()) {
    LayoutConstraints room;
    room.hasMaxWidth = true;
    room.maxWidth = std::max(1.0F, w - (m_small ? 2.0F : 1.0F) * inset);
    const LayoutSize size = m_message->measure(renderer, room);
    m_message->arrange(renderer, {.x = inset, .y = std::round(std::max(0.0F, (height() - size.height) * (m_small ? 0.0F : 0.45F))), .width = size.width,
                                  .height = size.height});
  }
  const auto arrange = [&](Node& node, float right) {
    const LayoutSize size = sizeOf(node, renderer);
    node.arrange(renderer, {.x = std::round(right - size.width), .y = std::round(list + (footer - size.height) / 2.0F),
                            .width = size.width, .height = size.height});
    return node.x();
  };
  float right = w;
  if (m_more->visible()) {
    right = arrange(*m_more, right) - Tokens::spaceP4 * s;
  }
  if (m_offTime->visible()) {
    right = arrange(*m_offTime, right) - Tokens::spaceP8 * s;
  }
  if (m_timingRow->visible()) {
    arrange(*m_timingRow, w);
  }
  if (m_source->visible()) {
    m_source->setMaxWidth(std::max(1.0F, right - inset));
    const LayoutSize size = sizeOf(*m_source, renderer);
    m_source->arrange(renderer, {.x = inset, .y = std::round(list + (footer - size.height) / 2.0F), .width = size.width, .height = size.height});
  }
  m_focus->setPosition(0.0F, 0.0F);
  m_focus->setSize(w, list);
}

void LyricsView::setCursor(std::size_t line) {
  m_cursor = line;
  m_free = true;
  letGo();
  paint();
  m_moving = true;
  m_scroll->glideTo(place(line));
  m_moving = false;
}

bool LyricsView::onKey(const KeyboardEvent& event) {
  constexpr std::uint32_t kChord = KeyMod::Ctrl | KeyMod::Alt | KeyMod::Super;
  if (!event.pressed || event.preedit || (event.modifiers & kChord) != 0 || m_lines.empty() || !m_content.lyrics.timed) {
    return false;
  }
  const bool up = KeySymbol::isUp(event.sym);
  if (up || KeySymbol::isDown(event.sym)) {
    const std::size_t from = m_cursor.value_or(m_sung.value_or(0));
    setCursor(up ? from - (from > 0 ? 1 : 0) : std::min(from + 1, m_lines.size() - 1));
    return true;
  }
  if (KeySymbol::isHome(event.sym) || KeySymbol::isEnd(event.sym)) {
    setCursor(KeySymbol::isHome(event.sym) ? 0 : m_lines.size() - 1);
    return true;
  }
  if (KeySymbol::isEnter(event.sym) && m_cursor.has_value()) {
    if (!event.repeat) {
      press(*m_cursor);
    }
    return true;
  }
  return false;
}
