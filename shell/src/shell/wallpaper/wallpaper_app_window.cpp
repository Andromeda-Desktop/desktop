#include "shell/wallpaper/wallpaper_app_window.h"

#include "app_catalog/desktop_entry.h"
#include "compositors/compositor_platform.h"
#include "core/log.h"
#include "dbus/shell1/wallpaper_wire.h"
#include "i18n/i18n.h"
#include "notification/notification_manager.h"
#include "system/desktop_entry_launch.h"

#include <algorithm>

namespace {
  constexpr Logger kLog("wallpaper-app");
} // namespace

WallpaperAppWindow::WallpaperAppWindow(
    CompositorPlatform& compositor, NotificationManager& notifications, std::function<bool()> running
)
    : m_compositor(compositor), m_notifications(notifications), m_running(std::move(running)) {}

const DesktopEntry* WallpaperAppWindow::entry() const {
  const auto& entries = windowDesktopEntries();
  const auto entry = std::ranges::find(entries, wallpaper_wire::kApp, &DesktopEntry::id);
  if (entry != entries.end()) {
    return &*entry;
  }
  (void)m_notifications.addInternal(
      {.appName = kShellNotificationAppName,
       .summary = i18n::tr("notifications.internal.wallpaper-missing-title"),
       .body = i18n::tr("notifications.internal.wallpaper-missing-body"),
       .target = NoticeTarget::Nothing{}}
  );
  return nullptr;
}

void WallpaperAppWindow::open(const std::string& token) {
  const DesktopEntry* app = entry();
  if (app != nullptr
      && !desktop_entry_launch::launchEntry(*app, {.activationToken = token, .dbusActivatable = true})) {
    kLog.warn("failed to open the Wallpaper app");
  }
}

void WallpaperAppWindow::openForLockScreen(const std::string& token) {
  if (entry() != nullptr) {
    runAction(wallpaper_wire::kLockScreenAction, token);
  }
}

void WallpaperAppWindow::toggle(wl_output* output, const std::string& token, bool panelOpen) {
  const auto active = m_compositor.activeToplevel();
  if (m_running() && !panelOpen && active.has_value() && active->appId == wallpaper_wire::kApp && output != nullptr
      && m_compositor.activeToplevelOutput() == output) {
    // The app keeps a fullscreen window open.
    runAction("toggle", token);
    return;
  }
  open(token);
}

void WallpaperAppWindow::close() {
  if (m_running()) {
    runAction("app.quit", {});
  }
}

void WallpaperAppWindow::runAction(const char* action, const std::string& token) {
  if (!desktop_entry_launch::launchAction(
          DesktopAction{.id = action}, wallpaper_wire::kApp, {}, false,
          {.activationToken = token, .dbusActivatable = true}
      )) {
    kLog.warn("Wallpaper app: {} failed", action);
  }
}
