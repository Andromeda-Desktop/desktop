#include "notes/capture.h"

#include "time/time_format.h"

#include <algorithm>
#include <format>
#include <utility>

namespace desk::notes {

  namespace {

    constexpr std::string_view kBlank = " \t";
    constexpr std::string_view kClauseEnd = ",;:";

    std::string_view trimmed(std::string_view text) {
      const std::size_t begin = text.find_first_not_of(kBlank);
      if (begin == std::string_view::npos) {
        return {};
      }
      return text.substr(begin, text.find_last_not_of(kBlank) - begin + 1);
    }

    // The words left of a line once the phrase between `left` and `right` is out.
    std::string without(std::string_view left, std::string_view right) {
      left = trimmed(left);
      right = trimmed(right);
      if (left.ends_with('(') && right.starts_with(')')) {
        left = trimmed(left.substr(0, left.size() - 1));
        right = trimmed(right.substr(1));
      }
      if (left.empty()) {
        while (!right.empty() && kClauseEnd.contains(right.front())) {
          right = trimmed(right.substr(1));
        }
        return std::string(right);
      }
      const bool closes = !right.empty() && std::string_view(".,;:!?)").contains(right.front());
      if (right.empty() || closes) {
        while (!left.empty() && kClauseEnd.contains(left.back())) {
          left = trimmed(left.substr(0, left.size() - 1));
        }
        return std::string(left) + std::string(right);
      }
      return std::string(left) + " " + std::string(right);
    }

    // The line as the note has it; nullopt when it cannot be one line of a note.
    std::optional<std::string> written(const CaptureLine& line, bool keyPoint) {
      if (line.words.empty()) {
        return std::string();
      }
      const bool check = keyPoint || line.when;
      const std::string content = check ? checkLine(line.words) : line.words;
      if (content.empty()) {
        return std::string();
      }
      Note note = Note::parse("");
      if (!note.addLine(0, content)) {
        return std::nullopt;
      }
      if (line.when && !note.setWhen(0, line.when)) {
        return std::nullopt;
      }
      if (keyPoint && !note.setKey(0, true)) {
        return std::nullopt;
      }
      return note.lines().front().content;
    }

    // A new note's text: its front matter, its title line, and the lines under it.
    std::expected<std::string, Failure>
    newNote(Note note, const CaptureLine& title, const std::vector<std::string>& lines) {
      const std::string check = checkLine(title.words);
      std::string_view words = trimmed(std::string_view(check).substr(std::min(check.find(']') + 1, check.size())));
      while (!words.empty() && words.front() == '#') {
        words = trimmed(words.substr(1));
      }
      if (words.empty()) {
        words = title.words;
      }
      const std::size_t at = note.lines().size();
      if (!note.addLine(at, "# " + std::string(words)) || (title.when && !note.setWhen(at, title.when))) {
        return std::unexpected(Failure::Refused);
      }
      for (const std::string& line : lines) {
        if (!note.addLine(note.lines().size(), line)) {
          return std::unexpected(Failure::Refused);
        }
      }
      return note.text();
    }

  } // namespace

  std::vector<CaptureLine> captureLines(std::string_view text, const std::optional<Phrase>& phrase) {
    std::vector<CaptureLine> lines;
    for (std::size_t begin = 0; begin <= text.size();) {
      const std::size_t end = std::min(text.find('\n', begin), text.size());
      const std::string_view whole = text.substr(begin, end - begin);
      CaptureLine line{std::string(trimmed(whole)), std::nullopt};
      if (phrase && phrase->range.begin >= begin && phrase->range.end <= end) {
        line.when = phrase->when;
        std::string rest = without(
            text.substr(begin, phrase->range.begin - begin), text.substr(phrase->range.end, end - phrase->range.end)
        );
        if (!checkLine(rest).empty()) {
          line.words = std::move(rest);
        }
      }
      std::erase(line.words, '\r');
      lines.push_back(std::move(line));
      begin = end + 1;
    }
    const auto blank = [](const CaptureLine& line) { return checkLine(line.words).empty(); };
    lines.erase(std::ranges::find_if_not(lines.rbegin(), lines.rend(), blank).base(), lines.end());
    lines.erase(lines.begin(), std::ranges::find_if_not(lines, blank));
    return lines;
  }

  DayNote dayNoteAt(std::time_t now, std::string_view titleFormat) {
    std::tm local{};
    localtime_r(&now, &local);
    return {dateAt(now), formatStrftime(titleFormat, local)};
  }

  std::expected<std::filesystem::path, Failure> capture(const Index& index, Store& store, const Capture& what) {
    if (what.lines.empty()) {
      return std::unexpected(Failure::Refused);
    }
    const bool isNew = std::holds_alternative<NewNote>(what.target);
    std::vector<std::string> lines;
    for (std::size_t i = isNew ? 1 : 0; i < what.lines.size(); ++i) {
      auto line = written(what.lines[i], what.keyPoint);
      if (!line) {
        return std::unexpected(Failure::Refused);
      }
      lines.push_back(std::move(*line));
    }
    const auto create = [&store](const std::expected<std::string, Failure>& text)
        -> std::expected<std::filesystem::path, Failure> {
      if (!text) {
        return std::unexpected(text.error());
      }
      const auto made = store.create("", *text);
      if (!made) {
        return std::unexpected(made.error());
      }
      return made->path;
    };

    if (const auto* note = std::get_if<std::filesystem::path>(&what.target)) {
      const auto edited = store.edit(*note, AppendLines{std::move(lines)});
      if (!edited) {
        return std::unexpected(edited.error());
      }
      return edited->path;
    }
    if (const auto* today = std::get_if<DayNote>(&what.target)) {
      if (const auto found = index.captureTargets(today->day).today) {
        // Gone since the index saw it: a new one is made.
        const auto edited = store.edit(found->path, AppendLines{lines});
        if (edited) {
          return edited->path;
        }
        if (edited.error() != Failure::Missing) {
          return std::unexpected(edited.error());
        }
      }
      Note note = Note::parse("");
      if (!note.setField("day", std::format("{:%F}", today->day))) {
        return std::unexpected(Failure::Refused);
      }
      return create(newNote(std::move(note), {today->title, std::nullopt}, lines));
    }
    return create(newNote(Note::parse(""), what.lines.front(), lines));
  }

} // namespace desk::notes
