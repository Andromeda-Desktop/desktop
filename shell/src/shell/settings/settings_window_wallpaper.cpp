#include "compositors/shell_wayland_connection.h"
#include "shell/settings/settings_content_wallpaper.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_window.h"
#include "theme/theme_service.h"

#include <algorithm>

void SettingsWindow::addWallpaperContent(const std::function<settings::SettingsContentContext()>& contentContext) {
  if (m_buildPart != "wallpaper" || !m_detail.empty()) {
    return;
  }
  m_wallpaperScanner.setOnComplete([this] { requestContentRebuild(); });
  settings::SettingsControlFactory factory(contentContext());
  const auto rows = shownRows();
  const auto edit = std::ranges::find_if(rows, [](const auto* row) {
    return row->section == settings::SettingsSection::Desktop && row->path.empty();
  });
  settings::addSettingsWallpaper(
      *m_contentContainer, factory.context(),
      settings::WallpaperPickerContext{
          .wayland = m_wayland,
          .thumbnails = m_thumbnails,
          .scanner = m_wallpaperScanner,
          .display = m_wallpaperDisplay,
          .dayPart = m_wallpaperDayPart,
          .dayFiles = m_wallpaperDayFiles,
          .replaced = m_replacedWallpapers,
          .lightMode = m_themeService != nullptr && m_themeService->isLightMode(),
          .requestFrame =
              [this] {
                if (m_surface != nullptr) {
                  m_surface->requestLayout();
                }
              },
          .openPanel = m_openWallpaperPanel,
          .openLockPicker = m_openLockWallpaper,
          .rows = rows,
          .editWidgets = edit != rows.end() ? *edit : nullptr,
          .factory = &factory,
          .renderer = &m_surface->renderTarget().renderer(),
          .wallpaper = pictureWallpaper(),
          .parts = openParts(),
      }
  );
}
