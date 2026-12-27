#pragma once

#include "app/color_scheme.h"
#include "app/document_open_bus.h"
#include <functional>
#include <memory>
#include <string>
#include <vector>

class AppLoop;
class SessionBus;

// The desktop session services of one app process: single instance, the appearance settings, accessibility.
// Linux: session bus (D-Bus activation, the settings portal, AT-SPI). macOS: none yet.
class AppServices {
public:
  struct Callbacks {
    std::function<void(const std::string& token)> activate;
    std::function<void(const std::vector<std::string>& uris, const std::string& token)> open;
    std::function<void(const std::string& name, const std::vector<std::string>& parameter, const std::string& token)>
        action;
    std::function<void()> appearanceChanged;
    std::function<void()> sessionLost; // the session ended under the app: quit and flush
    std::function<bool()> quitting;
    document_open_bus::Callbacks documentOpen;
  };

  virtual ~AppServices() = default;

  // False when a running instance took the launch or already serves the requested name.
  [[nodiscard]] virtual bool claim(const std::vector<std::string>& uris, const std::string& action, bool serviceStart) = 0;
  // Adds the services' poll sources to the loop; detach() removes them.
  virtual void attach(AppLoop& loop) = 0;
  virtual void detach(AppLoop& loop) = 0;
  // Applies replies that already arrived (the appearance), so the first window is built once.
  virtual void processPendingEvents() = 0;
  // Waits a few frames at most for the first appearance, so a window opens at its size; not from a bus callback.
  virtual void awaitAppearance() = 0;
  [[nodiscard]] virtual bool hasAppearance() const = 0;
  [[nodiscard]] virtual float uiScale() const = 0;
  [[nodiscard]] virtual float textScale() const = 0;
  [[nodiscard]] virtual bool holdMotion() const = 0;
  [[nodiscard]] virtual bool hour24() const = 0; // the desktop's clock
  [[nodiscard]] virtual bool noteReminders() const = 0;
  virtual void setColorScheme(ColorScheme scheme) = 0;
  // Null when the platform has no session bus or it is not reachable.
  [[nodiscard]] virtual SessionBus* bus() = 0;
  // A logout, restart or shutdown is under way: windows that close now were not closed by the user.
  [[nodiscard]] virtual bool sessionEnding() const = 0;
  // The unique bus name that sent the last files to open; empty for a launch from the command line.
  [[nodiscard]] virtual std::string openSender() const { return {}; }
  // Shows the files (absolute paths), selected, in the desktop's file manager.
  virtual void showInFolder(const std::vector<std::string>& paths) = 0;
  // Opens the URI in the app with this id (Linux: its desktop id, macOS: its bundle id), else in the default app.
  virtual void openWith(const std::string& appId, const std::string& uri) = 0;
};

// singleInstance false: claim() always takes the launch.
[[nodiscard]] std::unique_ptr<AppServices> createAppServices(
    const std::string& appId, const std::string& appName, bool singleInstance, AppServices::Callbacks callbacks
);
// Before the app object exists: true when a running instance took this launch.
[[nodiscard]] bool forwardLaunch(const std::string& appId, const std::vector<std::string>& uris, const std::string& action);
// andromeda-appd: forks one child per launch request that accept() takes, after warmup; returns the child's argv.
// Empty where there is no zygote.
[[nodiscard]] std::vector<std::string> serveAppZygote(
    const std::string& name, const std::function<void()>& warmup,
    const std::function<bool(const std::vector<std::string>& argv)>& accept
);
