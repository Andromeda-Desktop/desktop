#include "shell/quick_capture/quick_capture_panel.h"

#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "config/locale_settings.h"
#include "core/input/key_modifiers.h"
#include "core/input/key_symbols.h"
#include "core/input/keybind_matcher.h"
#include "i18n/i18n.h"
#include "notes/notes_service.h"
#include "notes/notes_settings.h"
#include "render/animation/animation_manager.h"
#include "render/core/color.h"
#include "render/core/renderer.h"
#include "render/scene/input_area.h"
#include "shell/panel/panel_manager.h"
#include "time/time_format.h"
#include "tokens/note.h"
#include "tokens/quick_capture.h"
#include "ui/builders.h"
#include "ui/controls/input.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <utility>

namespace {

  constexpr std::string_view kStateOwner = "quick_capture";
  constexpr std::string_view kKeyPointKey = "key_point";

  std::vector<std::string> alternatives(std::string_view key) {
    const std::string all = i18n::tr(key);
    std::vector<std::string> out;
    for (std::size_t at = 0; at < all.size();) {
      const std::size_t end = std::min(all.find('|', at), all.size());
      if (end > at) {
        out.push_back(all.substr(at, end - at));
      }
      at = end + 1;
    }
    return out;
  }

  desk::notes::PhraseWords phraseWords() {
    desk::notes::PhraseWords words{
        .today = alternatives("quick-capture.words.today"),
        .tomorrow = alternatives("quick-capture.words.tomorrow"),
        .at = alternatives("quick-capture.words.at"),
        .on = alternatives("quick-capture.words.on"),
        .in = alternatives("quick-capture.words.in"),
        .minutes = alternatives("quick-capture.words.minutes"),
        .hours = alternatives("quick-capture.words.hours"),
        .days = alternatives("quick-capture.words.days"),
        .weeks = alternatives("quick-capture.words.weeks"),
        .weekdays = {},
        .shortWeekdays = {},
        .months = {},
        .shortMonths = {},
    };
    desk::notes::localeNames(words);
    return words;
  }

  std::string dayLabel(const std::chrono::year_month_day& date, std::time_t now) {
    const std::chrono::year_month_day today = desk::notes::dateAt(now);
    if (date == today) {
      return i18n::tr("quick-capture.today");
    }
    if (std::chrono::sys_days(date) == std::chrono::sys_days(today) + std::chrono::days(1)) {
      return i18n::tr("quick-capture.tomorrow");
    }
    std::tm tm{};
    tm.tm_year = static_cast<int>(date.year()) - 1900;
    tm.tm_mon = static_cast<int>(static_cast<unsigned>(date.month())) - 1;
    tm.tm_mday = static_cast<int>(static_cast<unsigned>(date.day()));
    tm.tm_wday = static_cast<int>(std::chrono::weekday(std::chrono::sys_days(date)).c_encoding());
    return formatStrftime(date.year() == today.year() ? "%a %-d %b" : "%a %-d %b %Y", tm);
  }

  std::string_view failureKey(desk::notes::Failure failure) {
    switch (failure) {
    case desk::notes::Failure::Missing:
    case desk::notes::Failure::LineNotFound:
      return "quick-capture.failed-missing";
    case desk::notes::Failure::Refused:
    case desk::notes::Failure::Outside:
      return "quick-capture.failed-refused";
    case desk::notes::Failure::Busy:
      return "quick-capture.failed-busy";
    case desk::notes::Failure::Io:
      break;
    }
    return "quick-capture.failed-io";
  }

  bool blank(std::string_view text) { return text.find_first_not_of(" \t\r\n") == std::string_view::npos; }

  void fadeIn(Node& node) {
    if (AnimationManager* manager = node.animationManager()) {
      node.setOpacity(0.0F);
      manager->animateSpring(
          0.0F, 1.0F, Style::spring(Tokens::springFade), [target = &node](float v) { target->setOpacity(v); }, {}, &node
      );
    }
  }

  std::uint32_t packed(const Color& color) {
    const auto byte = [](float v) { return static_cast<std::uint32_t>(std::lround(std::clamp(v, 0.0F, 1.0F) * 255.0F)); };
    return (byte(color.r) << 24U) | (byte(color.g) << 16U) | (byte(color.b) << 8U) | byte(color.a);
  }

} // namespace

// The text of the capture: its lines at the title's type, the time phrase marked by an amber tint.
class CaptureField final : public Input {
public:
  explicit CaptureField(float scale) : m_scale(scale) {}

  // Amber text reads only where the glass has light ink.
  [[nodiscard]] ColorRole markInk() const noexcept {
    const PaletteTone tone = paletteTone();
    const bool light = tone == PaletteTone::Dark || (tone == PaletteTone::Scheme && !isLightPalette());
    return light ? ColorRole::WarningText : ColorRole::Label1;
  }
  void setOnInk(std::function<void()> changed) { m_onInk = std::move(changed); }

  void setPhrase(std::optional<desk::notes::Range> range) {
    m_range = range;
    refreshDecorations();
    markLayoutDirty();
  }

  // The height of all its lines, shown or not.
  [[nodiscard]] float textHeight() const noexcept { return textAbove() + textViewportHeight() + textBelow(); }

  void tint() {
    std::vector<Underlay> rects;
    if (m_range && m_range->end <= value().size()) {
      rects = rangeRects(m_range->begin, m_range->end);
    }
    const float inset = Tokens::componentQuickCaptureMarkInset * m_scale;
    for (Underlay& rect : rects) {
      rect.x -= inset;
      rect.width += inset * 2.0F;
      rect.fill = colorSpecFromRole(
          ColorRole::Warning,
          isResolvedLightTheme() ? Tokens::componentNoteDueTintLight : Tokens::componentNoteDueTintDark
      );
      rect.radius = Style::scaledRadius(Tokens::radiusR8, m_scale);
    }
    setUnderlays(std::move(rects));
  }

protected:
  Decoration decorate(std::string_view text) override {
    const ColorRole mark = markInk();
    // Zero keeps the field's own ink.
    const Look look{text.size(), m_range, mark == ColorRole::WarningText ? packed(colorForRole(mark, this)) : 0U};
    if (look != m_look) {
      m_look = look;
      auto spans = std::make_shared<TextSpans>();
      const auto span = [&](std::size_t first, std::size_t last, std::uint32_t ink) {
        if (first < last) {
          spans->push_back(TextSpan{
              .first = static_cast<std::uint32_t>(first),
              .last = static_cast<std::uint32_t>(last),
              .size = Tokens::typeTitle1.size * m_scale,
              .weight = FontWeight::Normal,
              .tracking = Tokens::typeTitle1.tracking,
              .lineHeight = Tokens::typeTitle1.line * m_scale,
              .ink = ink,
          });
        }
      };
      const std::size_t begin = m_range ? std::min(m_range->begin, text.size()) : text.size();
      const std::size_t end = m_range ? std::min(m_range->end, text.size()) : text.size();
      span(0, begin, 0);
      span(begin, end, look.ink);
      span(end, text.size(), 0);
      m_spans = spans->empty() ? nullptr : std::move(spans);
    }
    return {.markup = {}, .spans = m_spans};
  }

  void viewportChanged() override { tint(); }

  void onPaletteToneChanged() override {
    Input::onPaletteToneChanged();
    refreshDecorations();
    if (m_onInk) {
      m_onInk();
    }
  }

private:
  struct Look {
    std::size_t length = 0;
    std::optional<desk::notes::Range> range;
    std::uint32_t ink = 0;
    bool operator==(const Look&) const = default;
  };

  float m_scale;
  std::function<void()> m_onInk;
  std::optional<desk::notes::Range> m_range;
  Look m_look;
  std::shared_ptr<const TextSpans> m_spans;
};

QuickCapturePanel::QuickCapturePanel(NotesService& notes, ConfigService& config) : m_notes(notes), m_config(config) {}

QuickCapturePanel::~QuickCapturePanel() = default;

float QuickCapturePanel::preferredWidth() const { return scaled(Tokens::componentQuickCaptureWidth); }

float QuickCapturePanel::preferredHeight() const {
  return scaled(
             Tokens::componentQuickCaptureTextTop + Tokens::componentQuickCaptureInfoGap * 2.0F
             + Tokens::componentQuickCaptureFooter
         )
      + static_cast<float>(Tokens::componentQuickCaptureTextLines) * textLine(Tokens::typeTitle1.line)
      + textLine(Tokens::typeHeadline.line);
}

float QuickCapturePanel::textLine(float line) const {
  return scaled(line) * accessibilitySettings(m_config.config()).textScale;
}

float QuickCapturePanel::centerTopInset() const noexcept { return scaled(Tokens::componentQuickCaptureTop); }

void QuickCapturePanel::create() {
  const float s = contentScale();
  const float inset = Tokens::componentQuickCaptureInset * s;
  const float gap = Tokens::componentQuickCaptureInfoGap * s;

  auto root = ui::column({.out = &m_root, .align = FlexAlign::Stretch, .gap = 0.0F});
  // The field's own padding is part of the gaps around the text.
  root->setPadding(std::max(0.0F, Tokens::componentQuickCaptureTextTop * s - Style::spaceSm), 0.0F, 0.0F, 0.0F);

  auto field = std::make_unique<CaptureField>(s);
  field->setLines(Input::Lines::Wrap);
  field->setFrameVisible(false);
  field->setSubmitOnEnter(true);
  field->setFontSize(Tokens::typeTitle1.size * s);
  field->setPlaceholder(i18n::tr("quick-capture.placeholder"));
  field->setValue(m_text);
  field->setOnChange([this](const std::string& text) { onChanged(text); });
  field->setOnSubmit([this](const std::string&) { save(); });
  m_field = static_cast<CaptureField*>(root->addChild(std::move(field)));
  m_field->setOnInk([this] { applyInk(); });

  auto info = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
  info->setPadding(std::max(0.0F, gap - Style::spaceSm), inset, gap, inset);
  // One height whatever the row holds, so the card never moves under the text.
  const float infoHeight = std::max(0.0F, gap - Style::spaceSm) + textLine(Tokens::typeHeadline.line) + gap;
  info->setMinHeight(infoHeight);
  info->setMaxHeight(infoHeight);
  info->addChild(ui::glyph({
      .out = &m_clockGlyph,
      .glyph = "clock",
      .glyphSize = Tokens::sizeSymbolInline * s,
      .color = colorSpecFromRole(ColorRole::WarningText),
      .visible = false,
  }));
  info->addChild(ui::label({
      .out = &m_when,
      .fontSize = Tokens::typeHeadline.size * s,
      .fontWeight = static_cast<FontWeight>(Tokens::typeHeadline.weight),
      .color = colorSpecFromRole(ColorRole::WarningText),
      .maxLines = 1,
      .visible = false,
  }));
  info->addChild(ui::label({
      .out = &m_reminds,
      .text = i18n::tr("quick-capture.reminds"),
      .fontSize = Tokens::typeFootnote.size * s,
      .fontWeight = FontWeight::Medium,
      .color = colorSpecFromRole(ColorRole::Label2),
      .maxLines = 1,
      .visible = false,
  }));
  info->addChild(ui::label({
      .out = &m_error,
      .fontSize = Tokens::typeFootnote.size * s,
      .fontWeight = FontWeight::Medium,
      .color = colorSpecFromRole(ColorRole::DangerText),
      .maxLines = 1,
      .visible = false,
  }));
  info->addChild(ui::row({
      .out = &m_hintRow,
      .align = FlexAlign::Center,
      .justify = FlexJustify::Center,
      .gap = Tokens::spaceP32 * s,
      .flexGrow = 1.0F,
  }));
  m_hints.clear();
  for (const std::string_view key :
       {"quick-capture.hint-tab", "quick-capture.hint-enter", "quick-capture.hint-newline"}) {
    Label* hint = nullptr;
    m_hintRow->addChild(ui::label({
        .out = &hint,
        .text = i18n::tr(key),
        .fontSize = Tokens::typeCaption.size * s,
        .fontWeight = static_cast<FontWeight>(Tokens::typeCaption.weight),
        .color = colorSpecFromRole(ColorRole::Label2),
        .maxLines = 1,
    }));
    m_hints.push_back(hint);
  }
  root->addChild(std::move(info));
  root->addChild(ui::separator({.thickness = Style::borderWidth, .gradientEdges = false}));

  auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
  row->setPadding(0.0F, inset, 0.0F, inset);
  row->setMinHeight(Tokens::componentQuickCaptureFooter * s - Style::borderWidth);
  row->addChild(ui::row({.out = &m_chipRow, .align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .flexGrow = 1.0F}));
  row->addChild(ui::label({
      .text = i18n::tr("quick-capture.key-point"),
      .fontSize = Tokens::typeFootnote.size * s,
      .fontWeight = FontWeight::Medium,
      .color = colorSpecFromRole(ColorRole::Label2),
      .maxLines = 1,
  }));
  row->addChild(ui::toggle({
      .out = &m_keyToggle,
      .checkedImmediate = keyPoint(),
      .scale = s,
      .onChange =
          [this](bool on) {
            (void)m_config.setStateString(kStateOwner, kKeyPointKey, on ? "1" : "0");
            focusField();
          },
  }));
  root->addChild(std::move(row));
  setRoot(std::move(root));
  showChips();
  readPhrase();
}

void QuickCapturePanel::onOpen(std::string_view /*context*/) {
  m_words = phraseWords();
  m_clock = desk::notes::clockOf(formatIs24Hour(localeSettings(m_config.config()).timeFormat));
  m_targets.reset();
  m_submitPending = false;
  m_opening = std::make_shared<int>(0);
  if (!m_holds) {
    m_notes.start();
    m_holds = true;
  }
  if (m_field != nullptr) {
    showChips();
    readPhrase();
  }
  askTargets();
}

void QuickCapturePanel::onClose() {
  m_opening.reset();
  m_targets.reset();
  m_submitPending = false;
  if (m_holds) {
    m_holds = false;
    m_notes.stop();
  }
  if (blank(m_text)) {
    m_text.clear();
    m_plain.clear();
    m_failed.reset();
  }
  m_words = {};
  m_phrase.reset();
  m_chips.clear();
  m_chipButtons.clear();
  m_root = nullptr;
  m_field = nullptr;
  m_clockGlyph = nullptr;
  m_when = nullptr;
  m_reminds = nullptr;
  m_error = nullptr;
  m_hintRow = nullptr;
  m_hints.clear();
  m_chipRow = nullptr;
  m_keyToggle = nullptr;
  clearReleasedRoot();
}

InputArea* QuickCapturePanel::initialFocusArea() const {
  return m_field != nullptr ? m_field->inputArea() : nullptr;
}

bool QuickCapturePanel::handleGlobalKey(std::uint32_t sym, std::uint32_t modifiers, bool pressed, bool preedit) {
  // Nothing typed after Enter belongs to the note being written.
  if (m_saving || m_submitPending) {
    return !KeybindMatcher::matches(KeybindAction::Cancel, sym, modifiers);
  }
  if (!pressed || preedit || m_field == nullptr) {
    return false;
  }
  if (KeySymbol::isTab(sym)) {
    if (!m_chips.empty()) {
      const bool back = sym == XKB_KEY_ISO_Left_Tab || (modifiers & KeyMod::Shift) != 0;
      pick((m_picked + (back ? m_chips.size() - 1 : 1)) % m_chips.size());
    }
    return true;
  }
  // Backspace right after the phrase makes it plain words again.
  if (KeySymbol::isBackspace(sym) && (modifiers & (KeyMod::Ctrl | KeyMod::Alt)) == 0 && m_phrase
      && !m_field->hasSelection() && m_field->caret() == m_phrase->range.end) {
    m_plain.push_back(m_phrase->range);
    readPhrase();
    return true;
  }
  return false;
}

float QuickCapturePanel::fitField(Renderer& renderer, float width, float most) {
  const float line = textLine(Tokens::typeTitle1.line);
  m_field->setHorizontalPadding(
      Input::paddingForTextWidth(width, width - Tokens::componentQuickCaptureInset * 2.0F * contentScale())
  );
  fitHints(renderer, width);
  const auto layoutAt = [&](float height) {
    m_field->setSize(width, height);
    m_root->setSize(width, preferredHeight());
    m_root->layout(renderer);
  };
  layoutAt(std::max(line + Style::spaceSm * 2.0F, m_field->height()));
  const float text = std::clamp(m_field->textHeight(), line, std::max(line, most));
  if (std::abs(m_field->height() - (text + Style::spaceSm * 2.0F)) > 0.5F) {
    layoutAt(text + Style::spaceSm * 2.0F);
  }
  return text;
}

void QuickCapturePanel::applyInk() {
  const ColorRole mark = m_field->markInk();
  if (m_clockGlyph != nullptr && m_when != nullptr) {
    m_clockGlyph->setColor(colorSpecFromRole(mark));
    m_when->setColor(colorSpecFromRole(mark));
  }
  // Secondary ink is too faint at this size where the glass has dark ink.
  const ColorRole quiet = mark == ColorRole::WarningText ? ColorRole::Label2 : ColorRole::Label1;
  for (Label* hint : m_hints) {
    hint->setColor(colorSpecFromRole(quiet));
  }
}

void QuickCapturePanel::fitHints(Renderer& renderer, float width) {
  const float gap = Tokens::spaceP32 * contentScale();
  float room = width - Tokens::componentQuickCaptureInset * 2.0F * contentScale() + gap;
  for (Label* hint : m_hints) {
    hint->measure(renderer);
    room -= hint->width() + gap;
    hint->setVisible(room >= 0.0F);
  }
}

float QuickCapturePanel::measureContentHeight(Renderer& renderer, float contentWidth) {
  if (m_root == nullptr) {
    return 0.0F;
  }
  (void)fitField(
      renderer, contentWidth,
      static_cast<float>(Tokens::componentQuickCaptureTextLines) * textLine(Tokens::typeTitle1.line)
  );
  const Node* footer = m_root->children().back().get();
  return footer->y() + footer->height();
}

void QuickCapturePanel::doLayout(Renderer& renderer, float width, float height) {
  if (m_root == nullptr) {
    return;
  }
  const float line = textLine(Tokens::typeTitle1.line);
  // Everything but the lines of text, which scroll in what is left of the card.
  const float rest = preferredHeight() - static_cast<float>(Tokens::componentQuickCaptureTextLines) * line;
  (void)fitField(
      renderer, width,
      std::min(static_cast<float>(Tokens::componentQuickCaptureTextLines) * line, height - rest)
  );
  m_root->setSize(width, height);
  m_root->layout(renderer);
  m_field->tint();
}

void QuickCapturePanel::doUpdate(Renderer& /*renderer*/) {
  if (m_field == nullptr) {
    return;
  }
  // A reopening during the close keeps the field, and what was saved meanwhile must leave it.
  if (m_field->value() != m_text && !m_field->composing()) {
    m_field->setValue(m_text);
    readPhrase();
  }
  showInfo();
}

void QuickCapturePanel::onChanged(const std::string& text) {
  // Nothing typed after Enter belongs to the note being written: the update puts the field back.
  if (m_saving || m_submitPending) {
    PanelManager::instance().requestUpdateOnly();
    return;
  }
  std::vector<desk::notes::Range> kept;
  for (const desk::notes::Range& range : m_plain) {
    if (const auto moved = desk::notes::movedRange(range, m_text, text)) {
      kept.push_back(*moved);
    }
  }
  m_plain = std::move(kept);
  m_text = text;
  m_failed.reset();
  readPhrase();
}

void QuickCapturePanel::readPhrase() {
  m_phrase = desk::notes::lastPhrase(m_text, m_words, m_clock, std::time(nullptr), m_plain);
  if (m_field == nullptr) {
    return;
  }
  m_field->setPhrase(m_phrase ? std::optional(m_phrase->range) : std::nullopt);
  showInfo();
  PanelManager::instance().requestLayout();
}

void QuickCapturePanel::showInfo() {
  if (m_when == nullptr) {
    return;
  }
  const bool told = !m_failed && m_phrase.has_value();
  const bool hinting = !m_failed && !m_phrase.has_value();
  const bool timeComes = told && !m_when->visible();
  const bool hintsCome = hinting && !m_hintRow->visible();
  m_error->setVisible(m_failed.has_value());
  if (m_failed) {
    m_error->setText(i18n::tr(failureKey(*m_failed)));
  }
  m_hintRow->setVisible(hinting);
  m_clockGlyph->setVisible(told);
  m_when->setVisible(told);
  applyInk();
  if (hintsCome) {
    fadeIn(*m_hintRow);
  }
  const std::time_t now = std::time(nullptr);
  if (told) {
    const desk::notes::When& when = m_phrase->when;
    std::string text = dayLabel(when.date, now);
    if (when.time) {
      text = i18n::tr("quick-capture.when", "day", text, "time", desk::notes::timeText(*when.time, m_clock));
    }
    m_when->setText(text);
  }
  m_reminds->setVisible(told && notesSettings(m_config.config()).reminders && desk::notes::ahead(m_phrase->when, now));
  if (timeComes) {
    fadeIn(*m_clockGlyph);
    fadeIn(*m_when);
    fadeIn(*m_reminds);
  }
}

void QuickCapturePanel::showChips() {
  if (m_chipRow == nullptr) {
    return;
  }
  while (!m_chipRow->children().empty()) {
    (void)m_chipRow->removeChild(m_chipRow->children().back().get());
  }
  m_chips.clear();
  m_chipButtons.clear();
  m_picked = 0;
  if (!m_targets) {
    return;
  }
  const auto& [last, today] = *m_targets;
  if (last && (!today || today->path != last->path)) {
    m_chips.push_back(Kind::Last);
  }
  m_chips.push_back(Kind::Today);
  m_chips.push_back(Kind::New);

  const float s = contentScale();
  Button::ButtonPalette palette = Button::defaultPalette(ButtonVariant::Tonal);
  palette.selected = Button::ButtonStateColors{
      .bg = colorSpecFromRole(ColorRole::Label1),
      .border = clearColorSpec(),
      .label = colorSpecFromRole(ColorRole::SolidRegular),
  };
  for (std::size_t i = 0; i < m_chips.size(); ++i) {
    const std::string text = m_chips[i] == Kind::Last ? last->title
        : m_chips[i] == Kind::Today                  ? i18n::tr("quick-capture.today")
                                                     : i18n::tr("quick-capture.new-note");
    Button* chip = nullptr;
    m_chipRow->addChild(
        ui::button({
            .out = &chip,
            .text = text,
            .fontSize = Tokens::typeHeadline.size * s,
            .controlHeight = Tokens::componentQuickCaptureChipHeight * s,
            .selected = i == m_picked,
            .customPalette = palette,
            .minHeight = Tokens::componentQuickCaptureChipHeight * s,
            .maxWidth = Tokens::componentQuickCaptureChipMax * s,
            .paddingH = Tokens::spaceP12 * s,
            .radius = Style::scaledRadius(Tokens::componentQuickCaptureChipHeight * 0.5F, s),
            .onClick = [this, i] { pick(i); },
        })
    );
    chip->label()->setFontWeight(static_cast<FontWeight>(Tokens::typeHeadline.weight));
    m_chipButtons.push_back(chip);
  }
}

void QuickCapturePanel::pick(std::size_t chip) {
  m_picked = chip;
  for (std::size_t i = 0; i < m_chipButtons.size(); ++i) {
    m_chipButtons[i]->setSelected(i == chip);
  }
  focusField();
  PanelManager::instance().requestLayout();
}

void QuickCapturePanel::focusField() {
  if (m_field != nullptr) {
    PanelManager::instance().inputDispatcher().setFocus(m_field->inputArea());
  }
}

void QuickCapturePanel::askTargets() {
  if (!m_notes.running()) {
    m_failed = desk::notes::Failure::Io;
    showInfo();
    return;
  }
  m_notes.captureTargets(
      desk::notes::dateAt(std::time(nullptr)),
      [this, alive = std::weak_ptr(m_alive), opening = std::weak_ptr(m_opening)](desk::notes::CaptureTargets found) {
        if (alive.expired() || opening.expired()) {
          return;
        }
        m_targets = std::move(found);
        showChips();
        PanelManager::instance().requestLayout();
        if (std::exchange(m_submitPending, false)) {
          save();
        }
      }
  );
}

void QuickCapturePanel::save() {
  if (m_saving) {
    return;
  }
  if (desk::notes::captureLines(m_text, std::nullopt).empty()) {
    PanelManager::instance().close();
    return;
  }
  if (!m_targets) {
    // Written when the index has said where.
    m_submitPending = m_notes.running();
    return;
  }
  const std::time_t now = std::time(nullptr);
  const auto phrase = desk::notes::lastPhrase(m_text, m_words, m_clock, now, m_plain);
  desk::notes::Capture what{
      .target = desk::notes::NewNote{},
      .lines = desk::notes::captureLines(m_text, phrase),
      .keyPoint = keyPoint(),
  };
  switch (m_chips[m_picked]) {
  case Kind::Last:
    what.target = m_targets->last->path;
    break;
  case Kind::Today:
    what.target = desk::notes::dayNoteAt(now, i18n::tr("quick-capture.day-title"));
    break;
  case Kind::New:
    break;
  }
  m_saving = true;
  m_notes.capture(
      std::move(what),
      [this, alive = std::weak_ptr(m_alive), opening = std::weak_ptr(m_opening), sent = m_text](
          const NotesService::Captured& result
      ) {
        if (!alive.expired()) {
          written(result.has_value() ? std::nullopt : std::optional(result.error()), sent, !opening.expired());
        }
      }
  );
}

void QuickCapturePanel::written(
    std::optional<desk::notes::Failure> failed, const std::string& sent, bool sameOpening
) {
  m_saving = false;
  if (!failed) {
    if (m_text != sent) {
      return;
    }
    m_text.clear();
    m_plain.clear();
    m_failed.reset();
    if (sameOpening) {
      PanelManager::instance().close();
    } else if (m_field != nullptr) {
      PanelManager::instance().refresh();
    }
    return;
  }
  m_failed = failed;
  // Closed meanwhile: the next opening says why.
  if (m_field == nullptr) {
    return;
  }
  showInfo();
  PanelManager::instance().requestLayout();
  if (*failed == desk::notes::Failure::Missing) {
    askTargets();
  }
}

bool QuickCapturePanel::keyPoint() const {
  return m_config.stateString(kStateOwner, kKeyPointKey).value_or("1") != "0";
}
