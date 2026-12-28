#include "compositors/settings_control.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "shell/settings/settings_alert.h"
#include "shell/settings/settings_content_changes.h"
#include "shell/settings/settings_window.h"

#include <algorithm>
#include <ctime>
#include <utility>

namespace {

  std::vector<settings::SettingEntry>
  registryWithoutChanges(const ConfigService& config, const settings::RegistryEnvironment& environment) {
    const auto defaults = config.configWithoutOverrides();
    if (!defaults) {
      return {};
    }
    const BarConfig* bar = bars(*defaults).empty() ? nullptr : &bars(*defaults).front();
    return settings::buildSettingsRegistry(*defaults, bar, nullptr, environment);
  }

} // namespace

void SettingsWindow::addChangesContent(float scale) {
  if (m_selectedSection != "changes") {
    m_undoneHere = 0;
  }
  if (m_buildPart != "changes" || m_config == nullptr) {
    return;
  }
  if (m_defaultsRegistry.empty()) {
    m_defaultsRegistry = registryWithoutChanges(*m_config, buildRegistryEnvironment());
  }
  settings::addSettingsChanges(
      *m_contentContainer,
      settings::SettingsChangesContext{
          .scale = scale,
          .records = m_config->changeJournal().records(),
          .registry = m_settingsRegistry,
          .defaults = m_defaultsRegistry,
          .now = std::time(nullptr),
          .undo = [this](std::vector<std::size_t> indices) {
            DeferredCall::callLaterIfAlive(m_aliveGuard, [this, indices = std::move(indices)] {
              // Newest first, so the older positions stay as they are.
              for (const std::size_t index : indices) {
                if (!undoChange(index)) {
                  break;
                }
              }
            });
          },
          .openPage = [this](std::string page) { navigateTo(std::move(page)); },          .undoAll = [this, scale](std::size_t count) {
            settings::showSettingsAlert(
                m_modalHost,
                settings::SettingsAlertRequest{
                    .title = i18n::trp("settings.changes.undo-all-ask", static_cast<long>(count)),
                    .body = i18n::tr("settings.changes.undo-all-body"),
                    .buttons = {
                        {.text = i18n::tr("common.actions.cancel")},
                        {.text = i18n::tr("settings.changes.undo-all"),
                         .variant = ButtonVariant::Destructive,
                         .onClick = [this] {
                           DeferredCall::callLaterIfAlive(m_aliveGuard, [this] {
                             while (m_config != nullptr && !m_config->changeJournal().records().empty()
                                    && undoChange(m_config->changeJournal().records().size() - 1)) {
                             }
                           });
                         }},
                    },
                    // Cancel is the default, so Enter never undoes everything.
                    .defaultIndex = 0,
                    .scale = scale,
                }
            );
          },
          .undone = m_undoneHere > 0 ? m_config->changeJournal().redoNext() : nullptr,
          .putBack = [this] {
            DeferredCall::callLaterIfAlive(m_aliveGuard, [this] {
              if (m_undoneHere > 0) {
                --m_undoneHere;
                redoChange();
              }
            });
          },
      }
  );
}

bool SettingsWindow::undoChange(std::size_t index) {
  if (m_config == nullptr || index >= m_config->changeJournal().records().size()) {
    return false;
  }
  const std::size_t offered = m_undoneHere;
  if (m_selectedSection == "changes") {
    ++m_undoneHere; // counted before the step, which rebuilds the page
  }
  if (!finishJournalStep(m_config->undoChange(index))) {
    m_undoneHere = offered;
    return false;
  }
  return true;
}

void SettingsWindow::undoLastChange() {
  if (m_config == nullptr || m_config->changeJournal().records().empty()) {
    return;
  }
  const auto& records = m_config->changeJournal().records();
  const std::string title = settings::describeChange(records.back(), m_settingsRegistry, {}).title;
  if (undoChange(records.size() - 1) && m_selectedSection != "changes") {
    // The setting may stand on another page.
    showTransientStatus(i18n::tr("settings.changes.undone", "setting", title), false);
  }
}

void SettingsWindow::redoChange() {
  if (m_config == nullptr || !m_config->changeJournal().canRedo()) {
    return;
  }
  if (finishJournalStep(m_config->redoChange()) && m_selectedSection != "changes") {
    const auto& records = m_config->changeJournal().records();
    const std::string title = settings::describeChange(records.back(), m_settingsRegistry, {}).title;
    showTransientStatus(i18n::tr("settings.changes.redone", "setting", title), false);
  }
}

bool SettingsWindow::finishJournalStep(
    const std::optional<std::vector<std::pair<std::string, std::string>>>& compositorWrites
) {
  if (!compositorWrites) {
    markSettingsWriteError(i18n::tr("settings.errors.write"));
    return false;
  }
  if (m_compositorSettings != nullptr && !compositorWrites->empty()) {
    m_shownCompositorFailure.clear();
    m_compositorSettings->commitBatch([&] {
      for (const auto& [key, value] : *compositorWrites) {
        m_compositorSettings->set(key, value);
      }
    });
  }
  m_outsideConfigChange = false;
  markSettingsWriteSuccess(/*requestRebuild=*/true);
  return true;
}
