#pragma once

#include "capture/portal_cast.h"
#include "capture/recording_export.h"
#include "capture/recording_pipeline.h"
#include "capture/recording_state.h"
#include "core/poll_source.h"
#include "shell/shortcuts/recording_switch.h"

#include <chrono>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

class CompositorPlatform;
class NotificationManager;
class SessionBus;

// Records the screen to ~/Videos as H.264 MP4. What happens when is decided by
// recording::transition(); this carries it out with the ScreenCast portal and RecordingPipeline.
// ANDROMEDA_RECORD_TEST_SOURCE swaps the portal for a test picture, so tests exercise encode and save without one.
class ScreenRecorder final : public PollSource, public RecordingSwitch {
public:
  ScreenRecorder(SessionBus& bus, NotificationManager& notifications, const CompositorPlatform& platform);
  // A running recording is ended and saved.
  ~ScreenRecorder() override;

  ScreenRecorder(const ScreenRecorder&) = delete;
  ScreenRecorder& operator=(const ScreenRecorder&) = delete;

  // Returns an error message, empty when the recording starts. Errors that come later are shown to the user.
  std::string start(recording::Source source, recording::Options options);
  void pause();
  void resume();
  void stop();
  // Also while it records.
  void setSound(recording::Sound sound);
  // Saves a part of a saved recording as a file of its own beside it. The recording stays.
  void save(std::string recording, recording::Range range, recording::ExportFormat format);
  // The screen is locked: the recording ends and is saved.
  void screenLocked();

  [[nodiscard]] const recording::State& state() const { return m_state; }
  // What is recorded, with the screen by its name. Nothing while nothing is.
  [[nodiscard]] std::optional<recording::Source> source() const;
  // What it listens to now. Nothing while nothing is recorded.
  [[nodiscard]] std::optional<recording::Sound> sound() const;
  // The screen that shows the source: the one it names, the one in use, or the one with the largest part of the area.
  [[nodiscard]] std::string outputFor(const recording::Source& source) const;
  // Runs when the user has stopped a recording: its file is saved and can be shortened.
  // True when it offers that; then the message about the saved file waits for tellSaved().
  void setTrimCallback(std::function<bool(const std::string& file, std::chrono::nanoseconds length)> callback) {
    m_trim = std::move(callback);
  }
  void tellSaved();
  void setBeforeStart(std::function<void(std::function<void()>)> callback) { m_beforeStart = std::move(callback); }
  // Runs after every change of state().
  void setActiveCallback(std::function<void()> callback) { m_changed = std::move(callback); }

  [[nodiscard]] bool active() const noexcept override { return !std::holds_alternative<recording::Idle>(m_state.phase); }
  // When a recording without its pauses would have begun; nullopt while nothing is recorded.
  [[nodiscard]] std::optional<std::chrono::steady_clock::time_point> recordingSince() const;
  // Starts a recording of the display in use, or of region (global logical coordinates), with the computer's
  // sound, or stops and saves the current one. Returns an error message, empty on success.
  std::string toggle(std::optional<LogicalRect> region = std::nullopt);
  void press() override { (void)toggle(); }

  [[nodiscard]] int pollTimeoutMs() const override;
  void dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) override;

protected:
  void doAddPollFds(std::vector<pollfd>& fds) override;

private:
  // What one recording holds, until its file is complete.
  struct Work {
    std::unique_ptr<PortalCast> cast;
    std::unique_ptr<RecordingPipeline> pipeline;
    recording::Source source;
    // Starting or ending is over by then.
    std::optional<recording::Time> deadline;
  };

  void handle(const recording::Event& event);
  void run(const recording::StartPipeline& effect);
  void run(const recording::PausePipeline& effect);
  void run(const recording::ResumePipeline& effect);
  void run(const recording::ApplySound& effect);
  void run(const recording::EndFile& effect);
  void run(const recording::DropPipeline& effect);
  void run(const recording::OfferTrim& effect);
  void run(const recording::StartExport& effect);
  void run(const recording::StopExport& effect);
  void run(const recording::TellUser& effect);
  void run(const recording::TellSoundLost& effect);
  void run(const recording::TellExport& effect);

  // Runs `then` once GStreamer is loaded, on a thread of its own the first time: it looks through its plugins then,
  // which can take seconds. Nothing runs when the recording has ended meanwhile.
  void whenPrepared(recording::Id id, std::function<void()> then);
  void
  startPipeline(recording::Id id, const recording::Source& source, RecordingPipeline::Setup setup, LogicalRect screen);
  void checkDisk(recording::Time now);
  // Says that a recording is saved once it is on the disk, else that it could not be written.
  void tellOnDisk(std::string text, std::string file);
  void dropPipeline(recording::Id id, bool keepFile);
  [[nodiscard]] RecordingPipeline* pipeline(recording::Id id) const;

  SessionBus& m_bus;
  NotificationManager& m_notifications;
  const CompositorPlatform& m_platform;
  recording::State m_state;
  std::function<void()> m_changed;
  std::function<void(std::function<void()>)> m_beforeStart;
  std::function<bool(const std::string&, std::chrono::nanoseconds)> m_trim;
  // The message about a saved recording that waits, while the user may still shorten it.
  struct Untold {
    std::string file;
    std::string text;
  };
  std::optional<Untold> m_untold;
  std::map<recording::Id, Untold> m_exportUntold;
  std::map<recording::Id, Work> m_work;
  std::vector<std::future<void>> m_tearingDown;
  std::map<recording::Id, std::unique_ptr<RecordingExport>> m_exports;
  recording::Time m_nextDiskCheck{};
  std::thread m_preparing;
  std::vector<std::function<void()>> m_whenPrepared;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
