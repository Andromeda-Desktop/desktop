#include "compositors/shell_wayland_connection.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "dbus/logind/power_config_service.h"
#include "i18n/i18n.h"
#include "idle/idle_inhibitor.h"
#include "shell/settings/settings_content_displays.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_window.h"
#include "system/brightness_service.h"
#include "ui/controls/label.h"
#include "ui/controls/slider.h"
#include "ui/dialogs/file_dialog.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <optional>
#include <string_view>

namespace {

  constexpr int kDisplayConfirmSeconds = 15;

  std::vector<OutputHeadConfig> currentDisplayConfigs(const OutputManagement& outputs) {
    std::vector<OutputHeadConfig> configs;
    configs.reserve(outputs.heads().size());
    for (const OutputHead& head : outputs.heads()) {
      configs.push_back(OutputManagement::currentConfig(head));
    }
    return configs;
  }

  // An edit survives a state change only while its head and mode still exist.
  bool editsStillValid(const std::vector<OutputHeadConfig>& edits, const OutputManagement& outputs) {
    const auto& heads = outputs.heads();
    if (edits.size() != heads.size()) {
      return false;
    }
    for (std::size_t i = 0; i < heads.size(); ++i) {
      if (edits[i].name != heads[i].name
          || (edits[i].mode != nullptr && !std::ranges::contains(heads[i].modes, edits[i].mode, &OutputMode::handle))) {
        return false;
      }
    }
    return true;
  }

} // namespace

bool SettingsWindow::hasPendingDisplayEdits() const {
  return m_outputManagement != nullptr && m_outputManagement->ready()
      && m_displayEdits != currentDisplayConfigs(*m_outputManagement);
}

void SettingsWindow::addDisplaysContent(
    float scale, const std::function<settings::SettingsContentContext()>& contentContext
) {
  if (m_buildPart != "displays") {
    return;
  }
  if (m_outputManagement == nullptr && m_wayland != nullptr) {
    m_colorProfiles = settings::installedColorProfiles();
    const auto [name, version] = m_wayland->outputManagerGlobal();
    m_outputManagement =
        std::make_unique<OutputManagement>(m_wayland->registry(), name, version, [this]() { onDisplaysChanged(); });
    if (const auto [mirrorName, mirrorVersion] = m_wayland->desktopOutputGlobal(); mirrorName != 0) {
      m_mirrorControl = std::make_unique<MirrorControl>(m_wayland->registry(), mirrorName, mirrorVersion, [this]() {
        m_displayError = m_mirrorControl->lastFailure();
        requestContentRebuild();
      });
    }
  }

  const bool dirty = hasPendingDisplayEdits();
  const PowerConfigService* powerConfig = m_powerConfigProvider ? m_powerConfigProvider() : nullptr;
  BrightnessService* brightness = m_brightnessProvider ? m_brightnessProvider() : nullptr;
  settings::SettingsControlFactory factory(contentContext());
  settings::addSettingsDisplays(
      *m_contentContainer,
      settings::SettingsDisplaysContext{
          .scale = scale,
          .outputs = m_outputManagement.get(),
          .mirrors = m_mirrorControl.get(),
          .edits = m_displayEdits,
          .dirty = dirty,
          .confirmSecondsLeft = m_displayConfirmSecondsLeft,
          .confirmLabelOut = &m_displayConfirmLabel,
          .error = m_displayError,
          .note = m_displayNote,
          .footer = m_pageFooter,
          .selected = m_selectedDisplay,
          .select =
              [this](std::string name) {
                m_selectedDisplay = std::move(name);
                requestContentRebuild();
              },
          .edit = [this](OutputHeadConfig config) { editDisplay(std::move(config)); },
          .apply = [this]() { applyDisplays(m_displayEdits, /*confirm=*/true); },
          .discard =
              [this]() {
                m_displayEdits = currentDisplayConfigs(*m_outputManagement);
                m_displayError.clear();
                m_displayNote.clear();
                requestContentRebuild();
              },
          .keep = [this]() { finishDisplayConfirm(/*keep=*/true); },
          .revert = [this]() { finishDisplayConfirm(/*keep=*/false); },
          .setMirror =
              [this](std::string target, std::string source) {
                if (source.empty()) {
                  m_mirrorControl->clearMirror(target);
                } else {
                  m_mirrorControl->setMirror(target, source);
                }
              },
          .setProperty =
              [this](std::string target, std::string key, std::string value) {
                if (m_mirrorControl != nullptr) {
                  m_mirrorControl->setProperty(target, key, value);
                }
              },
          .lidKeepAwake = m_idleInhibitor != nullptr && m_idleInhibitor->lidKeepAwake(),
          .lidKeepAwakeAvailable = m_idleInhibitor != nullptr && m_idleInhibitor->lidAvailable(),
          .setLidKeepAwake =
              [this](bool on) {
                if (m_idleInhibitor != nullptr) {
                  m_idleInhibitor->setLidKeepAwake(on);
                }
                requestContentRebuild();
              },
          .lidIgnoredByPolicy = powerConfig != nullptr
              && powerConfig->state().lidBattery == "ignore"
              && (powerConfig->state().lidPower.empty() ? powerConfig->state().lidBattery
                                                        : powerConfig->state().lidPower)
                  == "ignore",
          .rows = shownRows(),
          .factory = &factory,
          .renderer = &m_surface->renderTarget().renderer(),
          .wallpaper = pictureWallpaper(),
          .brightness = brightness,
          .setBrightness =
              [brightness](const std::string& id, double value) {
                if (brightness != nullptr) {
                  brightness->setBrightness(id, static_cast<float>(value));
                }
              },
          .colorProfiles = m_colorProfiles,
          .addColorProfile = [this](std::string target) { addColorProfile(std::move(target)); },
          .brightnessSlider = &m_displayBrightness,
      }
  );
}

void SettingsWindow::addColorProfile(std::string target) {
  FileDialogOptions options;
  options.title = i18n::tr("settings.displays.color-add-title");
  options.extensions = {".icc", ".icm"};
  const auto tell = [this](std::string_view key) {
    m_displayError = i18n::tr(key);
    requestContentRebuild();
  };
  const bool opened = FileDialog::open(
      std::move(options), [this, tell, target = std::move(target)](std::optional<std::filesystem::path> file) {
        if (!file) {
          // The list still shows "Add a file" as picked.
          requestContentRebuild();
          return;
        }
        const auto added = settings::addColorProfile(*file, settings::ownColorProfiles());
        if (!added) {
          tell(
              added.error() == settings::ColorProfileProblem::NotAProfile ? "settings.displays.color-not-a-profile"
                                                                          : "settings.displays.color-not-saved"
          );
          return;
        }
        m_displayError.clear();
        m_colorProfiles = settings::installedColorProfiles();
        if (m_mirrorControl != nullptr) {
          m_mirrorControl->setProperty(target, "color_profile", added->string());
        }
        requestContentRebuild();
      }
  );
  if (!opened) {
    tell("settings.displays.color-not-opened");
  }
}

void SettingsWindow::onBrightnessChanged() {
  if (!isOpen() || m_displayBrightness == nullptr || m_outputManagement == nullptr || m_displayBrightness->dragging()) {
    return;
  }
  const BrightnessService* brightness = m_brightnessProvider ? m_brightnessProvider() : nullptr;
  const auto& heads = m_outputManagement->heads();
  const auto selected = std::ranges::find(heads, m_selectedDisplay, &OutputHead::name);
  const auto head = selected != heads.end() ? selected : heads.begin();
  const BrightnessDisplay* display =
      brightness != nullptr && head != heads.end() ? brightness->findDisplay(head->name) : nullptr;
  if (display != nullptr) {
    m_displayBrightness->setValue(display->brightness);
  }
}

void SettingsWindow::onDisplaysChanged() {
  std::vector<OutputHeadConfig> current = currentDisplayConfigs(*m_outputManagement);
  if (!m_outputManagement->ready() || !editsStillValid(m_displayEdits, *m_outputManagement)) {
    m_displayEdits = current;
  } else {
    // A head the user has not touched follows the server, which may apply one configuration over several events.
    for (std::size_t i = 0; i < current.size(); ++i) {
      if (i >= m_displayBaseline.size() || m_displayBaseline[i].name != current[i].name) {
        m_displayEdits[i] = current[i];
      } else {
        m_displayEdits[i] = settings::editAfterChange(m_displayEdits[i], m_displayBaseline[i], current[i]);
      }
    }
  }
  m_displayBaseline = std::move(current);
  requestContentRebuild();
}

void SettingsWindow::editDisplay(OutputHeadConfig config) {
  const auto it = std::ranges::find(m_displayEdits, config.name, &OutputHeadConfig::name);
  if (it == m_displayEdits.end()) {
    return;
  }
  *it = std::move(config);
  m_displayError.clear();
  m_displayNote.clear();
  requestContentRebuild();
}

void SettingsWindow::applyDisplays(std::vector<OutputHeadConfig> config, bool confirm) {
  if (m_outputManagement == nullptr) {
    return;
  }
  for (OutputHeadConfig& headConfig : config) {
    if (!headConfig.enabled) {
      continue;
    }
    if (headConfig.scale <= 0.0) {
      headConfig.scale = 1.0;
    }
    if (headConfig.mode == nullptr) {
      const auto& heads = m_outputManagement->heads();
      if (const auto headIt = std::ranges::find(heads, headConfig.name, &OutputHead::name);
          headIt != heads.end() && !headIt->modes.empty()) {
        const auto pref = std::ranges::find_if(headIt->modes, &OutputMode::preferred);
        headConfig.mode = (pref != headIt->modes.end() ? &*pref : &headIt->modes.front())->handle;
      }
    }
  }
  std::vector<OutputHeadConfig> previous = currentDisplayConfigs(*m_outputManagement);
  std::vector<std::string> held;
  for (const OutputHeadConfig& head : previous) {
    if (m_mirrorControl != nullptr && m_mirrorControl->property(head.name, "lid_hold") == "1") {
      held.push_back(head.name);
    }
  }
  const bool sent = m_outputManagement->apply(
      config, /*testOnly=*/false,
      [this, previous = std::move(previous), applied = config, held = std::move(held),
       confirm](OutputApplyResult result) mutable {
        if (result == OutputApplyResult::Succeeded && confirm) {
          m_displayRevertTo = std::move(previous);
          m_displayApplied = std::move(applied);
          m_displayRevertHeld = std::move(held);
          m_displayConfirmSecondsLeft = kDisplayConfirmSeconds;
          m_displayConfirmTimer.startRepeating(std::chrono::seconds(1), [this]() {
            if (--m_displayConfirmSecondsLeft <= 0) {
              finishDisplayConfirm(/*keep=*/false);
              return;
            }
            if (m_displayConfirmLabel != nullptr && m_surface != nullptr) {
              m_displayConfirmLabel->setText(
                  i18n::tr("settings.displays.confirm-countdown", "seconds", std::to_string(m_displayConfirmSecondsLeft))
              );
              m_surface->requestLayout();
            } else {
              requestContentRebuild();
            }
          });
        } else if (result == OutputApplyResult::Failed) {
          m_displayError = i18n::tr("settings.displays.failed");
        } else if (result == OutputApplyResult::Cancelled) {
          m_displayError = i18n::tr("settings.displays.cancelled");
        }
        requestContentRebuild();
        releaseDisplaysAfterClose();
      }
  );
  if (!sent) {
    m_displayError = i18n::tr("settings.displays.busy");
    requestContentRebuild();
  }
}

void SettingsWindow::finishDisplayConfirm(bool keep) {
  m_displayConfirmTimer.stop();
  m_displayConfirmSecondsLeft = 0;
  if (!keep) {
    std::vector<OutputHeadConfig> revert = std::exchange(m_displayRevertTo, {});
    if (m_outputManagement != nullptr) {
      const std::vector<OutputHeadConfig> current = currentDisplayConfigs(*m_outputManagement);
      for (OutputHeadConfig& head : revert) {
        const auto now = std::ranges::find(current, head.name, &OutputHeadConfig::name);
        if (now == current.end()) {
          continue;
        }
        const auto applied = std::ranges::find(m_displayApplied, head.name, &OutputHeadConfig::name);
        if (std::ranges::contains(m_displayRevertHeld, head.name)) {
          head = *now;
        } else if (applied != m_displayApplied.end()) {
          head = settings::revertedDisplay(std::move(head), *applied, *now);
        }
      }
    }
    applyDisplays(std::move(revert), /*confirm=*/false);
    m_displayNote = i18n::tr("settings.displays.reverted");
  }
  m_displayRevertTo.clear();
  m_displayApplied.clear();
  m_displayRevertHeld.clear();
  requestContentRebuild();
  releaseDisplaysAfterClose();
}

void SettingsWindow::releaseDisplaysAfterClose() {
  // Deferred: the caller may be inside an OutputManagement callback.
  DeferredCall::callLaterIfAlive(m_aliveGuard, [this] {
    if (isOpen() || m_displayConfirmSecondsLeft != 0 || (m_outputManagement != nullptr && m_outputManagement->busy())) {
      return;
    }
    m_outputManagement.reset();
    m_mirrorControl.reset();
    m_displayEdits.clear();
    m_displayBaseline.clear();
  });
}
