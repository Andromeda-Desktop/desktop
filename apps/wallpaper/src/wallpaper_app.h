#pragma once

#include "app/desk_app.h"
#include "app/file_chooser.h"
#include "core/files/wallpaper_scanner.h"
#include "render/core/thumbnail_service.h"
#include "wallpaper_client.h"

#include <memory>

class WallpaperPanel;

class WallpaperApp final : public DeskApp {
public:
  WallpaperApp();
  ~WallpaperApp() override;

private:
  void startup() override;
  void shutdown() override;
  AppWindow& createWindow() override;
  void windowClosed(AppWindow& window) override;
  void windowSurfaceLost(AppWindow& window) override;
  void gpuLost() override;
  void action(const std::string& name, const std::vector<std::string>& parameter, const std::string& activationToken) override;

  void openSettings();

  ThumbnailService m_thumbnails;
  WallpaperScanner m_scanner;
  std::unique_ptr<WallpaperClient> m_client; // null without a session bus
  std::unique_ptr<desk::FileChooser> m_chooser;
  std::unique_ptr<WallpaperPanel> m_panel;   // the open window's
  bool m_openAtLockScreen = false;           // for the window that opens next
};
