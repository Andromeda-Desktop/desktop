#include "compositors/compositor_platform.h"
#include "i18n/i18n.h"
#include "render/render_target.h"
#include "shell/settings/settings_content.h"
#include "shell/settings/settings_content_window_rules.h"
#include "shell/settings/settings_sheet_modal.h"
#include "shell/settings/settings_window.h"
#include "app_catalog/app_identity.h"
#include "app_catalog/desktop_entry.h"
#include "system/window_rules_service.h"
#include "ui/controls/flex.h"
#include "ui/style.h"
#include "util/string_utils.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <utility>

// The id an app's windows carry. An open window knows; else StartupWMClass is the app's own word for it.
std::string SettingsWindow::windowAppId(const DesktopEntry& entry) const {
  if (m_platform != nullptr) {
    const auto windows = m_platform->windowsForApp(StringUtils::toLower(entry.id), entry.startupWmClassLower);
    if (!windows.empty() && !windows.front().appId.empty()) {
      return windows.front().appId;
    }
  }
  return entry.startupWmClass.empty() ? entry.id : entry.startupWmClass;
}

void SettingsWindow::setWindowRules(WindowRulesService* rules) {
  m_windowRules = rules;
  if (rules != nullptr) {
    // Rules come from the compositor, so the token is never taken back: the service goes with the application.
    (void)rules->addListener([this] {
      if (isOpen() && (pageHasPart("windows") || pageHasPart("games"))) {
        requestContentRebuild();
      }
      if (m_ruleSheetOpen) {
        m_editorSheetModal->rebuildBody();
      }
    });
  }
}

void SettingsWindow::addWindowRulesContent(float scale) {
  if (m_buildPart != "windows" || m_windowRules == nullptr || !m_windowRules->ready()) {
    return;
  }
  const auto screens = availableOutputs();
  m_contentContainer->addChild(settings::makeSettingsWindowRules({
      .scale = scale,
      .rules = m_windowRules->rules(),
      .entries = windowDesktopEntries(),
      .screens = screens,
      .appIcon = [this](const DesktopEntry& entry, float size) { return appIcon(entry, size); },
      .open = [this](std::string appId) { openWindowRuleSheet(std::move(appId)); },
      .add =
          [this] {
            openSearchPickerPopup(settings::appPickerRequest(
                *desktopEntriesSnapshot(), {},
                [this](const std::string& id) {
                  const auto entries = desktopEntriesSnapshot();
                  const auto entry = std::ranges::find(*entries, id, &DesktopEntry::id);
                  if (entry != entries->end()) {
                    openWindowRuleSheet(windowAppId(*entry));
                  }
                }
            ));
          },
  }));
}

void SettingsWindow::openWindowRuleSheet(std::string appId) {
  if (m_windowRules == nullptr || appId.empty()) {
    return;
  }
  if (m_editorSheetModal == nullptr) {
    m_editorSheetModal = std::make_unique<settings::SettingsSheetModal>();
    m_editorSheetModal->initialize(m_modalHost, [this] { dismissOpenSelectDropdown(); });
  } else if (m_editorSheetModal->isOpen()) {
    m_editorSheetModal->close();
  }
  const auto entry = app_identity::findDesktopEntry(appId, windowDesktopEntries());
  auto draft = std::make_shared<WindowRuleSettings>(m_windowRules->own(appId));
  // Answers that come after this sheet closed have nowhere to show; only onClosed owns the token.
  auto token = std::make_shared<char>();
  const auto change = [this, appId, draft, weak = std::weak_ptr<char>(token)](const WindowRuleSettings& settings) {
    if (settings == *draft) {
      return;
    }
    *draft = settings;
    m_editorSheetModal->clearStatusMessage();
    m_windowRules->set(appId, settings, [this, weak](const std::string& reason) {
      if (!weak.expired() && m_editorSheetModal->isOpen()) {
        m_editorSheetModal->setStatusMessage(reason, true);
      }
    });
    m_editorSheetModal->rebuildBody();
  };
  m_editorSheetModal->open(settings::SettingsSheetRequest{
      .sheetTitle = entry && !entry->name.empty() ? entry->name : appId,
      .createLeadingAction =
          [this, entry](float scale) { return entry ? appIcon(*entry, Tokens::sizeControlM * scale) : nullptr; },
      .populateSheetBody =
          [this, appId, draft, change](Flex& body, float scale) {
            *draft = m_windowRules->own(appId); // the game tools and the window menu write the same rule
            const auto screens = availableOutputs();
            settings::WindowRuleSheetContext ctx{
                .scale = scale,
                .settings = *draft,
                .renderer = &m_surface->renderTarget().renderer(),
                .wallpaper = pictureWallpaper(),
                .change = change,
                .remove =
                    [this, appId, change] {
                      change({});
                      m_editorSheetModal->close();
                    },
                .done = [this] { m_editorSheetModal->close(); },
            };
            if (screens.size() > 1) {
              ctx.screens = screens;
            }
            if (m_platform != nullptr) {
              for (const auto& workspace : m_platform->workspaces()) {
                const bool numbered = !workspace.name.empty()
                    && std::ranges::all_of(workspace.name, [](char c) { return c >= '0' && c <= '9'; });
                if (!workspace.name.empty() && !numbered
                    && !std::ranges::contains(ctx.workspaceNames, workspace.name)) {
                  ctx.workspaceNames.push_back(workspace.name);
                }
              }
              ctx.workspaces =
                  std::max(ctx.workspaces, static_cast<std::int32_t>(m_platform->workspaces(m_output).size()));
              const auto windows = m_platform->windowsForApp(StringUtils::toLower(appId), {});
              for (const auto& window : windows) {
                const auto shown = m_platform->menuWindow(window.identifier);
                if (shown && shown->width > 0 && shown->height > 0) {
                  ctx.sizeNow = std::pair{shown->width, shown->height};
                  break;
                }
              }
            }
            settings::addWindowRuleSheet(body, ctx);
          },
      .minWidth = 480.0F,
      .maxWidth = 560.0F,
      .onClosed =
          [this, token]() mutable {
            token.reset();
            m_ruleSheetOpen = false;
          },
  });
  m_ruleSheetOpen = true;
}
