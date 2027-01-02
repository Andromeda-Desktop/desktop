#include "wallpaper_app.h"

#include "app/app_window.h"
#include "core/log.h"
#include "dbus/shell1/wallpaper_wire.h"
#include "i18n/i18n.h"
#include "i18n/i18n_service.h"
#include "platform/input_events.h"
#include "wallpaper_panel.h"

#include <glib.h>

#include <utility>

namespace {
  constexpr Logger kLog("wallpaper");
  constexpr auto kSettingsAppId = "dev.andromeda.Settings";
} // namespace

WallpaperApp::WallpaperApp() : DeskApp({.id = wallpaper_wire::kApp, .name = "Wallpaper"}) {
  i18n::Service::instance().addDomain("wallpaper", ANDROMEDA_TRANSLATIONS_DIR);
}

WallpaperApp::~WallpaperApp() { destroyWindows(); }

void WallpaperApp::startup() {
  loop().addSource(&m_thumbnails);
  m_thumbnails.keepReleasedUntil(loop().renderContext().idleCacheExpiry());
  m_chooser = std::make_unique<desk::FileChooser>(bus());
  if (SessionBus* session = bus()) {
    m_client = std::make_unique<WallpaperClient>(*session, [this] {
      if (m_panel != nullptr) {
        m_panel->clientChanged();
      }
    });
  }
}

void WallpaperApp::shutdown() { loop().removeSource(&m_thumbnails); }

AppWindow& WallpaperApp::createWindow() {
  auto& window = addWindow({
      .appId = info().id,
      .title = i18n::tr("wallpaper.panel.title"),
      .width = 980,
      .height = 700,
      .minWidth = 560,
      .minHeight = 440,
      .material = AppWindow::Material::Glass,
      .header = false,
  });
  m_panel = std::make_unique<WallpaperPanel>(
      window, loop(), m_thumbnails, m_scanner, m_client.get(), *m_chooser, [this] { openSettings(); }
  );
  m_panel->showLockScreen(std::exchange(m_openAtLockScreen, false));
  window.setContentBuilder([this](Renderer& renderer, float width, float height) {
    return m_panel->build(renderer, width, height);
  });
  window.setFirstKeyHandler([this](const KeyboardEvent& event) { return m_panel->handleKey(event); });
  return window;
}

void WallpaperApp::windowClosed(AppWindow& /*window*/) { m_panel.reset(); }

void WallpaperApp::windowSurfaceLost(AppWindow& /*window*/) {
  if (m_panel != nullptr) {
    m_panel->surfaceLost();
  }
}

void WallpaperApp::gpuLost() { m_thumbnails.abandonGpuResources(); }

void WallpaperApp::action(
    const std::string& name, const std::vector<std::string>& parameter, const std::string& activationToken
) {
  if (name == wallpaper_wire::kLockScreenAction) {
    if (m_panel != nullptr) {
      m_panel->showLockScreen(true);
    }
    m_openAtLockScreen = m_panel == nullptr;
    activate(activationToken);
    return;
  }
  if (name != "toggle") {
    DeskApp::action(name, parameter, activationToken);
    return;
  }
  // The shell asks for this only while the window is the one in use.
  if (AppWindow* window = activeWindow(); window != nullptr && !window->fullscreen()) {
    closeWindow(*window);
    return;
  }
  activate(activationToken);
}

void WallpaperApp::openSettings() {
  AppWindow* window = activeWindow();
  if (window == nullptr) {
    return;
  }
  const std::string token = window->activationToken(kSettingsAppId);
  const gchar* argv[] = {"andromeda-shell", "msg", "settings-open", "wallpaper", nullptr};
  gchar** environment = g_get_environ();
  if (!token.empty()) {
    environment = g_environ_setenv(environment, "XDG_ACTIVATION_TOKEN", token.c_str(), TRUE);
  }
  GError* error = nullptr;
  if (!g_spawn_async(
          nullptr, const_cast<gchar**>(argv), environment, G_SPAWN_SEARCH_PATH, nullptr, nullptr, nullptr, &error
      )) {
    kLog.warn("open settings: {}", error != nullptr ? error->message : "?");
    g_clear_error(&error);
  }
  g_strfreev(environment);
}
