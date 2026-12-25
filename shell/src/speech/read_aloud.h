#pragma once

#include "dbus/andromeda/speech_client.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

// Read aloud: the selected text, spoken by the speech service piece by piece. Draws nothing: the island shows the
// state.
class ReadAloud {
public:
  using Clock = std::chrono::steady_clock;
  enum class State : std::uint8_t { Idle, Selecting, Starting, Reading, Paused, NeedsVoice };
  enum class Notice : std::uint8_t { NothingSelected, Unavailable, Failed };

  // The most one Speak takes, in characters (org.andromeda.Speech1).
  static constexpr std::size_t kPieceCharacters = 100000;
  static constexpr std::chrono::milliseconds kSentenceInterval{500};
  static constexpr double kMinRate = 0.5;
  static constexpr double kMaxRate = 3.0;

  struct Hooks {
    // The primary selection; runs once, maybe at once.
    std::function<void(std::function<void(std::optional<std::string>)>)> selection;
    std::function<std::string()> voice;
    std::function<double()> rate;
    std::function<void(double)> saveRate;
    // Whether the other playback is lowered; runs on changes only.
    std::function<void(bool)> duck;
    // Runs before a read starts or goes on: what would hear it ends.
    std::function<void()> begins;
    std::function<void(Notice)> notice;
    std::function<void()> changed;
    std::function<Clock::time_point()> now;
    // Calls tick() after this long; none cancels.
    std::function<void(std::optional<std::chrono::milliseconds>)> wake;
  };

  ReadAloud(SpeechClient& client, Hooks hooks);
  ~ReadAloud();
  ReadAloud(const ReadAloud&) = delete;
  ReadAloud& operator=(const ReadAloud&) = delete;

  // The shortcut: reads the selection, or stops.
  void toggle();
  // Reads this text in place of whatever is read now.
  void read(std::string text);
  void stop();
  void togglePause();
  // Something else needs the quiet: what reads holds still until resumed; a read still fetching its text is dropped.
  void pause();
  void skip(std::int32_t sentences);
  void setRate(double rate);
  // A locked session reads nothing.
  void setLocked(bool locked);
  void tick();

  [[nodiscard]] State state() const noexcept { return m_state; }
  // The sentence that is read now, on one line; empty before the first.
  [[nodiscard]] const std::string& sentence() const noexcept { return m_sentence; }

  // Where the piece that starts at byte `start` ends: at most kPieceCharacters on, after a sentence or else a word.
  [[nodiscard]] static std::size_t pieceEnd(std::string_view text, std::size_t start);

private:
  void enter(State next);
  void start(std::string_view text);
  void speakPiece();
  void onStarted(std::uint64_t run, double sentRate, std::expected<std::uint32_t, SpeechClient::Error> result);
  void onSentence(std::uint64_t run, std::uint32_t start, std::uint32_t end);
  void onEnded(std::uint64_t run, SpeechClient::EndReason reason);
  void showPending();
  [[nodiscard]] static bool active(State state) noexcept {
    return state == State::Starting || state == State::Reading || state == State::Paused;
  }

  SpeechClient& m_client;
  Hooks m_hooks;
  State m_state = State::Idle;
  std::string m_text;
  std::size_t m_start = 0;
  std::size_t m_end = 0;
  // Replies and signals of an earlier run are dropped.
  std::uint64_t m_run = 0;
  std::uint32_t m_id = 0;
  std::string m_sentence;
  std::optional<std::string> m_pending;
  Clock::time_point m_shownAt{};
  bool m_ducking = false;
  bool m_locked = false;
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
