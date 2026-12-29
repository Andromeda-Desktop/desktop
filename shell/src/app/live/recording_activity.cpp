#include "app/live/live_sources.h"
#include "capture/recording_interface.h"
#include "capture/screen_recorder.h"
#include "i18n/i18n.h"
#include "shell/live_activity.h"

#include <utility>

namespace live_sources {

  void addRecording(LiveActivities& live, std::function<ScreenRecorder*()> recorder, const RecordingInterface& controls) {
    live.add(
        LiveRank::Recording,
        [recorder = std::move(recorder), &controls](std::vector<LiveActivity>& items, bool /*watched*/) {
          const ScreenRecorder* const running = recorder();
          // The recording's own controls say the same.
          if (running == nullptr || !running->active() || controls.controlsShown()) {
            return;
          }
          items.push_back(LiveActivity{
              .key = "recording",
              .glyph = "video",
              .title = i18n::tr("live-activity.recording"),
              .placeTitle = i18n::tr("live-activity.place-recording"),
              .actionGlyph = "player-stop",
              .action =
                  [recorder] {
                    if (ScreenRecorder* const now = recorder(); now != nullptr) {
                      (void)now->toggle();
                    }
                  },
              .since = running->recordingSince(),
              .compact = LiveActivity::Compact::Recording,
          });
        }
    );
  }

} // namespace live_sources
