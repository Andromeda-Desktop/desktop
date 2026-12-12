#include "config/config_service.h"
#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "ui/controls/label.h"
#include "shell/settings/settings_content_displays.h"
#include "shell/settings/settings_window.h"
#include "compositors/shell_wayland_connection.h"

#include <algorithm>
#include <chrono>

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

void SettingsWindow::addDisplaysContent(float scale) {
  if (m_selectedSection != "displays") {
    if (m_displayConfirmSecondsLeft == 0) {
      m_outputManagement.reset();
      m_mirrorControl.reset();
      m_displayEdits.clear();
      m_displayBaseline.clear();
    }
    return;
  }
  if (m_outputManagement == nullptr && m_wayland != nullptr) {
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

  const bool dirty = m_outputManagement != nullptr
      && m_outputManagement->ready()
      && m_displayEdits != currentDisplayConfigs(*m_outputManagement);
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
          .selected = m_selectedDisplay,
          .select = [this](std::string name) {
            m_selectedDisplay = std::move(name);
            requestContentRebuild();
          },
          .edit = [this](OutputHeadConfig config) { editDisplay(std::move(config)); },
          .apply = [this]() { applyDisplays(m_displayEdits, /*confirm=*/true); },
          .discard =
              [this]() {
                m_displayEdits = currentDisplayConfigs(*m_outputManagement);
                m_displayError.clear();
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
      }
  );
}

void SettingsWindow::onDisplaysChanged() {
  std::vector<OutputHeadConfig> current = currentDisplayConfigs(*m_outputManagement);
  if (!m_outputManagement->ready() || !editsStillValid(m_displayEdits, *m_outputManagement)) {
    m_displayEdits = current;
  } else {
    // A head the user has not touched follows the server, which may apply one configuration over several events.
    for (std::size_t i = 0; i < current.size(); ++i) {
      if (i >= m_displayBaseline.size()
          || m_displayBaseline[i].name != current[i].name
          || m_displayEdits[i] == m_displayBaseline[i]) {
        m_displayEdits[i] = current[i];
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
  requestContentRebuild();
}

void SettingsWindow::applyDisplays(std::vector<OutputHeadConfig> config, bool confirm) {
  if (m_outputManagement == nullptr) {
    return;
  }
  std::vector<OutputHeadConfig> previous = currentDisplayConfigs(*m_outputManagement);
  const bool sent = m_outputManagement->apply(
      config, /*testOnly=*/false, [this, previous = std::move(previous), confirm](OutputApplyResult result) mutable {
        if (result == OutputApplyResult::Succeeded && confirm) {
          m_displayRevertTo = std::move(previous);
          m_displayConfirmSecondsLeft = kDisplayConfirmSeconds;
          m_displayConfirmTimer.startRepeating(std::chrono::seconds(1), [this]() {
            if (--m_displayConfirmSecondsLeft <= 0) {
              finishDisplayConfirm(/*keep=*/false);
              return;
            }
            if (m_displayConfirmLabel != nullptr && m_surface != nullptr) {
              m_displayConfirmLabel->setText(
                  i18n::tr("settings.displays.confirm", "seconds", std::to_string(m_displayConfirmSecondsLeft))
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
    applyDisplays(std::exchange(m_displayRevertTo, {}), /*confirm=*/false);
  }
  m_displayRevertTo.clear();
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
