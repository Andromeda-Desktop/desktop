#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace andromeda {

  // Where dictated words go; the values of dsk_shell_v1.dictation.
  enum class DictationState : uint8_t { Off, Ready, NoField, Protected, Composing, KeysOnly };

  // What stands before the cursor, or before the selection the words replace. Unknown: the field does not say.
  enum class DictationBefore : uint8_t { Unknown, Blank, Text };

  // From a field's surrounding text; `cursor` and `anchor` are byte offsets into it. Blank: nothing or white space.
  [[nodiscard]] DictationBefore dictationBefore(std::string_view surrounding, size_t cursor, size_t anchor);

  // What the focused window offers the words.
  struct DictationTarget {
    uintptr_t field = 0;    // the enabled text input of the focused surface, 0 without one
    uintptr_t surface = 0;  // has the keyboard, 0 when none does
    bool textInput = false; // its client has a text input
    bool secret = false;    // the field is a password or PIN field
    bool composing = false; // the input method shows a preedit in it
    DictationBefore before = DictationBefore::Unknown;
  };

  struct DictationEdit {
    enum class Kind : uint8_t {
      Preedit, // replaces the field's preedit; an empty text removes it
      Commit,  // removes the preedit and inserts the text
      Type,    // the text as key presses, for a window without text input
    };
    Kind kind = Kind::Preedit;
    uintptr_t field = 0;
    std::string text;
  };

  // Voice typing: which state it is in and which field shows its preedit. Every call returns what to send, in order.
  class Dictation {
  public:
    using Edits = std::vector<DictationEdit>;

    // Also while one runs: its preedit goes first.
    [[nodiscard]] Edits start(const DictationTarget& target);
    [[nodiscard]] Edits end();
    [[nodiscard]] Edits retarget(const DictationTarget& target);
    // `field` is about to lose the focus or to go: nothing more reaches it.
    [[nodiscard]] Edits leave(uintptr_t field);
    [[nodiscard]] Edits preedit(std::string_view text);
    [[nodiscard]] Edits commit(std::string_view text);

    [[nodiscard]] DictationState state() const { return m_state; }
    [[nodiscard]] bool running() const { return m_state != DictationState::Off; }
    // The preedit `field` shows, empty for any other field.
    [[nodiscard]] const std::string& preeditOf(uintptr_t field) const;
    // Whether the shell has to hear the state: it changed, the words got another target, or it just started.
    [[nodiscard]] bool announce();

  private:
    // Where the words go, as the shell tells targets apart; all 0 while they go nowhere.
    struct Heard {
      DictationState state = DictationState::Off;
      uintptr_t field = 0;
      uintptr_t surface = 0;
      bool operator==(const Heard&) const = default;
    };

    // The one place the state changes.
    void enter(DictationState state, const DictationTarget& target, Edits& out);
    void removePreedit(Edits& out);
    // `text` as it goes into the field: the recognizer starts each text with a space, which the first text of a run or
    // after a move loses unless other text stands before it.
    [[nodiscard]] std::string_view placed(std::string_view text);

    DictationState m_state = DictationState::Off;
    uintptr_t m_field = 0;  // takes the words while Ready
    uintptr_t m_holder = 0; // shows m_preedit
    std::string m_preedit;
    uintptr_t m_atField = 0; // where the last retarget pointed, for noticing a move
    uintptr_t m_atSurface = 0;
    DictationBefore m_before = DictationBefore::Unknown;
    bool m_fresh = true; // no words went in since the run started or the target moved
    // Whether the words now running lose their space: held so preedit and commit agree.
    std::optional<bool> m_trim;
    Heard m_now;
    std::optional<Heard> m_heard;
  };

} // namespace andromeda
