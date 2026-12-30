#pragma once

#include "config/widget_setting_value.h"
#include "notes/capture.h"
#include "notes/index.h"
#include "notes/note.h"
#include "notes/store.h"
#include "shell/desktop/cards/card_model.h"
#include "widgets/widget_grid.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace desktop_cards {

  // The note last written, one note of the user's choice, the open key points of all notes, or a list of tasks: the
  // check lines of the note with its name, which the first task makes.
  enum class NotesShow : std::uint8_t { Latest, One, Points, Tasks };

  struct NotesSettings {
    NotesShow show = NotesShow::Latest;
    // Of the one note, inside the Notes folder; empty until one inside it is chosen.
    std::filesystem::path note;
    // The name of the list of tasks.
    std::string list;

    bool operator==(const NotesSettings&) const = default;
  };

  // `folder` is the Notes folder: the saved path is a whole one.
  [[nodiscard]] NotesSettings notesSettingsFrom(
      const std::unordered_map<std::string, WidgetSettingValue>& settings, const std::filesystem::path& folder
  );
  [[nodiscard]] NotesSettings taskSettingsFrom(const std::unordered_map<std::string, WidgetSettingValue>& settings);

  // One line as it stands in its note.
  struct NotesFactLine {
    std::filesystem::path note;
    std::size_t index = 0;
    std::string content;
    std::string words;
    desk::notes::LineKind kind = desk::notes::LineKind::Text;
    bool done = false;
    std::optional<desk::notes::When> when;

    bool operator==(const NotesFactLine&) const = default;
  };

  enum class NotesFound : std::uint8_t { Unread, NoNotes, NotChosen, Gone, Read };

  // What a card of one size could need of the notes.
  struct NotesFacts {
    NotesFound found = NotesFound::Unread;
    std::filesystem::path note;
    std::string title;
    std::vector<NotesFactLine> lines;
    // Open key points or tasks beyond `lines`.
    std::size_t more = 0;
    // The ticked tasks of the list, shown or not.
    std::size_t ticked = 0;

    bool operator==(const NotesFacts&) const = default;
  };

  // How many lines a card has room for.
  [[nodiscard]] std::size_t notesRows(desktop_widgets::WidgetSize size, NotesShow show);

  // Reads the files, so it runs on the notes worker.
  [[nodiscard]] NotesFacts readNotes(
      const desk::notes::Index& index, const desk::notes::Store& store, const NotesSettings& settings, std::size_t rows
  );

  // The tasks as typed, one a line, go to the end of the list; a list that is not there yet is made. These two write
  // the files, so they run on the notes worker.
  bool addTasks(
      desk::notes::Index& index, desk::notes::Store& store, const std::string& list,
      std::vector<desk::notes::CaptureLine> tasks
  );
  // Takes the ticked tasks out of the list.
  bool clearTicked(desk::notes::Index& index, desk::notes::Store& store, const std::string& list);

  struct NotesInput {
    NotesFacts facts;
    NotesSettings settings;
    bool hour24 = true;
    std::chrono::system_clock::time_point now;
  };

  struct NotesLine {
    std::string words;
    bool heading = false;
    bool check = false;
    bool done = false;
    // Its day or time; empty on a ticked line.
    std::string when;
    bool due = false;
    // What the screen reader says for its check.
    std::string checkName;

    bool operator==(const NotesLine&) const = default;
  };

  struct NotesCardData {
    CardNotice notice;
    bool ready = false;
    std::string title;
    std::string more;
    // In place of the lines of a list without tasks.
    std::string empty;
    // As in the facts, one for one.
    std::vector<NotesLine> lines;

    bool operator==(const NotesCardData&) const = default;
  };

  [[nodiscard]] NotesCardData notesCard(const NotesInput& input);

  // How long until a day or time on the card reads differently; empty when it shows none.
  [[nodiscard]] std::optional<std::chrono::milliseconds> notesNextChange(const NotesInput& input);

} // namespace desktop_cards
