#include "speech/read_aloud.h"

#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <utility>

namespace {

  // The island shows one line of it.
  constexpr std::size_t kSentenceBytes = 320;

  bool blank(std::string_view text) { return text.find_first_not_of(" \t\r\n\f\v") == std::string_view::npos; }

  bool continuation(char c) { return (static_cast<unsigned char>(c) & 0xC0U) == 0x80U; }

} // namespace

ReadAloud::ReadAloud(SpeechClient& client, Hooks hooks) : m_client(client), m_hooks(std::move(hooks)) {}

ReadAloud::~ReadAloud() {
  *m_alive = false;
  if (m_id != 0) {
    m_client.stop(m_id);
  }
  if (m_ducking) {
    m_hooks.duck(false);
  }
}

std::size_t ReadAloud::pieceEnd(std::string_view text, std::size_t start) {
  std::size_t limit = start;
  for (std::size_t characters = 0; limit < text.size() && characters < kPieceCharacters; ++characters) {
    do {
      ++limit;
    } while (limit < text.size() && continuation(text[limit]));
  }
  if (limit >= text.size()) {
    return text.size();
  }
  const std::string_view piece = text.substr(start, limit - start);
  std::size_t sentence = 0;
  constexpr std::array<std::string_view, 7> kEnds{". ", "! ", "? ", ".\n", "\n", "。", "！"};
  for (const std::string_view mark : kEnds) {
    if (const std::size_t at = piece.rfind(mark); at != std::string_view::npos) {
      sentence = std::max(sentence, at + mark.size());
    }
  }
  if (sentence > 0) {
    return start + sentence;
  }
  const std::size_t space = piece.find_last_of(" \t");
  return space == std::string_view::npos ? limit : start + space + 1;
}

void ReadAloud::enter(State next) {
  m_state = next;
  if (!active(next) && next != State::Selecting) {
    ++m_run;
    m_id = 0;
    m_text = std::string();
    m_sentence.clear();
    m_pending.reset();
    m_hooks.wake(std::nullopt);
  }
  // Paused is not reading: the other playback comes back.
  const bool duck = next == State::Starting || next == State::Reading;
  if (duck != m_ducking) {
    m_ducking = duck;
    m_hooks.duck(duck);
  }
  m_hooks.changed();
}

void ReadAloud::toggle() {
  switch (m_state) {
  case State::Idle:
  case State::NeedsVoice: {
    if (m_locked) {
      return;
    }
    m_hooks.begins();
    const std::uint64_t run = ++m_run;
    enter(State::Selecting);
    m_hooks.selection([this, run, alive = std::weak_ptr<bool>(m_alive)](std::optional<std::string> text) {
      const auto token = alive.lock();
      if (token == nullptr || !*token || run != m_run || m_state != State::Selecting) {
        return;
      }
      if (!text.has_value() || blank(*text)) {
        enter(State::Idle);
        m_hooks.notice(Notice::NothingSelected);
        return;
      }
      start(*text);
    });
    return;
  }
  case State::Selecting:
  case State::Starting:
  case State::Reading:
  case State::Paused:
    stop();
    return;
  }
}

void ReadAloud::read(std::string text) {
  if (m_locked || blank(text)) {
    return;
  }
  stop();
  m_hooks.begins();
  start(text);
}

void ReadAloud::start(std::string_view text) {
  // D-Bus takes valid UTF-8 without NUL; the offsets of the signals count these bytes.
  m_text = StringUtils::toValidUtf8(text);
  std::ranges::replace(m_text, '\0', ' ');
  m_start = 0;
  speakPiece();
}

void ReadAloud::speakPiece() {
  const std::uint64_t run = ++m_run;
  m_end = pieceEnd(m_text, m_start);
  m_id = 0;
  m_pending.reset();
  const double rate = m_hooks.rate();
  if (m_state != State::Paused) {
    enter(State::Starting);
  }
  const std::weak_ptr<bool> alive = m_alive;
  SpeechClient::Session session{
      .sentence = [this, run, alive](std::uint32_t start, std::uint32_t end) {
        if (!alive.expired()) {
          onSentence(run, start, end);
        }
      },
      .heard = {},
      .level = {},
      .ended = [this, run, alive](SpeechClient::EndReason reason) {
        if (!alive.expired()) {
          onEnded(run, reason);
        }
      },
  };
  m_client.speak(
      m_text.substr(m_start, m_end - m_start), m_hooks.voice(), rate, std::move(session),
      [this, run, rate, alive, &client = m_client](std::expected<std::uint32_t, SpeechClient::Error> result) {
        if (!alive.expired()) {
          onStarted(run, rate, result);
        } else if (result.has_value()) {
          client.stop(*result);
        }
      }
  );
}

void ReadAloud::onStarted(
    std::uint64_t run, double sentRate, std::expected<std::uint32_t, SpeechClient::Error> result
) {
  if (run != m_run) {
    if (result.has_value()) {
      m_client.stop(*result);
    }
    return;
  }
  if (!result.has_value()) {
    if (result.error() == SpeechClient::Error::NoModel) {
      enter(State::NeedsVoice);
      return;
    }
    enter(State::Idle);
    m_hooks.notice(result.error() == SpeechClient::Error::Unavailable ? Notice::Unavailable : Notice::Failed);
    return;
  }
  m_id = *result;
  if (const double rate = m_hooks.rate(); rate != sentRate) {
    m_client.setRate(m_id, rate);
  }
  if (m_state == State::Paused) {
    m_client.pause(m_id);
  } else {
    enter(State::Reading);
  }
}

void ReadAloud::onSentence(std::uint64_t run, std::uint32_t start, std::uint32_t end) {
  if (run != m_run) {
    return;
  }
  const std::string_view piece = std::string_view(m_text).substr(m_start, m_end - m_start);
  const std::size_t from = start;
  std::size_t to = std::min<std::size_t>(end, piece.size());
  if (from >= to || continuation(piece[from])) {
    return;
  }
  while (to < piece.size() && continuation(piece[to])) {
    ++to;
  }
  std::string line = StringUtils::truncateUtf8(StringUtils::trim(piece.substr(from, to - from)), kSentenceBytes);
  std::ranges::replace_if(line, [](char c) { return c == '\n' || c == '\r' || c == '\t'; }, ' ');
  m_pending = std::move(line);
  showPending();
}

void ReadAloud::showPending() {
  if (!m_pending.has_value()) {
    return;
  }
  const Clock::time_point now = m_hooks.now();
  if (now - m_shownAt < kSentenceInterval) {
    m_hooks.wake(std::chrono::ceil<std::chrono::milliseconds>(m_shownAt + kSentenceInterval - now));
    return;
  }
  m_hooks.wake(std::nullopt);
  std::string next = std::move(*m_pending);
  m_pending.reset();
  if (next == m_sentence) {
    return;
  }
  m_sentence = std::move(next);
  m_shownAt = now;
  m_hooks.changed();
}

void ReadAloud::tick() { showPending(); }

void ReadAloud::onEnded(std::uint64_t run, SpeechClient::EndReason reason) {
  if (run != m_run) {
    return;
  }
  m_id = 0;
  switch (reason) {
  case SpeechClient::EndReason::Done:
    if (m_end < m_text.size()) {
      m_start = m_end;
      speakPiece();
      return;
    }
    enter(State::Idle);
    return;
  case SpeechClient::EndReason::Stopped:
  case SpeechClient::EndReason::Replaced:
    enter(State::Idle);
    return;
  case SpeechClient::EndReason::NoSource:
  case SpeechClient::EndReason::Failed:
    enter(State::Idle);
    m_hooks.notice(Notice::Failed);
    return;
  case SpeechClient::EndReason::Unavailable:
    enter(State::Idle);
    m_hooks.notice(Notice::Unavailable);
    return;
  }
}

void ReadAloud::stop() {
  if (m_state == State::Idle) {
    return;
  }
  if (m_id != 0) {
    m_client.stop(m_id);
  }
  enter(State::Idle);
}

void ReadAloud::togglePause() {
  switch (m_state) {
  case State::Starting:
  case State::Reading:
    if (m_id != 0) {
      m_client.pause(m_id);
    }
    enter(State::Paused);
    return;
  case State::Paused:
    m_hooks.begins();
    if (m_id != 0) {
      m_client.resume(m_id);
      enter(State::Reading);
    } else {
      enter(State::Starting);
    }
    return;
  case State::Idle:
  case State::Selecting:
  case State::NeedsVoice:
    return;
  }
}

void ReadAloud::pause() {
  switch (m_state) {
  case State::Starting:
  case State::Reading:
    togglePause();
    return;
  case State::Selecting:
    stop();
    return;
  case State::Idle:
  case State::Paused:
  case State::NeedsVoice:
    return;
  }
}

void ReadAloud::skip(std::int32_t sentences) {
  if (m_id != 0 && active(m_state)) {
    m_client.skip(m_id, sentences);
  }
}

void ReadAloud::setRate(double rate) {
  rate = std::clamp(rate, kMinRate, kMaxRate);
  m_hooks.saveRate(rate);
  if (m_id != 0 && active(m_state)) {
    m_client.setRate(m_id, rate);
  }
  m_hooks.changed();
}

void ReadAloud::setLocked(bool locked) {
  m_locked = locked;
  if (locked) {
    stop();
  }
}
