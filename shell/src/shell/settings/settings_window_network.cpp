#include "clipboard/clipboard_service.h"
#include "compositors/shell_wayland_connection.h"
#include "dbus/network/inetwork_service.h"
#include "net/uri.h"
#include "shell/dock/dock_drop.h"
#include "shell/settings/settings_content_network.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_window.h"
#include "shell/settings/vpn_page.h"
#include "wayland/drag_and_drop.h"
#include "wayland/toplevel_surface.h"

#include <algorithm>
#include <string>
#include <utility>

settings::VpnPage& SettingsWindow::vpnPage() {
  if (m_vpnPage == nullptr) {
    m_vpnPage = std::make_unique<settings::VpnPage>(settings::VpnPage::Host{
        .network = [this] { return m_networkProvider ? m_networkProvider() : nullptr; },
        .changed =
            [this] {
              if (isOpen() && pageHasPart("network")) {
                requestContentRebuild();
              }
            },
        // A check can end after the user went to another page, which then stays.
        .back =
            [this] {
              if (isOpen() && pageHasPart("network")) {
                leaveDetail();
              }
            },
        .frameReady =
            [this] {
              if (m_surface != nullptr) {
                m_surface->requestLayout();
              }
            },
    });
  }
  return *m_vpnPage;
}

void SettingsWindow::addNetworkContent(
    float scale, const std::function<settings::SettingsContentContext()>& contentContext
) {
  if (m_buildPart != "network") {
    return;
  }
  vpnPage().show(m_detail);
  settings::SettingsControlFactory factory(contentContext());
  const auto offline = std::ranges::find_if(m_settingsRegistry, [](const settings::SettingEntry& entry) {
    return settings::settingRowKey(entry) == "shell.offline_mode";
  });
  settings::addSettingsNetwork(
      *m_contentContainer,
      settings::SettingsNetworkContext{
          .scale = scale,
          .network = m_networkProvider ? m_networkProvider() : nullptr,
          .vpn = m_vpnPage.get(),
          .detail = m_detail,
          .dropping = m_vpnDropping,
          .factory = &factory,
          .offlineMode = offline != m_settingsRegistry.end() ? &*offline : nullptr,
          .parts = openParts(),
          .openPage = [this](std::string page) { navigateTo(std::move(page)); },
          .openDetail = [this](std::string detail) { openDetail(std::move(detail)); },
          .back = [this] { leaveDetail(); },
          .paste =
              [this] {
                if (const auto text = m_clipboardService != nullptr ? m_clipboardService->clipboardText() : std::nullopt) {
                  vpnPage().readText(*text);
                } else {
                  vpnPage().readText({});
                }
              },
          .copy =
              [this](std::string text) {
                if (m_clipboardService != nullptr) {
                  m_clipboardService->setClipboardText(std::move(text));
                }
              },
          .confirm =
              [this](std::string title, std::string body, std::string action, std::function<void()> confirmed) {
                showDeleteAlert(std::move(title), std::move(body), std::move(action), std::move(confirmed));
              },
      }
  );
}

bool SettingsWindow::takesVpnDrop() const {
  // The page is there once its content was built.
  return isOpen()
      && pageHasPart("network")
      && m_vpnPage != nullptr
      && m_vpnPage->setup() != nullptr
      && m_vpnPage->stage() == settings::VpnPage::Stage::Choose;
}

void SettingsWindow::setVpnDropping(bool dropping) {
  if (m_vpnDropping != dropping) {
    m_vpnDropping = dropping;
    if (isOpen() && pageHasPart("network")) {
      requestContentRebuild();
    }
  }
}

void SettingsWindow::attachDropTarget() {
  DragAndDrop* dnd = m_wayland != nullptr ? m_wayland->dragAndDrop() : nullptr;
  if (dnd == nullptr || m_surface == nullptr) {
    return;
  }
  dnd->setTarget(m_surface->wlSurface(), {
      .enter = [](const std::vector<std::string>& mimes) { return std::ranges::contains(mimes, uri::kUriListMime); },
      .motion = [this](float, float) -> std::uint32_t {
        setVpnDropping(takesVpnDrop());
        return m_vpnDropping ? DragAndDrop::Copy : DragAndDrop::None;
      },
      .leave = [this] { setVpnDropping(false); },
      .drop = [this](float, float, std::uint32_t, const std::string&, const std::string& data, DropTarget::Done done) {
        setVpnDropping(false);
        const auto paths = takesVpnDrop() ? shell::dock::localPaths(data) : std::vector<std::filesystem::path>{};
        if (paths.empty() || !done.take()) {
          done(false);
          return;
        }
        if (m_detail != settings::VpnPage::kAddDetail) {
          openDetail(std::string(settings::VpnPage::kAddDetail));
          vpnPage().show(m_detail);
        }
        vpnPage().readFile(paths.front());
        done(true);
      },
  });
}
