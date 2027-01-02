#pragma once

#include <functional>

class CompositorPlatform;
class ConfigService;
class CountdownService;
class DesktopIcons;
class LinkService;
class LiveActivities;
class NotificationManager;
class PanelManager;
class PowerConfigService;
class PowerOverlay;
class RecordingInterface;
class ScreenRecorder;
class SessionGuard;
class SoftwareUpdateService;
class StoreProvider;

// Each function adds what one feature runs to the live activities. A service that may be missing is asked for every time.
namespace live_sources {

  // A phone call, unless the same one rings in an app here, and a file on its way to or from a phone.
  void addPhone(
      LiveActivities& live, std::function<LinkService*()> link, PanelManager& panels, const NotificationManager& notifications
  );
  // Calls in the apps of this computer, from their notifications.
  void addAppCalls(LiveActivities& live, NotificationManager& notifications, const PanelManager& panels);
  void addRecording(LiveActivities& live, std::function<ScreenRecorder*()> recorder, const RecordingInterface& controls);
  // `changed`: what the source gives changed by itself.
  void addTimers(LiveActivities& live, CountdownService& countdowns, std::function<void()> changed);
  // Notices that stay until their sender closes them.
  void addPausedJobs(LiveActivities& live, NotificationManager& notifications, PanelManager& panels);

  // A session end that waits while the user saves in an open app (DESIGN.md D3).
  void addSessionEnd(LiveActivities& live, PowerOverlay& overlay);
  void addShutdown(LiveActivities& live, std::function<PowerConfigService*()> power, const ConfigService& config);
  // Restart or Shut Down waiting behind a block inhibitor or an update ("When done", DESIGN.md D3).
  void addWaitingSession(
      LiveActivities& live, SessionGuard& guard, std::function<SoftwareUpdateService*()> updates, PanelManager& panels
  );

  // The file jobs of every app.
  void addFileJobs(LiveActivities& live, DesktopIcons& icons, CompositorPlatform& platform);
  void addStoreInstalls(LiveActivities& live, std::function<StoreProvider*()> store);

} // namespace live_sources
