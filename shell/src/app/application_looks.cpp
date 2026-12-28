#include "app/main_loop.h"
#include "app/modules/wallpaper_depth_module.h"
#include "application.h"
#include "compositors/settings_control.h"
#include "config/locale_settings.h"
#include "config/accessibility_settings.h"
#include "config/theme_settings.h"
#include "core/log.h"
#include "dbus/session_bus.h"
#include "i18n/i18n_service.h"
#include "shell/large_text/large_text.h"
#include "shell/settings/settings_provider.h"
#include "system/system_font.h"
#include "ui/controls/context_menu_popup.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>

namespace {
  constexpr Logger kLog("app");
} // namespace

void Application::initTextAndLanguage() {
  const auto shellFontFamily = [this] {
    return system_font::resolveFamily(system_font::themeFamily(), m_systemFontFamily);
  };
  // Shared by the config reload and the system font watch, so both compare against the last applied values.
  auto syncShellFont = std::make_shared<std::function<void()>>(
      [this, shellFontFamily, lastShellFontFamily = shellFontFamily(),
       lastTextScale = accessibilitySettings(m_configService.config()).textScale] mutable {
        const std::string newShellFontFamily = shellFontFamily();
        const float newTextScale = accessibilitySettings(m_configService.config()).textScale;
        if (newShellFontFamily == lastShellFontFamily && newTextScale == lastTextScale) {
          return;
        }

        lastShellFontFamily = newShellFontFamily;
        lastTextScale = newTextScale;
        m_renderContext.setTextFontFamily(newShellFontFamily);
        m_renderContext.setTextScale(newTextScale);
        m_bar.reload();
        layOutText();
        m_desktopIcons.sync(); // its grid follows the height of a name
      }
  );
  m_configService.addReloadCallback(
      // The family comes from the theme's tokens, the text scale from accessibility.
      [](const ConfigChangeSet& change) {
        return change.changed<ThemeConfig>() || change.changed<AccessibilityConfig>();
      },
      [syncShellFont] { (*syncShellFont)(); }, "shell-font-family"
  );
  for (const auto& file : system_font::watchFiles()) {
    m_fileWatcher.watch(
        file,
        [this, syncShellFont] {
          m_systemFontFamily = system_font::readFamily();
          (*syncShellFont)();
        },
        FileWatcher::WatchTrigger::WriteCompleted
    );
  }

  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) {
        return change.changed([](const Config& config) { return std::tie(localeSettings(config).lang); });
      },
      [this, lastRtl = i18n::Service::instance().rtl()] mutable {
        const bool rtl = i18n::Service::instance().rtl();
        if (rtl == lastRtl) {
          return;
        }

        lastRtl = rtl;
        Style::setRtl(rtl);
        m_renderContext.setTextBaseDirection(rtl);
        m_bar.requestLayout();
        layOutText();
      },
      "shell-language-direction"
  );
}

void Application::layOutText() {
  m_dock.requestLayout();
  m_desktopWidgetsController.requestLayout();
  m_lockscreenWidgetsController.requestLayout();
  m_panelManager.requestLayout();
  m_lockScreen.onFontChanged();
  ContextMenuPopup::relayoutOpen();
  m_settingsWindow.onFontChanged();
  m_colorPickerDialogPopup.requestLayout();
  m_glyphPickerDialogPopup.requestLayout();
  m_fileDialogPopup.requestLayout();
  m_searchPickerDialogPopup.requestLayout();
  m_greeterSync.scheduleAuto();
}

void Application::initLiveAppearance() {
  m_liveAppearance.setOnExternalScheme([this](std::string_view scheme) {
    m_configService.adoptThemeMode(scheme == "light" ? ThemeMode::Light : ThemeMode::Dark);
  });
  m_configService.setThemeModeDecidedCallback([this](bool adopted) {
    m_liveAppearance.schemeDecided();
    if (!adopted) {
      m_themeService.onConfigReload(); // what it published while the choice waited did not count
    }
  });
  m_liveAppearance.setOnBatch([this](const SettingsControl& compositor) { onCompositorSettings(compositor); });
  m_liveAppearance.initialize(m_wayland, [this](const LiveAppearance& appearance) { applyAppearance(appearance); });
}

void Application::onCompositorSettings(const SettingsControl& compositor) {
  if (m_bus != nullptr && m_largeText != nullptr) {
    m_largeText->setPointerSize(compositor.value("input.cursor.size"));
    m_largeText->setEnabled(m_bus->connection(), compositor.value("input.accessibility.large_text") == "true");
  }
  m_configService.seedScalesFromCompositor(
      [&compositor](std::string_view key) { return compositor.value(key); },
      [&compositor](std::string_view key) { return compositor.customized(key); }
  );
  m_configService.moveLegacyCompositorSettings(
      [&compositor](std::string_view key) { return compositor.value(key); }, compositor.lastFailure(),
      [this](const std::string& key, const std::string& value) { m_liveAppearance.set(key, value); }
  );
  m_configService.moveLegacyCompositorThemeKeys(
      [&compositor](std::string_view key) { return compositor.value(key); },
      [&compositor](std::string_view key) { return compositor.customized(key); },
      [this](const std::string& key, const std::string& value) { m_liveAppearance.set(key, value); },
      m_liveAppearance.paletteAccent()
  );
  if (m_settingsProvider != nullptr) {
    m_settingsProvider->onCompositorSettings(compositor.lastFailure());
  }
}

void Application::applyAppearance(const LiveAppearance& appearance) {
  kLog.info(
      "live appearance: glass_tint={:.2f} glass_blur={:.2f} glass_lens={:.2f} window_glass_tint={:.2f} window_glass_blur={:.2f} reduce_transparency={} increase_contrast={} reduce_motion={} accent={}",
      appearance.glass.tint, appearance.glass.blur, appearance.glass.lens, appearance.glass.windowTint,
      appearance.glass.windowBlur, appearance.glass.reduceTransparency,
      appearance.increaseContrast, appearance.reduceMotion, appearance.accent
  );
  Style::setGlass(appearance.glass, appearance.blurEnabled);
  // Reduce Transparency turns the lock clock's depth off.
  m_wallpaperDepthModule->sync();
  if (Style::windowButtonsLeft() != appearance.titleBarButtonsLeft
      || Style::windowButtonStyle() != appearance.titleBarStyle) {
    Style::setWindowButtonsLeft(appearance.titleBarButtonsLeft);
    Style::setWindowButtonStyle(appearance.titleBarStyle);
    m_settingsWindow.onWindowButtonsChanged();
  }
  MainLoop::setDeveloperDiagnostics(appearance.developerDiagnostics);
  applyLiveMotion(appearance);
  m_themeService.setLiveAppearance(appearance.accent, appearance.increaseContrast);
  m_appSettings.onAppearanceChanged(appearance);
  syncToolkitTheme();
  // Bar and dock re-apply their material fills on this signal; the other glass surfaces re-read them on reload.
  paletteChanged().emit();
  m_panelManager.onConfigReloaded();
  m_osdOverlay.onConfigReload();
  m_settingsWindow.onGlassChanged();
  requestAllSurfacesRedraw();
}
