#include "shell/desktop/cards/notes_card.h"

#include "config/config_service.h"
#include "config/locale_settings.h"
#include "i18n/i18n.h"
#include "notes/notes_service.h"
#include "shell/desktop/cards/card_color.h"
#include "shell/desktop/cards/card_samples.h"
#include "system/app_open.h"
#include "time/time_format.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace desktop_cards {

  namespace {

    using desktop_widgets::WidgetSize;

    constexpr const char* kNotesApp = "dev.andromeda.Notes";
    // The tick on a ticked line's white circle.
    constexpr Color kOnCheck{22.0F / 255.0F, 26.0F / 255.0F, 36.0F / 255.0F, 1.0F};
    constexpr float kCheck = 16.0F;
    // From one line of a paragraph to the next.
    constexpr float kLine = 20.0F;
    // How far down the card its lines may reach, from its lower edge.
    constexpr float kFoot = 14.0F;
    // A paragraph leaves room for what follows it.
    constexpr int kWrap = 3;

    struct Place {
      float left = 0.0F;
      float titleY = 0.0F;
      CardText title = CardText::Track;
      // The first line, and from one to the next.
      float top = 0.0F;
      float pitch = 0.0F;
    };

    Place placeOf(WidgetSize size) {
      switch (size) {
      case WidgetSize::Large:
        return {.left = 20.0F, .titleY = 16.0F, .title = CardText::TrackLarge, .top = 52.0F, .pitch = 26.0F};
      case WidgetSize::Medium:
        return {.left = 20.0F, .titleY = 16.0F, .title = CardText::TrackMedium, .top = 46.0F, .pitch = 25.0F};
      case WidgetSize::Small:
      case WidgetSize::Mini:
        break;
      }
      return {.left = 16.0F, .titleY = 14.0F, .title = CardText::Track, .top = 40.0F, .pitch = 21.0F};
    }

  } // namespace

  NotesCard::NotesCard(WidgetSize size, NotesService& notes, NotesSettings settings, const ConfigService* config)
      : WidgetCard(size), m_notes(notes), m_settings(std::move(settings)), m_config(config) {}

  NotesCard::~NotesCard() {
    if (m_callback.has_value()) {
      m_notes.removeChangeCallback(*m_callback);
      m_notes.stop();
    }
  }

  void NotesCard::build(Node& content) {
    if (sampled()) {
      m_facts = sample::note();
    } else {
      m_callback = m_notes.addChangeCallback([this](const std::vector<desk::notes::TimedLine>&) { read(); });
      m_notes.start();
      read();
    }
    setGlassInks({{.ink = white(kInkDimmed)}, {.ink = kAmber}});
    setCardAction(i18n::tr("desktop-widgets.cards.notes.open"), [this] { open(); });
    m_note = content.addChild(ui::node({}));
    m_title = addText(*m_note);
    m_more = addText(*m_note);
    m_rows.resize(notesRows(size()));
    for (std::size_t i = 0; i < m_rows.size(); ++i) {
      RowNodes& row = m_rows[i];
      if (size() == WidgetSize::Medium || size() == WidgetSize::Large) {
        row.button = makeButton(*m_note, [this, i] { toggle(i); });
      }
      row.ring = static_cast<Box*>(m_note->addChild(ui::box({})));
      row.ring->setHitTestVisible(false);
      row.tick = static_cast<Glyph*>(row.ring->addChild(std::make_unique<Glyph>()));
      row.words = addText(*m_note);
      row.when = addText(*m_note);
    }
  }

  void NotesCard::read() {
    m_notes.ask<NotesFacts>(
        [settings = m_settings, rows = notesRows(size())](desk::notes::Index& index, desk::notes::Store& store) {
          return readNotes(index, store, settings, rows);
        },
        [this, alive = std::weak_ptr<int>(m_alive)](NotesFacts facts) {
          if (!alive.expired() && facts != m_facts) {
            m_facts = std::move(facts);
            requestUpdate();
          }
        }
    );
  }

  void NotesCard::toggle(std::size_t row) {
    if (sampled() || row >= m_facts.lines.size()) {
      return;
    }
    const NotesFactLine& line = m_facts.lines[row];
    m_notes.run(
        [note = line.note,
         edit = desk::notes::CheckLine{.line = {.content = line.content, .index = line.index}, .done = !line.done}](
            desk::notes::Index&, desk::notes::Store& store
        ) { (void)store.edit(note, edit); },
        // What the file holds now, also when the line had changed and nothing was ticked.
        [this, alive = std::weak_ptr<int>(m_alive)] {
          if (!alive.expired()) {
            read();
          }
        }
    );
  }

  void NotesCard::open() const {
    if (m_facts.note.empty()) {
      (void)app_open::launch(kNotesApp);
      return;
    }
    // The app opens a note at a line; its first is the note itself.
    if (!app_open::action(kNotesApp, "open-note", {m_facts.note.string(), "0", ""}, {})) {
      (void)app_open::launch(kNotesApp);
    }
  }

  NotesInput NotesCard::input() const {
    NotesInput out{.facts = m_facts, .settings = m_settings};
    out.now = sampled() ? sample::now() : std::chrono::system_clock::now();
    if (m_config != nullptr) {
      const std::string& format = localeSettings(m_config->config()).timeFormat;
      out.hour24 = format.empty() || formatIs24Hour(format);
    }
    return out;
  }

  bool NotesCard::sync() {
    NotesCardData card = notesCard(input());
    if (m_synced && card == m_card) {
      return false;
    }
    m_synced = true;
    m_card = std::move(card);
    return true;
  }

  std::optional<std::chrono::milliseconds> NotesCard::nextChange() const {
    return sampled() ? std::nullopt : notesNextChange(input());
  }

  void NotesCard::present(Renderer& renderer) {
    showNotice(renderer, m_card.notice, [this] { open(); });
    m_note->setVisible(m_card.ready);
    for (RowNodes& row : m_rows) {
      row.ring->setVisible(false);
      row.words->setVisible(false);
      row.when->setVisible(false);
      if (row.button != nullptr) {
        row.button->setVisible(false);
      }
    }
    if (!m_card.ready) {
      return;
    }
    const Place place = placeOf(size());
    const CardUnits card = cardUnits(size());
    const float right = card.width - place.left;
    const float bottom = card.height - kFoot;
    const bool small = place.title == CardText::Track;
    // The small card has no room beside its title.
    textRight(
        *m_more, renderer, CardText::Footnote, small ? std::string() : m_card.more, right, place.titleY + 3.0F, 96.0F,
        kInkDimmed
    );
    const float more = m_more->visible() ? std::ceil(m_more->width() / px(1.0F)) + 8.0F : 0.0F;
    text(*m_title, renderer, place.title, m_card.title, place.left, place.titleY, right - place.left - more);

    float y = place.top;
    for (std::size_t i = 0; i < m_card.lines.size() && i < m_rows.size() && y + kLine <= bottom; ++i) {
      const NotesLine& line = m_card.lines[i];
      RowNodes& row = m_rows[i];
      const float left = place.left + (line.check ? kCheck + 8.0F : 0.0F);
      textRight(*row.when, renderer, CardText::Footnote, line.when, right, y + 2.0F, 72.0F, kInkDimmed);
      if (line.due) {
        row.when->setColor(kAmber);
      }
      const float when = row.when->visible() ? std::ceil(row.when->width() / px(1.0F)) + 8.0F : 0.0F;
      text(
          *row.words, renderer, line.heading ? CardText::Track : CardText::Body, line.words, left, y,
          right - left - when, line.done ? kInkDimmed : kInk
      );
      const float one = row.words->height();
      const int room = static_cast<int>((bottom - y) / kLine);
      row.words->setMaxLines(std::clamp(room, 1, kWrap));
      row.words->measure(renderer);
      if (line.check) {
        const float ringY = y + (kLine - kCheck) * 0.5F;
        row.ring->setVisible(true);
        row.ring->setPosition(std::round(px(place.left)), std::round(px(ringY)));
        row.ring->setSize(px(kCheck), px(kCheck));
        row.ring->setRadius(px(kCheck * 0.5F));
        row.ring->setFill(white(line.done ? kInkSecondary : 0.0F));
        row.ring->setBorder(white(line.done ? 0.0F : kInkDimmed), px(1.5F));
        row.tick->setVisible(line.done);
        row.tick->setGlyph("check");
        row.tick->setGlyphSize(px(Tokens::spaceP12));
        row.tick->setColor(kOnCheck);
        row.tick->measure(renderer);
        row.tick->setPosition(
            std::round((px(kCheck) - row.tick->width()) * 0.5F), std::round((px(kCheck) - row.tick->height()) * 0.5F)
        );
        if (row.button != nullptr) {
          row.button->setVisible(true);
          row.button->place(px(1.0F), place.left - 4.0F, ringY - 4.0F, 24.0F, 24.0F, 12.0F);
          row.button->setName(line.checkName);
        }
      }
      y += place.pitch + std::max(0.0F, row.words->height() - one) / px(1.0F);
    }
  }

} // namespace desktop_cards
