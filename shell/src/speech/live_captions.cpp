#include "speech/live_captions.h"

#include <algorithm>
#include <utility>

LiveCaptions::LiveCaptions(SpeechClient& client, Hooks hooks) : m_client(client), m_hooks(std::move(hooks)) {}

LiveCaptions::~LiveCaptions() {
  *m_alive = false;
  if (m_id != 0) {
    m_client.stop(m_id);
  }
}

void LiveCaptions::enter(State next) {
  m_state = next;
  if (!active()) {
    ++m_run;
    if (m_id != 0) {
      m_client.stop(std::exchange(m_id, 0));
    }
    m_text.clear();
    m_shown.clear();
    m_pending = false;
    m_faded = false;
    m_publishedAt.reset();
    m_hooks.wake(std::nullopt);
  }
  m_hooks.changed();
}

void LiveCaptions::sync(Wanted wanted) {
  m_wanted = std::move(wanted);
  apply();
}

void LiveCaptions::setLocked(bool locked) {
  m_locked = locked;
  apply();
}

void LiveCaptions::setDictating(bool dictating) {
  m_dictating = dictating;
  apply();
}

void LiveCaptions::dismiss() {
  if (m_state == State::NeedsLanguage) {
    enter(State::Off);
  }
}

void LiveCaptions::apply() {
  if (!m_wanted.on || m_locked) {
    // The offer to download stays until it is dismissed or captions are turned on again.
    if (active() || m_state == State::Waiting) {
      enter(State::Off);
    }
    return;
  }
  if (m_dictating && m_wanted.source == "microphone") {
    if (m_state != State::Waiting) {
      enter(State::Waiting);
    }
    return;
  }
  if (active()) {
    if (m_wanted == m_heard) {
      return;
    }
    enter(State::Off);
  }
  m_heard = m_wanted;
  const std::uint64_t run = ++m_run;
  m_heardAt = m_hooks.now();
  enter(State::Starting);
  update();

  const std::weak_ptr<bool> alive = m_alive;
  SpeechClient::Session session{
      .sentence = {},
      .heard = [this, run, alive](const std::string& text, bool final) {
        if (!alive.expired()) {
          onHeard(run, text, final);
        }
      },
      .level = {},
      .ended = [this, run, alive](SpeechClient::EndReason reason) {
        if (!alive.expired()) {
          onEnded(run, reason);
        }
      },
  };
  m_client.listen(
      m_heard.source, m_heard.language, std::move(session),
      [this, run, alive, &client = m_client](std::expected<std::uint32_t, SpeechClient::Error> result) {
        if (!alive.expired()) {
          onStarted(run, result);
        } else if (result.has_value()) {
          client.stop(*result);
        }
      }
  );
}

void LiveCaptions::fail(std::optional<Notice> notice) {
  enter(State::Off);
  m_wanted.on = false;
  if (notice.has_value()) {
    m_hooks.notice(*notice);
  }
  m_hooks.disable();
}

void LiveCaptions::onStarted(std::uint64_t run, std::expected<std::uint32_t, SpeechClient::Error> result) {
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
  switch (result.error()) {
  case SpeechClient::Error::NoModel:
    enter(State::NeedsLanguage);
    m_wanted.on = false;
    m_hooks.disable();
    return;
  case SpeechClient::Error::NoSource:
    fail(Notice::NoSound);
    return;
  case SpeechClient::Error::Unavailable:
    fail(Notice::Unavailable);
    return;
  case SpeechClient::Error::TooLong:
  case SpeechClient::Error::Failed:
    fail(Notice::Failed);
    return;
  }
}

void LiveCaptions::onHeard(std::uint64_t run, const std::string& text, bool final) {
  if (run != m_run) {
    return;
  }
  if (final) {
    m_text.append(text);
  } else {
    m_text.setRunning(text);
  }
  if (!text.empty()) {
    m_heardAt = m_hooks.now();
  }
  m_pending = true;
  update();
}

void LiveCaptions::onEnded(std::uint64_t run, SpeechClient::EndReason reason) {
  if (run != m_run) {
    return;
  }
  m_id = 0;
  switch (reason) {
  case SpeechClient::EndReason::Done:
  case SpeechClient::EndReason::Stopped:
  case SpeechClient::EndReason::Replaced:
    fail(std::nullopt);
    return;
  case SpeechClient::EndReason::NoSource:
    fail(Notice::NoSound);
    return;
  case SpeechClient::EndReason::Failed:
    fail(Notice::Failed);
    return;
  case SpeechClient::EndReason::Unavailable:
    fail(Notice::Unavailable);
    return;
  }
}

void LiveCaptions::update() {
  if (!active()) {
    return;
  }
  const Clock::time_point now = m_hooks.now();
  bool changed = false;
  std::optional<Clock::duration> next;
  if (m_pending) {
    if (!m_publishedAt.has_value() || now - *m_publishedAt >= kTextInterval) {
      m_pending = false;
      auto lines = m_text.view();
      if (lines != m_shown) {
        m_shown = std::move(lines);
        m_publishedAt = now;
        changed = true;
      }
    } else {
      next = *m_publishedAt + kTextInterval - now;
    }
  }
  const bool faded = now - m_heardAt >= kFadeAfter;
  if (faded != m_faded) {
    m_faded = faded;
    changed = true;
  }
  if (!faded) {
    const Clock::duration fade = m_heardAt + kFadeAfter - now;
    next = next.has_value() ? std::min(*next, fade) : fade;
  }
  m_hooks.wake(
      next.has_value() ? std::optional(std::chrono::ceil<std::chrono::milliseconds>(*next)) : std::nullopt
  );
  if (changed) {
    m_hooks.changed();
  }
}

void LiveCaptions::tick() { update(); }

void LiveCaptions::setWrap(float width, CaptionText::Measure measure, std::size_t lines) {
  m_text.setWrap(width, std::move(measure), lines);
  m_shown = m_text.view();
}
