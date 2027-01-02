#include "app_catalog/desktop_entry.h"
#include "compositors/andromeda/andromeda_runtime.h"
#include "compositors/compositor_detect.h"
#include "compositors/compositor_platform.h"
#include "compositors/settings_writes.h"
#include "compositors/shell_wayland_connection.h"
#include "i18n/i18n.h"
#include "render/core/async_texture_cache.h"
#include "shell/settings/quick_setting.h"
#include "shell/settings/settings_content_gestures.h"
#include "shell/settings/settings_content_input.h"
#include "shell/settings/settings_content_shortcuts.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_window.h"
#include "system/icon_resolver.h"
#include "ui/builders.h"
#include "ui/controls/image.h"
#include "ui/letter_icon.h"

#include <algorithm>
#include <cstdlib>
#include <utility>

void SettingsWindow::ensureCompositorSettings() {
  if (m_compositorSettings != nullptr || m_wayland == nullptr) {
    return;
  }
  const auto [name, version] = m_wayland->desktopSettingsGlobal();
  if (name == 0) {
    return;
  }
  m_compositorSettings = std::make_unique<SettingsControl>(m_wayland->registry(), name, version, [this]() {
    const std::string& failure = m_compositorSettings->lastFailure();
    if (!failure.empty() && failure != m_shownCompositorFailure) {
      m_shownCompositorFailure = failure;
      showTransientStatus(failure, true);
      return;
    }
    // The first batch adds whole pages, so the page list rebuilds with the content.
    if (!std::exchange(m_compositorPagesShown, true)) {
      requestSceneRebuild();
      return;
    }
    requestContentRebuild(/*refreshRegistry=*/true, /*refreshFilterRow=*/true);
  });
}

void SettingsWindow::setCompositorSetting(const std::string& key, const std::string& value) {
  setCompositorSettings({{key, value}});
}

void SettingsWindow::setCompositorSettings(const std::vector<std::pair<std::string, std::string>>& writes) {
  if (m_compositorSettings == nullptr || m_config == nullptr || writes.empty()) {
    return;
  }
  m_shownCompositorFailure.clear();
  settings::commitCompositorWrites(*m_compositorSettings, *m_config, writes);
}

void SettingsWindow::addInputContent(
    float scale, const std::function<settings::SettingsContentContext()>& contentContext
) {
  const bool pointer = m_buildPart == "mouse";
  if (!pointer && m_buildPart != "keyboard") {
    return;
  }
  if (!m_xkbCatalog.has_value()) {
    m_xkbCatalog = xkb::loadCatalog();
  }

  settings::SettingsControlFactory factory(contentContext());
  settings::addSettingsInput(
      *m_contentContainer,
      settings::SettingsInputContext{
          .scale = scale,
          .input = m_compositorSettings.get(),
          .catalog = &*m_xkbCatalog,
          .set = [this](std::string key, std::string value) { setCompositorSetting(key, value); },
          .factory = &factory,
          .renderer = &m_surface->renderTarget().renderer(),
          .wallpaper = pictureWallpaper(),
          .pointer = pointer,
          .layoutInUse = !pointer && m_platform != nullptr ? m_platform->currentKeyboardLayoutName()
                                                           : std::string{},
          .tryText = &m_keyTryText,
          .openPage = [this](std::string page) { navigateTo(std::move(page)); },
      }
  );
  if (pointer) {
    addGesturesContent(factory);
  }
}

void SettingsWindow::addGesturesContent(settings::SettingsControlFactory& factory) {
  // E2E hook: a headless desktop has no touchpad.
  const bool touchpad = std::getenv("ANDROMEDA_SETTINGS_TEST_TOUCHPAD") != nullptr
      || (m_compositorSettings != nullptr
          && std::ranges::contains(m_compositorSettings->devices(), InputDeviceKind::Touchpad, &InputDevice::kind));
  bool workspacesHorizontal = false;
  if (m_platform != nullptr && compositors::isAndromeda()) {
    const auto outputs = m_platform->andromedaRuntime().commandResult("outputs");
    if (outputs && outputs->is_array()) {
      workspacesHorizontal = std::ranges::any_of(*outputs, [](const auto& output) {
        const auto axis = output.find("workspace_axis");
        return output.value("focused", false) && axis != output.end() && *axis == "horizontal";
      });
    }
  }
  auto section = settings::makeSettingsGestures({
      .input = m_compositorSettings.get(),
      .factory = &factory,
      .touchpad = touchpad,
      .workspacesHorizontal = workspacesHorizontal,
      .split = &m_splitGestures,
      .setSplit =
          [this](const std::string& slot, bool on) {
            if (on) {
              m_splitGestures.insert(slot);
            } else {
              m_splitGestures.erase(slot);
            }
          },
      .set =
          [this](const std::vector<std::pair<std::string, std::string>>& writes) {
            setCompositorSettings(writes);
            // Splitting volume into up and down changes the card, not the settings.
            requestContentRebuild();
          },
  });
  if (section != nullptr) {
    m_contentContainer->addChild(std::move(section));
  }
}

std::unique_ptr<Node> SettingsWindow::appIcon(const DesktopEntry& entry, float size) {
  // Function-local: the icon-theme walk must not run before main().
  static IconResolver resolver;
  if (m_surface == nullptr) {
    return nullptr;
  }
  std::string path = entry.icon.empty() ? std::string() : resolver.resolve(entry.icon, static_cast<int>(size));
  if (path.empty()) {
    path = letter_icon::source(entry.name);
  }
  if (path.empty()) {
    return nullptr;
  }
  Image* image = nullptr;
  auto node = ui::image({.out = &image, .fit = ImageFit::Contain, .width = size, .height = size});
  if (image == nullptr
      || image->load(m_surface->renderTarget().renderer(), path, {.targetSize = static_cast<int>(size), .mipmap = true})
          == ImageLoad::Failed) {
    return nullptr;
  }
  return node;
}

void SettingsWindow::addShortcutsContent(
    float scale, const std::function<settings::SettingsContentContext()>& contentContext
) {
  if (m_buildPart != "shortcuts") {
    return;
  }
  settings::SettingsControlFactory factory(contentContext());
  const auto entries = desktopEntriesSnapshot();
  settings::addSettingsShortcuts(
      *m_contentContainer,
      settings::SettingsShortcutsContext{
          .scale = scale,
          .rows = shownRows(),
          .factory = &factory,
          .compositor = m_compositorSettings.get(),
          .draft = m_shortcutDraft,
          .recordingRow = m_recordingShortcutRow,
          .entries = *entries,
          .appIcon = [this](const DesktopEntry& entry, float size) { return appIcon(entry, size); },
          .bind =
              [this](std::string chord, std::string action) {
                if (m_compositorSettings != nullptr) {
                  m_shownCompositorFailure.clear();
                  m_compositorSettings->bind(chord, action);
                }
              },
          .record =
              [this](std::string row, std::function<void(std::string)> onCaptured) {
                if (m_compositorSettings == nullptr) {
                  return;
                }
                m_recordingShortcutRow = std::move(row);
                m_compositorSettings->captureChord([this, onCaptured = std::move(onCaptured)](std::string chord) {
                  m_recordingShortcutRow.clear();
                  onCaptured(std::move(chord));
                  requestContentRebuild();
                });
                requestContentRebuild();
              },
          .cancelRecording =
              [this]() {
                if (m_compositorSettings != nullptr) {
                  m_compositorSettings->cancelCapture();
                }
                m_recordingShortcutRow.clear();
                requestContentRebuild();
              },
          .requestRebuild = [this]() { requestContentRebuild(); },
      }
  );
}
