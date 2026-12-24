#include "page_panel.h"

#include "core/deferred_call.h"
#include "core/input/key_symbols.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "render/core/renderer.h"
#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "time/time_format.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/segmented.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cmath>

namespace notes {

  namespace {

    using Date = when::Date;

    std::tm calendar(const Date& date) {
      std::tm tm{};
      tm.tm_year = static_cast<int>(date.year()) - 1900;
      tm.tm_mon = static_cast<int>(static_cast<unsigned>(date.month())) - 1;
      tm.tm_mday = static_cast<int>(static_cast<unsigned>(date.day()));
      tm.tm_wday = static_cast<int>(std::chrono::weekday(std::chrono::sys_days(date)).c_encoding());
      return tm;
    }

    std::size_t weeks(const TimeModel& model) { return when::monthDays(model.month, model.firstWeekday).size() / 7; }

    // The quick days, as their segments name them.
    std::array<std::string, 3> quickDays() {
      // 5 January 1970 was a Monday.
      return {i18n::tr("notes.page.today"), i18n::tr("notes.page.tomorrow"),
              formatStrftime("%A", calendar(std::chrono::year(1970) / 1 / 5))};
    }

    float fieldWidth(const when::Clock& clock) {
      return clock.hour24 ? Tokens::componentNoteTimeField : Tokens::componentNoteTimeField12;
    }

    // A day in the grid: a round cell, the chosen one filled with the accent's tint.
    Button::ButtonPalette dayPalette(bool chosen, bool inMonth) {
      Button::ButtonPalette out = Button::defaultPalette(ButtonVariant::Ghost);
      const ColorSpec ink = colorSpecFromRole(inMonth || chosen ? ColorRole::Label1 : ColorRole::Label3);
      if (chosen) {
        const ColorSpec tint = colorSpecFromRole(
            ColorRole::Accent,
            isResolvedLightTheme() ? Tokens::componentNoteTimeChosenLight : Tokens::componentNoteTimeChosenDark
        );
        out.normal.bg = tint;
        out.hover.bg = tint;
        out.pressed.bg = tint;
      }
      out.normal.label = ink;
      out.hover.label = ink;
      out.pressed.label = ink;
      return out;
    }

    // The time that the typed text makes of the model's mark; nullopt when it changes nothing or reads as no time.
    std::optional<desk::notes::When> typedTime(const TimeModel& model) {
      if (!model.typed) {
        return std::nullopt;
      }
      std::optional<std::chrono::minutes> time;
      if (!model.typed->empty()) {
        time = when::timeFrom(*model.typed, model.clock);
        if (!time) {
          return std::nullopt;
        }
      } else if (!model.when) {
        return std::nullopt;
      }
      const desk::notes::When out{model.when ? model.when->date : model.today, time};
      return model.when == out ? std::nullopt : std::optional(out);
    }

  } // namespace

  float TimePanel::widthFor(Renderer& renderer, float scale) {
    float widest = 0.0F;
    for (const std::string& name : quickDays()) {
      const TextFont chosen{.weight = FontWeight::SemiBold};
      widest = std::max(widest, renderer.measureText(name, Tokens::typeBody.size * scale, chosen).width);
    }
    // Seven calendar columns, unless the longest quick day would then have less than space_p4 at each side.
    const float segment = std::ceil(widest / scale) + 2.0F * Tokens::spaceP4;
    const float quick = 3.0F * segment + 2.0F * Tokens::componentSegmentedInset;
    return 2.0F * Tokens::spaceP12 + std::max(7.0F * Tokens::sizeControlM, std::ceil(quick / 4.0F) * 4.0F);
  }

  float TimePanel::heightFor(const TimeModel& model) {
    // Padding, quick days, month row, weekday row, weeks, rule, time row, the mark's row, padding.
    return Tokens::spaceP12 + Tokens::sizeControlM + Tokens::spaceP12 + Tokens::sizeControlM + Tokens::spaceP24
        + static_cast<float>(weeks(model)) * Tokens::sizeControlM + Tokens::spaceP12 + Tokens::spaceP2 * 0.5F
        + Tokens::spaceP12 + Tokens::sizeControlM
        + (model.when ? Tokens::spaceP8 + Tokens::typeFootnote.line : 0.0F) + Tokens::spaceP12;
  }

  TimePanel::TimePanel(std::shared_ptr<TimeModel> model, Actions actions, float scale)
      : m_model(std::move(model)), m_actions(std::move(actions)), m_scale(scale), m_height(heightFor(*m_model)),
        m_keys(std::exchange(m_model->keys, TimeModel::Keys::Panel)) {
    const float s = m_scale;
    const float cell = Tokens::sizeControlM * s;

    const std::array<std::string, 3> quick = quickDays();
    m_quick = static_cast<Segmented*>(addChild(ui::segmented({
        .options = std::vector<ui::SegmentedOption>{{.label = quick[0]}, {.label = quick[1]}, {.label = quick[2]}},
        .fontSize = Tokens::typeBody.size, // the control scales it
        .scale = s,
        .equalSegmentWidths = true,
        .height = cell,
        .onChange = [this](std::size_t index) {
          if (m_refreshing) {
            return;
          }
          const Date today = m_model->today;
          choose(index == 0 ? today : index == 1 ? when::plusDays(today, 1) : when::nextMonday(today));
        },
    })));
    m_quick->setSegmentPadding(Tokens::spaceP4); // as widthFor counts it

    m_monthName = static_cast<Label*>(addChild(ui::label({
        .fontSize = Tokens::typeHeadline.size * s,
        .fontWeight = static_cast<FontWeight>(Tokens::typeHeadline.weight),
        .color = colorSpecFromRole(ColorRole::Label1),
    })));
    const auto chevron = [this, cell, s](const char* glyph, const char* name, int months) {
      Button* button = nullptr;
      addChild(ui::button({
          .out = &button,
          .glyph = std::string(glyph),
          .glyphSize = Tokens::sizeSymbol * s,
          .variant = ButtonVariant::Ghost,
          .tooltip = i18n::tr(name),
          .padding = 0.0F,
          .radius = Style::pillRadius(cell, cell),
          .width = cell,
          .height = cell,
          .onClick = [this, months] { browse(months); },
      }));
      button->setGlyphColor(colorSpecFromRole(ColorRole::Label2));
      return button;
    };
    m_previous = chevron("chevron-left", "notes.page.previous-month", -1);
    m_next = chevron("chevron-right", "notes.page.next-month", 1);

    for (std::size_t i = 0; i < m_weekdays.size(); ++i) {
      // 4 January 1970 was a Sunday.
      const Date day = when::plusDays(
          std::chrono::year(1970) / 1 / 4, static_cast<int>((m_model->firstWeekday + i) % 7)
      );
      m_weekdays[i] = static_cast<Label*>(addChild(ui::label({
          .text = StringUtils::truncateUtf8CodePoints(formatStrftime("%a", calendar(day)), 1),
          .fontSize = Tokens::typeCaption.size * s,
          .fontWeight = static_cast<FontWeight>(Tokens::typeCaption.weight),
          .color = colorSpecFromRole(ColorRole::Label3),
      })));
    }

    for (std::size_t i = 0; i < m_cells.size(); ++i) {
      addChild(ui::button({
          .out = &m_cells[i],
          .text = std::string("0"),
          .fontSize = Tokens::typeBody.size * s,
          .contentAlign = ButtonContentAlign::Center,
          .variant = ButtonVariant::Ghost,
          .padding = 0.0F,
          .radius = Style::pillRadius(cell, cell),
          .width = cell,
          .height = cell,
          .onClick = [this, i] {
            if (i < m_days.size()) {
              choose(m_days[i]);
            }
          },
      }));
      // The arrow keys move by day: the cells are no tab stops.
      if (InputArea* area = m_cells[i]->inputArea()) {
        area->setFocusable(false);
      }
    }
    auto dot = std::make_unique<Box>();
    dot->setFill(colorSpecFromRole(ColorRole::Accent));
    const float dotSize = Tokens::componentNoteTimeDot * s;
    dot->setFrameSize(dotSize, dotSize);
    dot->setRadius(Style::pillRadius(dotSize, dotSize));
    m_todayDot = static_cast<Box*>(addChild(std::move(dot)));

    auto rule = std::make_unique<Box>();
    rule->setFill(colorSpecFromRole(ColorRole::Separator));
    m_rule = static_cast<Box*>(addChild(std::move(rule)));

    m_timeLabel = static_cast<Label*>(addChild(ui::label({
        .text = i18n::tr("notes.page.time"),
        .fontSize = Tokens::typeBody.size * s,
        .color = colorSpecFromRole(ColorRole::Label1),
    })));
    addChild(ui::input({
        .out = &m_field,
        .placeholder = i18n::tr("notes.page.time-none"),
        .fontSize = Tokens::typeBody.size * s,
        .controlHeight = cell,
        .horizontalPadding = Tokens::spaceP8 * s, // the field adds its own inner inset
        .clearButtonEnabled = true,
        .surfaceRole = ColorRole::Fill1,
        .width = fieldWidth(m_model->clock) * s,
        .height = cell,
        .onChange = [this](const std::string& text) {
          if (m_refreshing) {
            return;
          }
          m_model->typed = text;
          if (text.empty()) {
            take(); // the clear button leaves the day only
          }
        },
        .onSubmit = [this](const std::string& /*text*/) {
          take();
          m_actions.close();
        },
        .onFocusLoss =
            [this] {
              take();
              // A press that took the keys is still down: a rebuild under it would lose its click, which fits anyway.
              DeferredCall::callLaterIfAlive(m_alive, [this] {
                if (const auto* dispatcher = InputDispatcher::owning(this);
                    dispatcher != nullptr && !dispatcher->pointerCaptured()) {
                  fit();
                }
              });
            },
    }));
    m_field->setCapsule(true);
    m_field->setFontWeight(FontWeight::Medium);

    m_remindsAt = static_cast<Label*>(addChild(ui::label({
        .fontSize = Tokens::typeFootnote.size * s,
        .color = colorSpecFromRole(ColorRole::Label2),
    })));
    addChild(ui::button({
        .out = &m_remove,
        .text = i18n::tr("notes.page.remove-time"),
        .fontSize = Tokens::typeFootnote.size * s,
        .controlHeight = Tokens::sizeControlS * s,
        .variant = ButtonVariant::Ghost,
        .paddingV = 0.0F,
        .paddingH = Tokens::spaceP8 * s,
        .radius = Style::pillRadius(Tokens::sizeControlS * s, Tokens::sizeControlS * s),
        .onClick = [this] {
          m_model->typed.reset();
          write(std::nullopt);
          refresh();
          fit();
        },
    }));
    Button::ButtonPalette link = Button::defaultPalette(ButtonVariant::Ghost);
    for (auto* state : {&link.normal, &link.hover, &link.pressed}) {
      state->label = colorSpecFromRole(ColorRole::AccentText);
    }
    m_remove->setCustomPalette(std::move(link));
    if (m_remove->label() != nullptr) {
      m_remove->label()->setFontWeight(FontWeight::Medium);
    }
    refresh();
  }

  void TimePanel::refresh() {
    m_refreshing = true;
    const TimeModel& model = *m_model;
    const Date today = model.today;
    const std::optional<Date> chosen = model.when ? std::optional(model.when->date) : std::nullopt;

    if (chosen == today) {
      m_quick->setSelectedIndex(0);
    } else if (chosen == when::plusDays(today, 1)) {
      m_quick->setSelectedIndex(1);
    } else if (chosen == when::nextMonday(today)) {
      m_quick->setSelectedIndex(2);
    } else {
      m_quick->clearSelection();
    }

    std::tm first = calendar(model.month / std::chrono::day(1));
#ifdef __GLIBC__
    (void)m_monthName->setText(formatStrftime("%OB %Y", first));
#else
    (void)m_monthName->setText(formatStrftime("%B %Y", first));
#endif

    m_days = when::monthDays(model.month, model.firstWeekday);
    m_todayDot->setVisible(false);
    for (std::size_t i = 0; i < m_cells.size(); ++i) {
      const bool used = i < m_days.size();
      m_cells[i]->setVisible(used);
      if (!used) {
        continue;
      }
      const Date& day = m_days[i];
      const bool picked = chosen == day;
      m_cells[i]->setText(std::to_string(static_cast<unsigned>(day.day())));
      m_cells[i]->setCustomPalette(dayPalette(picked, day.month() == model.month.month()));
      if (m_cells[i]->label() != nullptr) {
        m_cells[i]->label()->setFontWeight(
            picked ? static_cast<FontWeight>(Tokens::typeHeadline.weight) : FontWeight::Normal
        );
      }
    }
    const std::string time = model.when && model.when->time ? when::timeText(*model.when->time, model.clock) : std::string();
    if (m_field->value() != time) {
      m_field->setValue(time);
    }
    m_remove->setVisible(model.when.has_value());
    const bool reminds = model.reminds && model.when && when::ahead(*model.when, std::time(nullptr));
    m_remindsAt->setVisible(reminds);
    if (reminds) {
      (void)m_remindsAt->setText(
          i18n::tr("notes.page.reminds-at", "time", when::timeText(*model.when->time, model.clock))
      );
    }
    m_refreshing = false;
    markLayoutDirty();
  }

  void TimePanel::doLayout(Renderer& renderer) {
    const float s = m_scale;
    const float pad = Tokens::spaceP12 * s;
    const float cell = Tokens::sizeControlM * s;
    const float content = (widthFor(renderer, s) - 2.0F * Tokens::spaceP12) * s;
    const float column = content / 7.0F; // of the calendar
    const auto centred = [](float at, float room, float size) { return at + std::round((room - size) * 0.5F); };

    float y = pad;
    m_quick->setPosition(pad, y);
    m_quick->setSize(content, cell);
    m_quick->layout(renderer);
    y += cell + pad;

    m_monthName->measure(renderer);
    m_monthName->setPosition(pad + Tokens::spaceP8 * s, centred(y, cell, m_monthName->height()));
    m_previous->setPosition(pad + content - 2.0F * cell, y);
    m_previous->layout(renderer);
    m_next->setPosition(pad + content - cell, y);
    m_next->layout(renderer);
    y += cell;

    const float weekdayRow = Tokens::spaceP24 * s;
    for (std::size_t i = 0; i < m_weekdays.size(); ++i) {
      m_weekdays[i]->measure(renderer);
      m_weekdays[i]->setPosition(
          centred(pad + static_cast<float>(i) * column, column, m_weekdays[i]->width()),
          centred(y, weekdayRow, m_weekdays[i]->height())
      );
    }
    y += weekdayRow;

    for (std::size_t i = 0; i < m_days.size(); ++i) {
      const float x = centred(pad + static_cast<float>(i % 7) * column, column, cell);
      const float top = y + static_cast<float>(i / 7) * cell;
      m_cells[i]->setPosition(x, top);
      m_cells[i]->layout(renderer);
      if (m_days[i] == m_model->today) {
        const float size = m_todayDot->width();
        m_todayDot->setVisible(true);
        m_todayDot->setPosition(centred(x, cell, size), top + cell - Tokens::spaceP4 * s - size);
      }
    }
    y += static_cast<float>(m_days.size() / 7) * cell + pad;

    const float line = std::max(1.0F, std::round(s));
    m_rule->setPosition(pad, y);
    m_rule->setFrameSize(content, line);
    y += line + pad;

    m_timeLabel->measure(renderer);
    m_timeLabel->setPosition(pad + Tokens::spaceP8 * s, centred(y, cell, m_timeLabel->height()));
    // As wide as its words: they grow with the text.
    const float field = fieldWidth(m_model->clock) * std::max(1.0F, renderer.textScale()) * s;
    m_field->setPosition(pad + content - field, y);
    m_field->setSize(field, cell);
    m_field->layout(renderer);
    y += cell + Tokens::spaceP8 * s;

    // The row is one footnote line high; the button reaches past it into the gaps around.
    m_remindsAt->measure(renderer);
    m_remindsAt->setPosition(pad + Tokens::spaceP8 * s, centred(y, Tokens::typeFootnote.line * s, m_remindsAt->height()));
    m_remove->layout(renderer);
    m_remove->setPosition(
        pad + content - m_remove->width(), centred(y, Tokens::typeFootnote.line * s, m_remove->height())
    );

    if (m_keys != TimeModel::Keys::Panel) {
      if (auto* dispatcher = InputDispatcher::owning(this)) {
        const TimeModel::Keys keys = std::exchange(m_keys, TimeModel::Keys::Panel);
        dispatcher->setFocus(
            keys == TimeModel::Keys::Quick          ? m_quick->focusArea()
                : keys == TimeModel::Keys::Previous ? m_previous->inputArea()
                : keys == TimeModel::Keys::Next     ? m_next->inputArea()
                                                    : m_remove->inputArea()
        );
      }
    }
  }

  void TimePanel::write(const std::optional<desk::notes::When>& when) {
    m_model->typed.reset();
    if (!m_actions.write(when)) {
      return;
    }
    m_model->when = when;
    if (when) {
      m_model->month = when->date.year() / when->date.month();
    }
  }

  void TimePanel::choose(const Date& date) {
    write(desk::notes::When{date, m_model->when ? m_model->when->time : std::nullopt});
    refresh();
    fit();
  }

  void TimePanel::browse(int months) {
    const Date first = when::plusMonths(m_model->month / std::chrono::day(1), months);
    m_model->month = first.year() / first.month();
    refresh();
    fit();
  }

  void TimePanel::fit() {
    if (heightFor(*m_model) == m_height) {
      return;
    }
    m_height = heightFor(*m_model);
    const auto has = [](InputArea* area) { return area != nullptr && area->focused(); };
    m_model->keys = has(m_quick->focusArea())    ? TimeModel::Keys::Quick
        : has(m_previous->inputArea())           ? TimeModel::Keys::Previous
        : has(m_next->inputArea())               ? TimeModel::Keys::Next
        : has(m_remove->inputArea()) && m_model->when ? TimeModel::Keys::Remove
                                                 : TimeModel::Keys::Panel;
    m_actions.resize();
  }

  void TimePanel::take() {
    if (const std::optional<desk::notes::When> when = typedTime(*m_model)) {
      write(*when);
    }
    m_model->typed.reset();
    refresh();
  }

  bool TimePanel::handlePopoverKey(const KeyboardEvent& event) {
    if (!event.pressed || event.modifiers != 0 || event.preedit) {
      return false;
    }
    if (m_field->inputArea()->focused()) {
      return false; // the field's own keys; Enter submits it
    }
    const bool onQuick = m_quick->focusArea() != nullptr && m_quick->focusArea()->focused();
    const bool onChevron = (m_previous->inputArea() != nullptr && m_previous->inputArea()->focused())
        || (m_next->inputArea() != nullptr && m_next->inputArea()->focused());
    const bool onRemove = m_remove->inputArea() != nullptr && m_remove->inputArea()->focused();
    const Date from = m_model->when ? m_model->when->date : m_model->today;
    const std::uint32_t key = event.sym;
    if (onQuick && (KeySymbol::isLeft(key) || KeySymbol::isRight(key))) {
      if (m_quick->selectedIndex() < 3) {
        return false;
      }
      m_quick->setSelectedIndex(0); // no quick day is chosen: an arrow starts at the first
      return true;
    }
    if (KeySymbol::isLeft(key)) {
      choose(when::plusDays(from, -1));
    } else if (KeySymbol::isRight(key)) {
      choose(when::plusDays(from, 1));
    } else if (KeySymbol::isUp(key)) {
      choose(when::plusDays(from, -7));
    } else if (KeySymbol::isDown(key)) {
      choose(when::plusDays(from, 7));
    } else if (KeySymbol::isPageUp(key)) {
      choose(when::plusMonths(from, -1));
    } else if (KeySymbol::isPageDown(key)) {
      choose(when::plusMonths(from, 1));
    } else if (KeySymbol::isEnter(key) && !onChevron && !onRemove) {
      m_actions.close();
    } else {
      return false;
    }
    return true;
  }

} // namespace notes
