#pragma once

#include "capture/recording_state.h"

#include <memory>
#include <string>
#include <vector>

// Saves a part of a recording again, as a video or a GIF. The recording itself is only read.
//
// The part is encoded anew: copying it would leave up to two seconds from before it in the file, unseen but there.
// Runs like RecordingPipeline: on the main thread, with pollFd() and dispatch().
class RecordingExport {
public:
  struct Setup {
    recording::Id id = 0;
    std::string from;
    std::string to; // replaced when it exists
    recording::Range range;
    recording::ExportFormat format = recording::ExportFormat::Video;
    // A GIF is made smaller to fit, and shows at most this many pictures a second.
    int gifMaxSize = 960;
    int gifMaxRate = 15;
    // Always on the processor, for tests.
    bool software = false;
  };

  explicit RecordingExport(Setup setup);
  // Ends it; the caller removes an unfinished file.
  ~RecordingExport();
  RecordingExport(const RecordingExport&) = delete;
  RecordingExport& operator=(const RecordingExport&) = delete;

  // An error message, empty when it runs. ExportDone or ExportFailed follows.
  [[nodiscard]] std::string start();
  [[nodiscard]] int pollFd() const;
  [[nodiscard]] std::vector<recording::Event> dispatch();
  [[nodiscard]] const std::string& file() const;

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};
