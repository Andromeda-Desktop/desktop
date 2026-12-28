#include "capture/screen_record_ipc.h"

#include "capture/screen_recorder.h"
#include "capture/screenshot_service.h"
#include "cli/schema_msg.h"
#include "ipc/ipc_service.h"
#include "util/string_utils.h"

#include <cstdio>
#include <optional>
#include <string>
#include <utility>

namespace {
  std::string answer(const std::string& error) { return error.empty() ? "ok\n" : "error: " + error + "\n"; }
} // namespace

void registerScreenRecordIpc(
    IpcService& ipc, std::function<ScreenRecorder*()> recorder, ScreenshotService& screenshots,
    std::function<RenderContext*()> renderContext
) {
  ipc.bind(noctalia::cli::msg::screenRecordToggle, [recorder](const std::string&) -> std::string {
    ScreenRecorder* const active = recorder();
    return active == nullptr ? "error: no session bus\n" : answer(active->toggle());
  });
  ipc.bind(
      noctalia::cli::msg::screenRecordRegion,
      [recorder, &screenshots, renderContext = std::move(renderContext)](const std::string& args) -> std::string {
        ScreenRecorder* const current = recorder();
        if (current == nullptr) {
          return "error: no session bus\n";
        }
        if (current->active()) {
          return answer(current->toggle());
        }
        if (const std::string geometry = StringUtils::trim(args); !geometry.empty()) {
          LogicalRect region;
          if (std::sscanf(geometry.c_str(), "%d,%d %dx%d", &region.x, &region.y, &region.width, &region.height) != 4
              || region.width < 2
              || region.height < 2) {
            return "error: geometry must be \"X,Y WxH\"\n";
          }
          return answer(current->toggle(region));
        }
        RenderContext* const context = renderContext();
        if (context == nullptr) {
          return "error: render context unavailable\n";
        }
        screenshots.pickRegion(*context, [recorder](std::optional<LogicalRect> region) {
          if (ScreenRecorder* const now = recorder(); region.has_value() && now != nullptr && !now->active()) {
            now->toggle(region);
          }
        });
        return "ok\n";
      }
  );
  ipc.bind(noctalia::cli::msg::screenRecordStatus, [recorder](const std::string&) -> std::string {
    const ScreenRecorder* const current = recorder();
    return current != nullptr && current->active() ? "on\n" : "off\n";
  });
}
