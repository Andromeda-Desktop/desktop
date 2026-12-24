#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace andromeda {

  // Where dictated words go; the values of dsk_shell_v1.dictation.
  enum class DictationState : uint8_t { Off, Ready, NoField, Protected, Composing, KeysOnly };

  // What the focused window offers the words.
  struct DictationTarget {
    uintptr_t field = 0;    // the enabled text input of the focused surface, 0 without one
    bool surface = false;   // a surface has the keyboard
    bool textInput = false; // its client has a text input
    bool secret = false;    // the field is a password or PIN field
    bool composing = false; // the input method shows a preedit in it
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

  private:
    // The one place the state changes.
    void enter(DictationState state, uintptr_t field, Edits& out);
    void removePreedit(Edits& out);

    DictationState m_state = DictationState::Off;
    uintptr_t m_field = 0;  // takes the words while Ready
    uintptr_t m_holder = 0; // shows m_preedit
    std::string m_preedit;
  };

} // namespace andromeda
