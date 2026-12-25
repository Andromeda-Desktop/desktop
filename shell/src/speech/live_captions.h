#pragma once

#include "dbus/andromeda/speech_client.h"
#include "speech/caption_text.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// Live captions: listens while they are wanted and keeps what shows. Draws nothing: the captions panel shows it.
class LiveCaptions {
public:
  using Clock = std::chrono::steady_clock;
  // Waiting: wanted on the microphone, which voice typing has; nothing is listened to until it is done.
  enum class State : std::uint8_t { Off, Starting, Listening, NeedsLanguage, Waiting };
  enum class Notice : std::uint8_t { Unavailable, NoSound, Failed };

  static constexpr std::chrono::milliseconds kTextInterval{250};
  static constexpr std::chrono::seconds kFadeAfter{5};

  // The settings.
  struct Wanted {
    bool on = false;
    std::string source;
    std::string language;
    bool operator==(const Wanted&) const = default;
  };
  struct Hooks {
    // Turns the setting off: captions cannot run.
    std::function<void()> disable;
    std::function<void(Notice)> notice;
    // The state, the lines or the fade changed.
    std::function<void()> changed;
    std::function<Clock::time_point()> now;
    // Calls tick() after this long; none cancels.
    std::function<void(std::optional<std::chrono::milliseconds>)> wake;
  };

  LiveCaptions(SpeechClient& client, Hooks hooks);
  ~LiveCaptions();
  LiveCaptions(const LiveCaptions&) = delete;
  LiveCaptions& operator=(const LiveCaptions&) = delete;

  // The settings changed.
  void sync(Wanted wanted);
  // A locked session is not listened to; captions go on after it.
  void setLocked(bool locked);
  // Voice typing runs: say so before it listens, or its Listen ends this one.
  void setDictating(bool dictating);
  // The offer to download a language was closed.
  void dismiss();
  void tick();
  // The panel's line width, text measure and number of lines.
  void setWrap(float width, CaptionText::Measure measure, std::size_t lines);

  [[nodiscard]] State state() const noexcept { return m_state; }
  [[nodiscard]] bool faded() const noexcept { return m_faded; }
  [[nodiscard]] const std::vector<CaptionText::Line>& lines() const noexcept { return m_shown; }

private:
  [[nodiscard]] bool active() const noexcept { return m_state == State::Starting || m_state == State::Listening; }
  void apply();
  void enter(State next);
  void fail(std::optional<Notice> notice);
  void onStarted(std::uint64_t run, std::expected<std::uint32_t, SpeechClient::Error> result);
  void onHeard(std::uint64_t run, const std::string& text, bool final);
  void onEnded(std::uint64_t run, SpeechClient::EndReason reason);
  // Publishes text and fade when due and sets the next wake.
  void update();

  SpeechClient& m_client;
  Hooks m_hooks;
  Wanted m_wanted;
  Wanted m_heard; // what the running session listens to
  State m_state = State::Off;
  CaptionText m_text;
  std::vector<CaptionText::Line> m_shown;
  std::uint64_t m_run = 0;
  std::uint32_t m_id = 0;
  Clock::time_point m_heardAt{};
  std::optional<Clock::time_point> m_publishedAt;
  bool m_pending = false;
  bool m_faded = false;
  bool m_locked = false;
  bool m_dictating = false;
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
