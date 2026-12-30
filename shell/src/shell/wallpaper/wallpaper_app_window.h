#pragma once

#include <functional>
#include <string>

struct DesktopEntry;
class CompositorPlatform;
class NotificationManager;
struct wl_output;

// The picker's window as the shell sees it: it runs in the Wallpaper app (dev.andromeda.Wallpaper).
class WallpaperAppWindow {
public:
  // `running`: the app is on the session bus.
  WallpaperAppWindow(CompositorPlatform& compositor, NotificationManager& notifications, std::function<bool()> running);

  // Starts the app, or brings its window forward with `token`.
  void open(const std::string& token);
  // The same, with the lock screen to pick for.
  void openForLockScreen(const std::string& token);
  // Closes the window when it is the one in use on `output`, else opens it.
  void toggle(wl_output* output, const std::string& token, bool panelOpen);
  void close();
  [[nodiscard]] bool isOpen() const { return m_running(); }

private:
  // Tells the user to install the app when it is not there.
  [[nodiscard]] const DesktopEntry* entry() const;
  void runAction(const char* action, const std::string& token);

  CompositorPlatform& m_compositor;
  NotificationManager& m_notifications;
  std::function<bool()> m_running;
};
