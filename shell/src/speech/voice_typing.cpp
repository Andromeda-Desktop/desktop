#include "speech/voice_typing.h"

#include <algorithm>
#include <utility>

namespace {

  bool continuation(char c) { return (static_cast<unsigned char>(c) & 0xC0U) == 0x80U; }

  // Han, kana and the South East Asian scripts put no space between words: one may start at any of their characters.
  bool unspaced(std::string_view text, std::size_t at) {
    const auto byte = [text](std::size_t i) { return static_cast<char32_t>(static_cast<unsigned char>(text[i])); };
    if (at + 2 >= text.size() || byte(at) < 0xE0U || byte(at) >= 0xF0U) {
      return false;
    }
    const char32_t code = ((byte(at) & 0x0FU) << 12U) | ((byte(at + 1) & 0x3FU) << 6U) | (byte(at + 2) & 0x3FU);
    return (code >= 0x0E00 && code <= 0x109F) || (code >= 0x1780 && code <= 0x17FF)
        || (code >= 0x3040 && code <= 0x30FF) || (code >= 0x3400 && code <= 0x9FFF);
  }

  // What follows the first `said` bytes, from the start of a word: a word the cut falls in was begun before it.
  std::string_view unsaid(std::string_view text, std::size_t said) {
    if (said == 0) {
      return text;
    }
    std::size_t at = std::min(said, text.size());
    while (at < text.size() && text[at] != ' ' && text[at - 1] != ' ' && !unspaced(text, at)) {
      ++at;
    }
    while (at < text.size() && text[at] == ' ') {
      ++at;
    }
    if (at == text.size()) {
      return {};
    }
    // The space before a word goes with it: the compositor drops it where nothing comes before.
    return text.substr(text[at - 1] == ' ' ? at - 1 : at);
  }

  // The end of the words that may still change, when one request cannot carry them all.
  std::string tail(std::string_view text) {
    std::size_t from = text.size() > VoiceTyping::kRequestBytes ? text.size() - VoiceTyping::kRequestBytes : 0;
    while (from < text.size() && continuation(text[from])) {
      ++from;
    }
    return std::string(text.substr(from));
  }

} // namespace

void VoiceTyping::commit(const std::string& text) {
  for (std::size_t from = 0; from < text.size();) {
    std::size_t to = std::min(from + kRequestBytes, text.size());
    if (to < text.size()) {
      // After the last space that fits, else between characters.
      const std::size_t space = text.rfind(' ', to - 1);
      if (space != std::string::npos && space >= from) {
        to = space + 1;
      }
      while (to > from && continuation(text[to])) {
        --to;
      }
    }
    m_hooks.commit(text.substr(from, to - from));
    from = to;
  }
}

VoiceTyping::VoiceTyping(SpeechClient& client, Hooks hooks) : m_client(client), m_hooks(std::move(hooks)) {}

VoiceTyping::~VoiceTyping() {
  *m_alive = false;
  if (m_id != 0) {
    m_client.stop(m_id);
  }
}

void VoiceTyping::enter(State next) {
  m_state = next;
  if (!active()) {
    ++m_run;
    m_id = 0;
    m_field = Field::Off;
    m_running.clear();
    m_said = 0;
    m_levels = {};
    m_hooks.wake(std::nullopt);
  }
  m_hooks.changed();
}

void VoiceTyping::toggle() {
  switch (m_state) {
  case State::Idle:
  case State::NeedsLanguage:
    break;
  case State::Starting:
  case State::Listening:
    finish(State::Idle, true);
    return;
  }
  if (m_locked) {
    return;
  }
  if (!m_hooks.start()) {
    enter(State::Idle);
    m_hooks.notice(Notice::Unavailable);
    return;
  }
  const std::uint64_t run = ++m_run;
  m_startedAt = m_heardAt = m_hooks.now();
  m_settling = true;
  schedule();
  enter(State::Starting);

  const std::weak_ptr<bool> alive = m_alive;
  SpeechClient::Session session{
      .sentence = {},
      .heard = [this, run, alive](const std::string& text, bool final) {
        if (!alive.expired()) {
          onHeard(run, text, final);
        }
      },
      .level = [this, run, alive](double level) {
        if (!alive.expired() && run == m_run) {
          std::shift_left(m_levels.begin(), m_levels.end(), 1);
          m_levels.back() = static_cast<float>(std::clamp(level, 0.0, 1.0));
          m_hooks.levelChanged();
        }
      },
      .ended = [this, run, alive](SpeechClient::EndReason reason) {
        if (!alive.expired()) {
          onEnded(run, reason);
        }
      },
  };
  m_client.listen(
      "microphone", m_hooks.language(), std::move(session),
      [this, run, alive, &client = m_client](std::expected<std::uint32_t, SpeechClient::Error> result) {
        if (!alive.expired()) {
          onStarted(run, result);
        } else if (result.has_value()) {
          client.stop(*result);
        }
      }
  );
}

void VoiceTyping::finish(State next, bool keep) {
  if (const std::string_view words = unsaid(m_running, m_said);
      keep && m_field == Field::Ready && !words.empty()) {
    commit(std::string(words));
  }
  ++m_ends;
  m_hooks.end();
  if (m_id != 0) {
    m_client.stop(m_id);
  }
  enter(next);
}

void VoiceTyping::stop() {
  if (active()) {
    finish(State::Idle, true);
  } else if (m_state == State::NeedsLanguage) {
    enter(State::Idle);
  }
}

void VoiceTyping::onField(Field field) {
  if (field == Field::Off) {
    // The answer to our own dictate_end, possibly after the next dictation started.
    if (m_ends > 0) {
      --m_ends;
      return;
    }
    if (active()) {
      if (m_id != 0) {
        m_client.stop(m_id);
      }
      enter(State::Idle);
    }
    return;
  }
  m_ends = 0;
  if (!active()) {
    return;
  }
  // Not another field: the first answer, an input method's preedit coming or going, and the field the compositor learns
  // of right after the start.
  const bool sameTarget = m_field == Field::Off || (m_field == Field::Ready && field == Field::Composing)
      || (m_field == Field::Composing && field == Field::Ready) || (m_settling && m_field == Field::NoField);
  if (!sameTarget) {
    m_said = m_running.size();
  }
  if (field != m_field) {
    m_field = field;
    m_hooks.changed();
  }
}

void VoiceTyping::onStarted(std::uint64_t run, std::expected<std::uint32_t, SpeechClient::Error> result) {
  if (run != m_run) {
    if (result.has_value()) {
      m_client.stop(*result);
    }
    return;
  }
  if (result.has_value()) {
    m_id = *result;
    enter(State::Listening);
    return;
  }
  if (result.error() == SpeechClient::Error::NoModel) {
    finish(State::NeedsLanguage, false);
    return;
  }
  finish(State::Idle, false);
  m_hooks.notice(
      result.error() == SpeechClient::Error::NoSource       ? Notice::NoMicrophone
          : result.error() == SpeechClient::Error::Unavailable ? Notice::Unavailable
                                                               : Notice::Failed
  );
}

void VoiceTyping::onHeard(std::uint64_t run, const std::string& text, bool final) {
  if (run != m_run) {
    return;
  }
  if (!text.empty()) {
    m_heardAt = m_hooks.now();
    schedule();
  }
  const bool preedit = !unsaid(m_running, m_said).empty();
  const std::string_view words = unsaid(text, m_said);
  if (!final) {
    m_running = text;
    if (m_field == Field::Ready && (preedit || !words.empty())) {
      m_hooks.preedit(tail(words));
    }
    return;
  }
  m_running.clear();
  m_said = 0;
  if (!words.empty()) {
    if (m_field == Field::Ready || m_field == Field::KeysOnly) {
      commit(std::string(words));
    }
  } else if (preedit && m_field == Field::Ready) {
    m_hooks.preedit({});
  }
}

void VoiceTyping::onEnded(std::uint64_t run, SpeechClient::EndReason reason) {
  if (run != m_run) {
    return;
  }
  m_id = 0;
  finish(State::Idle, true);
  switch (reason) {
  case SpeechClient::EndReason::Done:
  case SpeechClient::EndReason::Stopped:
  case SpeechClient::EndReason::Replaced:
    return;
  case SpeechClient::EndReason::NoSource:
    m_hooks.notice(Notice::NoMicrophone);
    return;
  case SpeechClient::EndReason::Failed:
    m_hooks.notice(Notice::Failed);
    return;
  case SpeechClient::EndReason::Unavailable:
    m_hooks.notice(Notice::Unavailable);
    return;
  }
}

void VoiceTyping::cancel() {
  if (active()) {
    finish(State::Idle, false);
  } else {
    stop();
  }
}

void VoiceTyping::setLocked(bool locked) {
  m_locked = locked;
  if (locked) {
    cancel();
  }
}

void VoiceTyping::schedule() {
  const Clock::time_point now = m_hooks.now();
  Clock::duration next = m_heardAt + kSilence - now;
  if (m_settling) {
    next = std::min(next, m_startedAt + kFieldSettle - now);
  }
  m_hooks.wake(std::chrono::ceil<std::chrono::milliseconds>(std::max(next, Clock::duration::zero())));
}

void VoiceTyping::tick() {
  if (!active()) {
    return;
  }
  const Clock::time_point now = m_hooks.now();
  if (now - m_heardAt >= kSilence) {
    finish(State::Idle, true);
    return;
  }
  if (m_settling && now - m_startedAt >= kFieldSettle) {
    m_settling = false;
    if (m_field == Field::NoField) {
      m_hooks.changed();
    }
  }
  schedule();
}
