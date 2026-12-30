#pragma once

#include "shell/desktop/cards/notes_card_model.h"
#include "shell/desktop/cards/widget_card.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

class Box;
class ConfigService;
class Glyph;
class Input;
class Label;
class NotesService;

namespace desktop_cards {

  // The Notes card: the first lines of a note, or the open key points, with checks that tick the line in its file. As
  // the To-do card it shows a list of tasks, and a field that adds one.
  class NotesCard : public WidgetCard {
  public:
    NotesCard(
        desktop_widgets::WidgetSize size, NotesService& notes, NotesSettings settings, const ConfigService* config
    );
    ~NotesCard() override;

    // Takes the ticked tasks out of a list.
    [[nodiscard]] std::optional<MenuAction> menuAction() override;

  protected:
    void build(Node& content) override;
    bool sync() override;
    void present(Renderer& renderer) override;
    [[nodiscard]] std::optional<std::chrono::milliseconds> nextChange() const override;

  private:
    struct RowNodes {
      Box* ring = nullptr;
      Glyph* tick = nullptr;
      Label* words = nullptr;
      Label* when = nullptr;
      // Over the check; the small card is one button.
      std::unique_ptr<Button> button;
    };

    [[nodiscard]] NotesInput input() const;
    void read();
    void toggle(std::size_t row);
    void open() const;
    void add(const std::string& typed);
    void presentField(Renderer& renderer);

    NotesService& m_notes;
    NotesSettings m_settings;
    const ConfigService* m_config;
    std::optional<std::uint64_t> m_callback;
    // An answer of the notes worker may come when the card is gone.
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);

    NotesFacts m_facts;
    NotesCardData m_card;
    bool m_synced = false;

    Node* m_note = nullptr;
    Label* m_title = nullptr;
    Label* m_more = nullptr;
    std::vector<RowNodes> m_rows;
    Label* m_empty = nullptr;
    // Where a list takes a new task.
    Box* m_fieldBack = nullptr;
    Input* m_field = nullptr;
    // What is on its way to the note: a second Enter does not send it again.
    std::string m_adding;
  };

} // namespace desktop_cards
