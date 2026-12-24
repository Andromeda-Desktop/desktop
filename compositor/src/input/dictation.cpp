#include "input/dictation.h"

namespace andromeda {

  namespace {
    DictationState stateFor(const DictationTarget& target) {
      if (!target.surface) {
        return DictationState::NoField;
      }
      if (target.field == 0) {
        return target.textInput ? DictationState::NoField : DictationState::KeysOnly;
      }
      if (target.secret) {
        return DictationState::Protected;
      }
      return target.composing ? DictationState::Composing : DictationState::Ready;
    }
  } // namespace

  Dictation::Edits Dictation::start(const DictationTarget& target) {
    Edits out;
    removePreedit(out);
    m_heard.reset();
    enter(stateFor(target), target, out);
    return out;
  }

  Dictation::Edits Dictation::end() {
    Edits out;
    enter(DictationState::Off, {}, out);
    return out;
  }

  Dictation::Edits Dictation::retarget(const DictationTarget& target) {
    Edits out;
    if (running()) {
      enter(stateFor(target), target, out);
    }
    return out;
  }

  bool Dictation::announce() {
    if (m_heard == m_now) {
      return false;
    }
    m_heard = m_now;
    return true;
  }

  Dictation::Edits Dictation::leave(uintptr_t field) {
    Edits out;
    if (field == 0) {
      return out;
    }
    if (m_holder == field) {
      removePreedit(out);
    }
    if (m_field == field) {
      m_field = 0;
    }
    return out;
  }

  Dictation::Edits Dictation::preedit(std::string_view text) {
    Edits out;
    if (m_state != DictationState::Ready || m_field == 0) {
      return out;
    }
    if (text.empty()) {
      removePreedit(out);
      return out;
    }
    m_holder = m_field;
    m_preedit = text;
    out.push_back({.kind = DictationEdit::Kind::Preedit, .field = m_field, .text = m_preedit});
    return out;
  }

  Dictation::Edits Dictation::commit(std::string_view text) {
    Edits out;
    switch (m_state) {
    case DictationState::Ready:
      if (m_field == 0) {
        break;
      }
      if (text.empty()) {
        removePreedit(out);
        break;
      }
      m_holder = 0;
      m_preedit.clear();
      out.push_back({.kind = DictationEdit::Kind::Commit, .field = m_field, .text = std::string(text)});
      break;
    case DictationState::KeysOnly:
      if (!text.empty()) {
        out.push_back({.kind = DictationEdit::Kind::Type, .field = 0, .text = std::string(text)});
      }
      break;
    case DictationState::Off:
    case DictationState::NoField:
    case DictationState::Protected:
    case DictationState::Composing:
      break;
    }
    return out;
  }

  const std::string& Dictation::preeditOf(uintptr_t field) const {
    static const std::string none;
    return field != 0 && field == m_holder ? m_preedit : none;
  }

  void Dictation::enter(DictationState state, const DictationTarget& target, Edits& out) {
    const uintptr_t field = target.field;
    if (m_holder != 0 && !(state == DictationState::Ready && field == m_holder)) {
      if (state == DictationState::Composing && field == m_holder) {
        // The input method's preedit has replaced it: removing ours would remove that one.
        m_holder = 0;
        m_preedit.clear();
      } else {
        removePreedit(out);
      }
    }
    m_state = state;
    m_field = state == DictationState::Ready ? field : 0;
    // One text input serves all of a client's windows, so the surface is part of which field it is.
    const bool goes = state != DictationState::Off && state != DictationState::NoField;
    m_now = {.state = state, .field = goes ? field : 0, .surface = goes ? target.surface : 0};
  }

  void Dictation::removePreedit(Edits& out) {
    if (m_holder == 0) {
      return;
    }
    out.push_back({.kind = DictationEdit::Kind::Preedit, .field = m_holder, .text = {}});
    m_holder = 0;
    m_preedit.clear();
  }

} // namespace andromeda
