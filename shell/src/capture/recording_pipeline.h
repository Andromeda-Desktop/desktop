#pragma once

#include "capture/recording_state.h"

#include <functional>
#include <future>
#include <memory>
#include <string>
#include <vector>

typedef struct _GstElement GstElement;

// The region of a stream that is recorded, both in the global logical space; the region is relative to the stream.
struct CropGeometry {
  LogicalRect stream;
  LogicalRect region;
};

// One recording: pictures and sound in, a file out (GStreamer). The file is an MP4 in parts of a second, so what is
// written plays also after a crash or a full disk; ending it properly turns it into a plain MP4.
//
// Runs on the main thread, except for what the capture threads do inside. The caller polls pollFd() and calls
// dispatch(), which returns what the pipeline has to say as events for recording::transition().
class RecordingPipeline {
public:
  using Make = std::function<GstElement*(const char* factory)>;

  struct Setup {
    recording::Id id = 0;
    std::string file;
    // Makes the elements that deliver the pictures, linked in this order. Called once, inside start().
    std::function<std::vector<GstElement*>(const Make& make)> source;
    std::optional<CropGeometry> crop;
    // What it means when the pictures end by themselves.
    recording::Ending sourceGone = recording::Ending::ScreenRemoved;
    // Tones in place of PipeWire, and always the software encoder, for tests.
    bool testParts = false;
    // Makes the sound source element in place of PipeWire or audiotestsrc, for tests.
    std::function<GstElement*(bool isMicrophone)> soundSource;
  };

  // Loads GStreamer and what a recording always needs of it. Safe on any thread, one at a time. The first recording
  // after an update looks through every plugin, so this does not belong on the main thread. `testParts` as in Setup.
  static void prepare(bool testParts = false);
  [[nodiscard]] static bool prepared();

  explicit RecordingPipeline(Setup setup);
  // Tears the pipeline down in the background; the file stays as it is.
  ~RecordingPipeline();
  RecordingPipeline(const RecordingPipeline&) = delete;
  RecordingPipeline& operator=(const RecordingPipeline&) = delete;

  // An error message, empty when building succeeded and starting runs in the background. Started follows with the
  // first picture, or PipelineBroke if starting fails.
  [[nodiscard]] std::string start();
  void pause(recording::Time at);
  void resume(recording::Time at);
  // Opens the microphone or the computer's sound, or closes it: one that is off is not listened to.
  void setSound(const recording::Sound& sound);
  // FileEnded or PipelineBroke follows. SourceGone asks for it when the pictures end by themselves.
  void endFile(recording::Time at);
  // Tears the pipeline down in the background and runs `after` once teardown finishes.
  std::future<void> drop(std::function<void()> after = {});

  [[nodiscard]] int pollFd() const;
  [[nodiscard]] std::vector<recording::Event> dispatch();

  [[nodiscard]] const std::string& file() const;
  // Pictures that were left out because the encoder was late.
  [[nodiscard]] std::uint64_t droppedPictures() const;
  // Its sound is Opus, where no AAC encoder is installed. Some players cannot play that in an MP4.
  [[nodiscard]] bool opusSound() const;

private:
  struct Impl;
  std::shared_ptr<Impl> m_impl;
  bool m_dropped = false;
};
