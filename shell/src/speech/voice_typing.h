#pragma once

#include "dbus/andromeda/speech_client.h"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

// Voice typing: what the speech service hears on the microphone, sent to the focused text field through the
// compositor. Draws nothing: the island shows the state.
class VoiceTyping {
public:
  using Clock = std::chrono::steady_clock;
  enum class State : std::uint8_t { Idle, Starting, Listening, NeedsLanguage };
  // Where the words go: the values of dsk_shell_v1.dictation; Off also stands for "not told yet".
  enum class Field : std::uint8_t { Off, Ready, NoField, Protected, Composing, KeysOnly };
  enum class Notice : std::uint8_t { Unavailable, NoMicrophone, Failed };

  static constexpr std::chrono::seconds kSilence{10};
  // Right after a start the compositor may not know the focused field yet: no_field is not reported this long.
  static constexpr std::chrono::milliseconds kFieldSettle{200};
  static constexpr std::size_t kLevels = 6;
  // What one dictate request carries (dsk_shell_v1).
  static constexpr std::size_t kRequestBytes = 4000;

  struct Hooks {
    // The dsk_shell_v1 dictate requests. start returns false when the compositor takes no dictation.
    std::function<bool()> start;
    std::function<void(const std::string&)> preedit;
    std::function<void(const std::string&)> commit;
    std::function<void()> end;
    std::function<std::string()> language;
    std::function<void(Notice)> notice;
    std::function<void()> changed;
    std::function<void()> levelChanged;
    std::function<Clock::time_point()> now;
    // Calls tick() after this long; none cancels.
    std::function<void(std::optional<std::chrono::milliseconds>)> wake;
  };

  VoiceTyping(SpeechClient& client, Hooks hooks);
  ~VoiceTyping();
  VoiceTyping(const VoiceTyping&) = delete;
  VoiceTyping& operator=(const VoiceTyping&) = delete;

  // The shortcut: starts, or stops and keeps the words that show.
  void toggle();
  void stop();
  // Ends it keeping only what is final: the running words go.
  void cancel();
  // A dictation_state event; Off ends the dictation (Escape, lock). Each later one tells of another target field, so the
  // words said until then stay out of it.
  void onField(Field field);
  void setLocked(bool locked);
  void tick();

  [[nodiscard]] State state() const noexcept { return m_state; }
  // What to tell about where the words go.
  [[nodiscard]] Field field() const noexcept {
    return m_settling && m_field == Field::NoField ? Field::Off : m_field;
  }
  // The last loudness values, oldest first.
  [[nodiscard]] const std::array<float, kLevels>& levels() const noexcept { return m_levels; }

private:
  [[nodiscard]] bool active() const noexcept { return m_state == State::Starting || m_state == State::Listening; }
  void enter(State next);
  // In as many requests as it takes.
  void commit(const std::string& text);
  // `keep`: the running words that show stay in the field.
  void finish(State next, bool keep);
  void onStarted(std::uint64_t run, std::expected<std::uint32_t, SpeechClient::Error> result);
  void onHeard(std::uint64_t run, const std::string& text, bool final);
  void onEnded(std::uint64_t run, SpeechClient::EndReason reason);
  // Wakes for the end of the silence, or before it the end of the settling.
  void schedule();

  SpeechClient& m_client;
  Hooks m_hooks;
  State m_state = State::Idle;
  Field m_field = Field::Off;
  std::uint64_t m_run = 0;
  std::uint32_t m_id = 0;
  std::string m_running;
  // How much of the running text was said before the target changed.
  std::size_t m_said = 0;
  // dictate_end requests whose off has not come back yet.
  int m_ends = 0;
  Clock::time_point m_heardAt{};
  Clock::time_point m_startedAt{};
  bool m_settling = false;
  std::array<float, kLevels> m_levels{};
  bool m_locked = false;
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
