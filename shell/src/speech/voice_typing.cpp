#include "speech/voice_typing.h"

#include <algorithm>
#include <utility>

namespace {

  bool continuation(char c) { return (static_cast<unsigned char>(c) & 0xC0U) == 0x80U; }

  // The end of the words that may still change, when one request cannot carry them all.
  std::string tail(const std::string& text) {
    std::size_t from = text.size() > VoiceTyping::kRequestBytes ? text.size() - VoiceTyping::kRequestBytes : 0;
    while (from < text.size() && continuation(text[from])) {
      ++from;
    }
    return text.substr(from);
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
  if (keep && m_field == Field::Ready && !m_running.empty()) {
    commit(m_running);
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
  if (active() && field != m_field) {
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
  const bool preedit = !m_running.empty();
  if (!final) {
    m_running = text;
    if (m_field == Field::Ready) {
      m_hooks.preedit(tail(m_running));
    }
    return;
  }
  m_running.clear();
  if (!text.empty()) {
    if (m_field == Field::Ready || m_field == Field::KeysOnly) {
      commit(text);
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

void VoiceTyping::setLocked(bool locked) {
  m_locked = locked;
  if (locked && active()) {
    finish(State::Idle, false);
  } else if (locked) {
    stop();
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
