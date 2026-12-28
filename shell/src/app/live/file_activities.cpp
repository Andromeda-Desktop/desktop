#include "app/live/live_sources.h"
#include "app/store_install_face.h"
#include "compositors/compositor_platform.h"
#include "dbus/desktop_file_ops.h"
#include "launcher/store_provider.h"
#include "net/url_open.h"
#include "shell/desktop_layer/desktop_icons.h"
#include "shell/live_activity.h"
#include "shell/live_activity/file_job_face.h"
#include "util/string_utils.h"

#include <utility>

namespace live_sources {

  void addFileJobs(LiveActivities& live, DesktopIcons& icons, CompositorPlatform& platform) {
    live.add(LiveRank::FileJobs, [&icons, &platform](std::vector<LiveActivity>& items, bool watched) {
      const DesktopFileOps* const ops = icons.fileOps();
      if (ops == nullptr) {
        return;
      }
      for (const DesktopFileOps::Progress& job : ops->progress()) {
        LiveActivity activity = fileJobFace(job, watched);
        const bool paused = job.state == DesktopFileOps::State::Paused;
        activity.actionGlyph = paused ? "player-play" : "close";
        activity.action = [&icons, path = job.path, paused] {
          if (DesktopFileOps* const running = icons.fileOps(); running != nullptr) {
            paused ? running->resume(path) : running->cancel(path);
          }
        };
        // Files holds the job's details and its question; without a window of it, the folder the files go to.
        activity.open = [&platform, destination = job.destination](wl_output*) {
          static constexpr auto kFiles = "dev.andromeda.Files";
          if (!platform.windowsForApp(StringUtils::toLower(kFiles), StringUtils::toLower(kFiles)).empty()) {
            platform.activateToplevelForAppId(kFiles);
          } else if (!destination.empty()) {
            (void)net::openFile(destination.string());
          }
        };
        items.push_back(std::move(activity));
      }
    });
  }

  void addStoreInstalls(LiveActivities& live, std::function<StoreProvider*()> store) {
    live.add(
        LiveRank::StoreInstalls, [store = std::move(store)](std::vector<LiveActivity>& items, bool watched) {
          const StoreProvider* const provider = store();
          const auto installing = provider != nullptr ? provider->installing() : std::nullopt;
          if (!installing.has_value()) {
            return;
          }
          LiveActivity activity = storeInstallFace(*installing, watched);
          if (installing->count == 1 && installing->stops) {
            activity.actionGlyph = "close";
            activity.action = [store, id = installing->id] {
              if (StoreProvider* const now = store(); now != nullptr) {
                now->cancel(id);
              }
            };
          }
          if (provider->hasWindow()) {
            activity.open = [store, id = installing->id](wl_output*) {
              if (StoreProvider* const now = store(); now != nullptr) {
                now->show(id);
              }
            };
          }
          items.push_back(std::move(activity));
        }
    );
  }

} // namespace live_sources
