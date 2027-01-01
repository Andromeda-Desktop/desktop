#include "clipboard/clipboard_service.h"
#include "core/log.h"
#include "core/process/process.h"
#include "dbus/andromeda/software_update_service.h"
#include "i18n/i18n.h"
#include "protocols/async_file_writer.h"
#include "shell/settings/settings_content_software_update.h"
#include "shell/settings/settings_window.h"
#include "util/file_utils.h"

#include <filesystem>
#include <string>
#include <vector>

namespace {
  constexpr Logger kLog("software-update");
} // namespace

void SettingsWindow::addSoftwareUpdateContent(float scale) {
  const bool options = m_buildPart == "update-options";
  if (m_buildPart != "software-update" && !options) {
    return;
  }
  SoftwareUpdateService* service = m_softwareUpdateProvider ? m_softwareUpdateProvider() : nullptr;
  // Reading Update1 D-Bus activates it: only while the page is open, once per visit.
  if (service != nullptr && !m_softwareUpdateRead) {
    m_softwareUpdateRead = true;
    service->refresh();
  }
  // "update:<title>\t<what>"
  const auto tab = m_detail.find('\t');
  const std::string detail =
      m_detail.starts_with("update:") && tab != std::string::npos ? m_detail.substr(tab + 1) : std::string();
  // andromeda-update-check.service skips its run while this file exists.
  const std::filesystem::path checkOff = FileUtils::expandXdgBaseDir("$XDG_CONFIG_HOME/andromeda/update-check-off");
  std::error_code ec;
  const bool checkDaily = !std::filesystem::exists(checkOff, ec);
  settings::addSoftwareUpdate(
      *m_contentContainer, scale, service, detail, m_softwareUpdateDetails,
      m_hookFailuresProvider ? m_hookFailuresProvider() : std::vector<std::pair<std::string, std::string>>{},
      checkDaily, options,
      settings::SoftwareUpdateActions{
          .check = [service] { service->checkNow(); },
          .markNewsRead = [service] { service->markNewsRead(); },
          .upgrade = [service] { service->upgrade(); },
          .upgradeAndromeda = [service] { service->upgradeAndromeda(); },
          .retry = [service] { service->retry(); },
          .accept = [service] { service->acceptAndUpgrade(); },
          .allowApp = [service](const std::string& id) { service->allowApp(id); },
          .scheduleTonight = [service](bool enable) { service->scheduleTonight(enable); },
          .restart = [this] {
            if (m_restartSession) {
              m_restartSession();
            }
          },
          .openLink = [](const std::string& url) { (void)process::runAsync(std::vector<std::string>{"xdg-open", url}); },
          .openDetail = [this](const std::string& title, const std::string& what) {
            openDetail("update:" + title + "\t" + what);
          },
          .copy = [this](const std::string& text) {
            if (m_clipboardService != nullptr) {
              (void)m_clipboardService->copyText(text);
            }
          },
          .setCheckDaily =
              [this, checkOff](bool on) {
                andromeda::runFileOpAsync(
                    [checkOff, on] {
                      std::error_code error;
                      if (on) {
                        const bool removed = std::filesystem::remove(checkOff, error);
                        return !error && (!removed || andromeda::syncPublishedPath(checkOff.parent_path()));
                      }
                      return andromeda::writeFileReplacing(checkOff, "", {.synced = true});
                    },
                    [this, alive = std::weak_ptr<void>(m_aliveGuard), checkOff](bool ok) {
                      if (alive.expired()) {
                        return;
                      }
                      if (!ok) {
                        kLog.warn("check daily: cannot change {}", checkOff.string());
                        showTransientStatus(i18n::tr("settings.errors.write"), true);
                      }
                      requestContentRebuild();
                    }
                );
              },
          .setChannel = [service](SoftwareUpdateChannel channel) { service->setChannel(channel); },
          .toggleDetails =
              [this](const std::string& failure) {
                m_softwareUpdateDetails = m_softwareUpdateDetails == failure ? std::string() : failure;
                requestContentRebuild();
              },
      }
  );
}

void SettingsWindow::onSoftwareUpdateChanged() {
  onHomeValuesChanged();
  if (isOpen() && pageHasPart("software-update") && m_searchQuery.empty()) {
    requestContentRebuild();
  }
}
