#include "compositors/shell_wayland_connection.h"
#include "shell/settings/settings_content_wallpaper.h"
#include "shell/settings/settings_window.h"
#include "theme/theme_service.h"

void SettingsWindow::addWallpaperContent(const std::function<settings::SettingsContentContext()>& contentContext) {
  if (m_selectedSection != "wallpaper" || !m_detail.empty()) {
    return;
  }
  m_wallpaperScanner.setOnComplete([this] { requestContentRebuild(); });
  settings::addSettingsWallpaper(
      *m_contentContainer, contentContext(),
      settings::WallpaperPickerContext{
          .wayland = m_wayland,
          .thumbnails = m_thumbnails,
          .scanner = m_wallpaperScanner,
          .display = m_wallpaperDisplay,
          .replaced = m_replacedWallpapers,
          .lightMode = m_themeService != nullptr && m_themeService->isLightMode(),
          .requestFrame =
              [this] {
                if (m_surface != nullptr) {
                  m_surface->requestLayout();
                }
              },
          .openPanel = m_openWallpaperPanel,
      }
  );
}
