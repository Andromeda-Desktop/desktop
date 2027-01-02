#include "calendar/calendar_discovery_state.h"
#include "calendar/calendar_service.h"
#include "calendar/calendar_settings.h"
#include "calendar/vdir_reader.h"
#include "shell/settings/android_model.h"
#include "compositors/shell_wayland_connection.h"
#include "config/config_service.h"
#include "config/config_types.h"
#include "config/shadow_settings.h"
#include "net/offline_settings.h"
#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/shared_worker.h"
#include "dock/dock_settings.h"
#include "i18n/i18n.h"
#include "notification/notification_filter.h"
#include "notification/notification_settings.h"
#include "protocols/async_file_writer.h"
#include "render/render_context.h"
#include "render/scene/input_area.h"
#include "scripting/plugin_catalog.h"
#include "scripting/plugin_registry.h"
#include "scripting/plugins_config.h"
#include "session/session_settings.h"
#include "shell/bar/bar_widget_registry.h"
#include "shell/settings/bar_shown_lanes.h"
#include "shell/settings/bar_widget_editor.h"
#include "shell/color_spec_picker.h"
#include "shell/settings/notification_apps.h"
#include "shell/settings/plugin_store_content.h"
#include "shell/settings/settings_alert.h"
#include "shell/settings/settings_content.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_content_plugins.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_registry.h"
#include "shell/settings/settings_window.h"
#include "app_catalog/desktop_entry.h"
#include "system/system_report.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/context_menu_popup.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/controls/segmented.h"
#include "ui/dialogs/file_dialog.h"
#include "ui/popup_parent.h"
#include "util/file_utils.h"
#include "util/string_utils.h"
#include "wayland/toplevel_surface.h"
#include "wayland/wayland_seat.h"
#include "tokens/menu.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

  constexpr std::int32_t kActionSupportReport = 1;
  constexpr std::int32_t kActionExportConfig = 2;
  constexpr std::int32_t kActionResetPage = 3;
  constexpr std::int32_t kActionToggleSidebar = 4;
  constexpr std::string_view kCalendarDiscoveryOwner = "calendar_discovery";
  constexpr std::string_view kScreenKeyboard = "on_screen_keyboard";

  std::string calendarCredentialError(CalendarService::CredentialOperationResult result) {
    switch (result) {
    case CalendarService::CredentialOperationResult::Unavailable:
      return i18n::tr("settings.calendar-accounts.secret-service-unavailable");
    case CalendarService::CredentialOperationResult::Cancelled:
      return i18n::tr("settings.calendar-accounts.secret-service-cancelled");
    case CalendarService::CredentialOperationResult::DeniedOrLocked:
      return i18n::tr("settings.calendar-accounts.secret-service-locked");
    case CalendarService::CredentialOperationResult::CleanupError:
      return i18n::tr("settings.calendar-accounts.secret-cleanup-error");
    case CalendarService::CredentialOperationResult::FileError:
      return i18n::tr("settings.calendar-accounts.password-file-error");
    case CalendarService::CredentialOperationResult::ConfigError:
      return i18n::tr("settings.calendar-accounts.save-error");
    case CalendarService::CredentialOperationResult::MissingCredential:
    case CalendarService::CredentialOperationResult::BackendError:
      return i18n::tr("settings.calendar-accounts.secret-service-error");
    case CalendarService::CredentialOperationResult::Success:
      return {};
    }
    return i18n::tr("settings.calendar-accounts.secret-service-error");
  }

  PopupParent popupParentFor(ToplevelSurface& surface, OutputId output, std::uint32_t serial) {
    return PopupParent{
        .surface = &surface,
        .output = output,
        .serial = serial,
        .width = surface.width(),
        .height = surface.height(),
    };
  }

  struct PluginSourceDraft {
    PluginSourceKind kind = PluginSourceKind::Git;
    std::string name;
    std::string location;
    bool enabled = true;
    bool editing = false;
    bool nameInvalid = false;
    bool locationInvalid = false;
    std::string error;
  };

  enum class CalendarAccountProvider : std::uint8_t {
    ICloud,
    CustomCalDav,
    Google,
    IcsFileURL,
    Vdir,
    Android,
  };

  struct CalendarAccountDraft {
    bool creating = true;
    CalendarAccountProvider provider = CalendarAccountProvider::ICloud;
    std::string id = "personal_icloud";
    std::string name;
    std::string username;
    std::string password;
    CalendarCredentialSource credentialSource = CalendarCredentialSource::SecretService;
    std::string passwordFile;
    std::string clientCertFile;
    std::string clientKeyFile;
    std::string serverUrl;
    std::string path;
    std::string color;
    std::vector<std::string> calendars;
    std::vector<CalendarSource> discoveredCalendars;
    bool idInvalid = false;
    bool usernameInvalid = false;
    bool passwordInvalid = false;
    bool passwordFileInvalid = false;
    bool clientCertInvalid = false;
    bool clientKeyInvalid = false;
    bool serverUrlInvalid = false;
    bool pathInvalid = false;
    bool credentialOperationInFlight = false;
  };

  bool validCalendarAccountId(std::string_view id) {
    if (id.empty()) {
      return false;
    }
    return std::ranges::all_of(id, [](char ch) {
      return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_';
    });
  }

  bool calendarAccountIdExists(const Config& cfg, std::string_view id) {
    return std::ranges::contains(calendarSettings(cfg).accounts, id, &CalendarConfig::Account::id);
  }

  bool pluginSourceNameExists(const Config& cfg, std::string_view name) {
    return std::ranges::contains(cfg.features.get<PluginsConfig>().sources, name, &PluginSourceConfig::name);
  }

  std::size_t pluginSourceKindIndex(PluginSourceKind kind) { return kind == PluginSourceKind::Path ? 1U : 0U; }

  const CalendarConfig::Account* findCalendarAccount(const Config& cfg, std::string_view id) {
    const std::vector<CalendarConfig::Account>& accounts = calendarSettings(cfg).accounts;
    const auto it = std::ranges::find(accounts, id, &CalendarConfig::Account::id);
    return it != accounts.end() ? &*it : nullptr;
  }

  std::string_view calendarProviderKey(CalendarAccountProvider provider) {
    switch (provider) {
    case CalendarAccountProvider::ICloud:
      return "icloud";
    case CalendarAccountProvider::CustomCalDav:
      return "custom";
    case CalendarAccountProvider::Google:
      return "google";
    case CalendarAccountProvider::IcsFileURL:
      return "ics";
    case CalendarAccountProvider::Vdir:
      return "vdir";
    case CalendarAccountProvider::Android:
      return "android";
    }
    return "icloud";
  }

  std::string calendarProviderTitle(CalendarAccountProvider provider) {
    switch (provider) {
    case CalendarAccountProvider::ICloud:
      return i18n::tr("settings.calendar-accounts.provider.icloud");
    case CalendarAccountProvider::CustomCalDav:
      return i18n::tr("settings.calendar-accounts.provider.custom");
    case CalendarAccountProvider::Google:
      return i18n::tr("settings.calendar-accounts.provider.google");
    case CalendarAccountProvider::IcsFileURL:
      return i18n::tr("settings.calendar-accounts.provider.ics");
    case CalendarAccountProvider::Vdir:
      return i18n::tr("settings.calendar-accounts.provider.vdir");
    case CalendarAccountProvider::Android:
      return i18n::tr("settings.calendar-accounts.provider.android");
    }
    return i18n::tr("settings.calendar-accounts.provider.icloud");
  }

  bool calendarSourceChecked(const CalendarAccountDraft& draft, const CalendarSource& source) {
    return draft.calendars.empty() || std::ranges::contains(draft.calendars, source.id);
  }

  std::string trimInput(Input* input) { return input != nullptr ? StringUtils::trim(input->value()) : std::string{}; }

  std::string sessionActionTitle(const SessionAction& row) {
    return settings::sessionActionDisplayTitle(row);
  }

} // namespace

void SettingsWindow::openActionsMenu() {
  if (m_surface == nullptr || m_actionsMenuButton == nullptr) {
    return;
  }

  std::vector<ContextMenuControlEntry> entries;
  if (static_cast<float>(m_surface->width()) / uiScale() >= settings::metrics::kSidebarBreak) {
    entries.push_back(
        {.id = kActionToggleSidebar,
         .label = i18n::tr(m_sidebarHidden ? "settings.window.show-sidebar" : "settings.window.hide-sidebar"),
         .enabled = true,
         .separator = false,
         .hasSubmenu = false}
    );
  }
  entries.push_back(
      {.id = kActionSupportReport,
       .label = i18n::tr("settings.window.support-report"),
       .enabled = true,
       .separator = false,
       .hasSubmenu = false}
  );
  entries.push_back(
      {.id = kActionExportConfig,
       .label = i18n::tr("settings.window.export-config"),
       .enabled = true,
       .separator = false,
       .hasSubmenu = false}
  );
  entries.push_back(
      {.id = kActionResetPage,
       .label = i18n::tr("settings.window.reset-page"),
       .enabled = !currentPageResetPaths().empty(),
       .separator = false,
       .hasSubmenu = false}
  );
  openMenu(m_actionsMenuButton, std::move(entries), [this](int id) {
    switch (id) {
    case kActionSupportReport:
      saveSupportReport();
      break;
    case kActionExportConfig:
      openConfigExportDialog();
      break;
    case kActionResetPage:
      requestResetPageConfirmation();
      break;
    case kActionToggleSidebar:
      m_sidebarHidden = !m_sidebarHidden;
      requestSceneRebuild();
      break;
    default:
      break;
    }
  });
}

void SettingsWindow::openMenu(
    const Node* anchor, std::vector<ContextMenuControlEntry> entries, std::function<void(int)> chosen
) {
  if (m_wayland == nullptr
      || m_renderContext == nullptr
      || m_surface == nullptr
      || anchor == nullptr
      || m_surface->xdgSurface() == nullptr) {
    return;
  }
  if (m_actionsMenuPopup == nullptr) {
    m_actionsMenuPopup = std::make_unique<ContextMenuPopup>(*m_wayland, *m_renderContext);
  } else if (m_actionsMenuPopup->isOpen()) {
    m_actionsMenuPopup->close();
    return;
  }
  m_actionsMenuPopup->setOnActivate([this, chosen = std::move(chosen)](const ContextMenuControlEntry& entry) {
    // What is chosen may rebuild the page under the menu's button: not under the menu's own callback.
    DeferredCall::callLaterIfAlive(m_aliveGuard, [chosen, id = entry.id] { chosen(id); });
    m_actionsMenuPopup->close();
  });

  float anchorAbsX = 0.0F;
  float anchorAbsY = 0.0F;
  Node::absolutePosition(anchor, anchorAbsX, anchorAbsY);

  const float scale = uiScale();
  wl_output* output = m_wayland->lastPointerOutput();
  if (output == nullptr) {
    output = m_output;
  }

  if (m_config != nullptr) {
    m_actionsMenuPopup->setShadowConfig(shadowSettings(m_config->config()));
  }
  m_actionsMenuPopup->open(
      ContextMenuPopupRequest{
          .entries = std::move(entries),
          .minMenuWidth = 220.0F * scale,
          .maxMenuWidth = Tokens::componentMenuMaxWidth * scale,
          .contentScale = scale,
          .maxVisible = 8,
          .anchor =
              PopupAnchorRect{
                  .x = static_cast<std::int32_t>(anchorAbsX),
                  .y = static_cast<std::int32_t>(anchorAbsY),
                  .width = static_cast<std::int32_t>(anchor->width()),
                  .height = static_cast<std::int32_t>(anchor->height()),
              },
          .parent = PopupParent{.surface = m_surface.get(), .output = m_wayland->outputId(output)},
      }
  );
}

void SettingsWindow::showDeleteAlert(
    std::string title, std::string body, std::string action, std::function<void()> onConfirm
) {
  settings::showSettingsAlert(
      m_modalHost,
      settings::SettingsAlertRequest{
          .title = std::move(title),
          .body = std::move(body),
          .buttons = {{.text = i18n::tr("common.actions.cancel")},
                      {.text = std::move(action), .variant = ButtonVariant::Destructive, .onClick = std::move(onConfirm)}},
          .scale = uiScale(),
      }
  );
}

void SettingsWindow::openConfigExportDialog() {
  if (m_surface == nullptr || m_config == nullptr) {
    return;
  }

  if (m_configExportDialogModal == nullptr) {
    m_configExportDialogModal = std::make_unique<settings::ConfigExportDialogModal>();
    m_configExportDialogModal->initialize(m_modalHost, [this] { dismissOpenSelectDropdown(); });
  }

  m_configExportDialogModal->open(
      settings::ConfigExportDialogRequest{
          .scale = uiScale(),
          .callback = [this](settings::ConfigExportMode mode) { saveConfigExport(mode); },
      }
  );
}

void SettingsWindow::openBarWidgetAddPopup(const std::vector<std::string>& lanePath) {
  if (m_wayland == nullptr
      || m_renderContext == nullptr
      || m_surface == nullptr
      || m_surface->xdgSurface() == nullptr
      || m_config == nullptr) {
    return;
  }

  if (m_searchPickerPopup != nullptr && m_searchPickerPopup->isOpen()) {
    m_searchPickerPopup->close();
  }
  if (m_editorSheetModal != nullptr && m_editorSheetModal->isOpen()) {
    m_editorSheetModal->close();
  }

  if (m_widgetAddPopup == nullptr) {
    m_widgetAddPopup = std::make_unique<settings::WidgetAddPopup>();
    m_widgetAddPopup->initialize(*m_wayland, *m_config, *m_renderContext);
    m_widgetAddPopup->setOnSelect([this](
                                      const std::vector<std::string>& selectedLanePath, const std::string& value,
                                      const std::string& newInstanceType, const std::string& newInstanceId,
                                      const std::vector<std::pair<std::string, std::string>>& initialSettings
                                  ) {
      if (value.empty() || m_config == nullptr) {
        return;
      }

      const Config& activeConfig = m_config->config();
      auto laneItems = settings::shownLane(activeConfig, selectedLanePath);

      m_pendingDeleteWidgetSettingPath.clear();
      m_renamingWidgetName.clear();
      m_editingWidgetName.clear();

      if (!newInstanceType.empty() && !newInstanceId.empty()) {
        laneItems.push_back(newInstanceId);
        std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> overrides = {
            {{"widget", newInstanceId, "type"}, newInstanceType},
        };
        for (const auto& [key, settingValue] : initialSettings) {
          overrides.push_back({{"widget", newInstanceId, key}, settingValue});
        }
        if (newInstanceType == kScreenKeyboard) {
          overrides.push_back({{"widget", newInstanceId, "show"}, std::string("always")});
        }
        overrides.emplace_back(selectedLanePath, laneItems);
        setSettingOverrides(overrides);
        return;
      }

      laneItems.push_back(value);
      // Without a touch screen the keyboard's button hides, but one that the user adds is there to be seen. The bar may
      // have it already, out of sight: then it only comes out.
      if (value == kScreenKeyboard) {
        const std::vector<std::string> show{"widget", value, "show"};
        const auto& widgets = activeConfig.features.get<BarWidgets>().byName;
        const auto widget = widgets.find(value);
        const bool hides = widget == widgets.end() || widget->second.getString("show", "touch") != "always";
        std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> overrides{{show, std::string("always")}};
        if (!hides || !settings::barHas(activeConfig, selectedLanePath, value)) {
          overrides.emplace_back(selectedLanePath, laneItems);
        }
        setSettingOverrides(overrides);
        return;
      }
      setSettingOverride(selectedLanePath, laneItems);
    });
  }

  wl_output* output = m_wayland->lastPointerOutput();
  if (output == nullptr) {
    output = m_output;
  }

  m_widgetAddPopup->open(
      settings::WidgetAddPopupRequest{
          .parent = popupParentFor(*m_surface, m_wayland->outputId(output), m_wayland->lastInputSerial()),
          .lanePath = lanePath,
          .config = m_config->config(),
          .scale = uiScale(),
      }
  );
}

void SettingsWindow::openSearchPickerPopup(settings::SearchPickerOpenRequest request) {
  if (m_wayland == nullptr
      || m_renderContext == nullptr
      || m_surface == nullptr
      || m_surface->xdgSurface() == nullptr
      || m_config == nullptr
      || request.options.empty()) {
    return;
  }

  if (m_searchPickerPopup == nullptr) {
    m_searchPickerPopup = std::make_unique<SearchPickerPopup>();
    m_searchPickerPopup->initialize(*m_wayland, *m_config, *m_renderContext);
  }

  if (m_widgetAddPopup != nullptr && m_widgetAddPopup->isOpen()) {
    m_widgetAddPopup->close();
  }

  m_searchPickerPopup->setOnSelect([this, settingPath = request.settingPath, selectedValue = request.selectedValue,
                                    onSelect = request.onSelect](const std::string& value) {
    if (value == selectedValue) {
      return;
    }
    if (onSelect) {
      onSelect(value);
      return;
    }
    if (value.empty()) {
      clearSettingOverride(settingPath);
      return;
    }
    setSettingOverride(settingPath, value);
  });

  std::vector<SearchPickerOption> pickerOptions;
  pickerOptions.reserve(request.options.size());
  for (const auto& opt : request.options) {
    pickerOptions.push_back(
        SearchPickerOption{
            .value = opt.value,
            .label = opt.label,
            .description = opt.description,
            .enabled = true,
            .icon = {},
            .preview = opt.preview,
        }
    );
  }

  wl_output* output = m_wayland->lastPointerOutput();
  if (output == nullptr) {
    output = m_output;
  }

  PopupParent parent = popupParentFor(*m_surface, m_wayland->outputId(output), m_wayland->lastInputSerial());

  m_searchPickerPopup->open(
      SearchPickerPopupRequest{
          .parent = parent,
          .title = std::move(request.title),
          .options = std::move(pickerOptions),
          .selectedValue = std::move(request.selectedValue),
          .placeholder = std::move(request.placeholder),
          .emptyText = std::move(request.emptyText),
          .scale = uiScale(),
      }
  );
}

void SettingsWindow::openMonitorOverrideCreateDialog(std::optional<std::string> barName) {
  if (m_wayland == nullptr
      || m_renderContext == nullptr
      || m_surface == nullptr
      || m_surface->xdgSurface() == nullptr
      || m_config == nullptr) {
    return;
  }

  if (m_editorSheetModal != nullptr && m_editorSheetModal->isOpen()) {
    m_editorSheetModal->close();
  }
  if (m_widgetAddPopup != nullptr && m_widgetAddPopup->isOpen()) {
    m_widgetAddPopup->close();
  }
  if (m_searchPickerPopup != nullptr && m_searchPickerPopup->isOpen()) {
    m_searchPickerPopup->close();
  }

  const Config& cfg = m_config->config();
  const BarConfig* bar = barName ? settings::findBar(cfg, *barName) : nullptr;
  if (barName && bar == nullptr) {
    return;
  }

  if (m_editorSheetModal == nullptr) {
    m_editorSheetModal = std::make_unique<settings::SettingsSheetModal>();
    m_editorSheetModal->initialize(m_modalHost, [this] { dismissOpenSelectDropdown(); });
  }

  const std::vector<settings::SelectOption> outputs = availableOutputs();

  std::vector<std::string> existingMatches;
  if (bar != nullptr) {
    existingMatches.reserve(bar->monitorOverrides.size());
    for (const auto& monitorOverride : bar->monitorOverrides) {
      existingMatches.push_back(monitorOverride.match);
    }
  } else {
    const DockSettings& dock = dockSettings(cfg);
    existingMatches.reserve(dock.monitorOverrides.size());
    for (const auto& monitorOverride : dock.monitorOverrides) {
      existingMatches.push_back(monitorOverride.match);
    }
  }

  // Transient value of the pending match, shared between the segmented picker, the free-text input,
  // and the create action. Held here (not on SettingsWindow) so it lives and dies with this dialog.
  // Defaults to the first detected output so the common case (pick a connected monitor) is one click;
  // with no detected outputs it stays empty and the "Custom" free-text field takes over.
  auto matchState = std::make_shared<std::string>();
  if (!outputs.empty()) {
    *matchState = outputs.front().value;
  }

  auto populate = [this, outputs, existingMatches, barName, matchState](Flex& body, float scale) {
    // Derive the selected segment and whether the free-text input is shown from the current value.
    // A detected connector match selects its segment and hides the input; anything else (an empty or
    // free-text value) selects the trailing "Custom" segment and shows the input.
    std::size_t selectedOutput = outputs.size();
    for (std::size_t i = 0; i < outputs.size(); ++i) {
      if (outputs[i].value == *matchState) {
        selectedOutput = i;
        break;
      }
    }
    const bool customSelected = outputs.empty() || selectedOutput == outputs.size();

    Input* inputPtr = nullptr;
    auto input = ui::input({
        .out = &inputPtr,
        .value = *matchState,
        .placeholder = i18n::tr("settings.entities.monitor-override.match-placeholder"),
        .fontSize = Style::fontSizeBody * scale,
        .controlHeight = Style::controlHeight * scale,
        .horizontalPadding = Style::spaceSm * scale,
        .width = 280.0F * scale,
        .height = Style::controlHeight * scale,
        .visible = customSelected ? std::nullopt : std::optional<bool>{false},
        .participatesInLayout = customSelected ? std::nullopt : std::optional<bool>{false},
    });
    inputPtr->setOnChange([this, matchState, inputPtr](const std::string& value) {
      *matchState = value;
      inputPtr->setInvalid(false);
      if (m_editorSheetModal != nullptr) {
        m_editorSheetModal->clearStatusMessage();
      }
    });

    auto doCreate = [this, existingMatches, barName, matchState, inputPtr] {
      const std::string match = StringUtils::trim(*matchState);
      if (match.empty()) {
        inputPtr->setInvalid(true);
        return;
      }
      if (std::ranges::contains(existingMatches, match)) {
        inputPtr->setInvalid(true);
        if (m_editorSheetModal != nullptr) {
          m_editorSheetModal->setStatusMessage(i18n::tr("settings.entities.monitor-override.exists"), true);
        }
        return;
      }
      if (barName) {
        createMonitorOverride(*barName, match);
      } else {
        createDockMonitorOverride(match);
      }
      if (m_editorSheetModal != nullptr) {
        m_editorSheetModal->close();
      }
    };
    inputPtr->setOnSubmit([doCreate](const std::string& /*text*/) mutable { doCreate(); });

    if (!outputs.empty()) {
      // Wrapping, fill-width pill row (same idiom as the settings group-jump pills): one pill per
      // detected output plus a trailing "Custom" pill. A fill-width wrapping row breaks onto the next
      // line for many-monitor setups; a single Segmented cannot, since it keeps every segment on one
      // line (its surface background would trail past the last segment when given room to wrap).
      Flex* pickerRow = nullptr;
      body.addChild(
          ui::row({
              .out = &pickerRow,
              .align = FlexAlign::Center,
              .wrap = true,
              .gap = Style::spaceXs * scale,
              .fillWidth = true,
          })
      );

      const auto addPill = [&](std::string text, std::string tooltip, bool selected, std::function<void()> onSelect) {
        pickerRow->addChild(
            ui::button({
                .text = std::move(text),
                .fontSize = Style::fontSizeBody * scale,
                .variant = selected ? ButtonVariant::Primary : ButtonVariant::Default,
                .tooltip = tooltip.empty() ? std::nullopt : std::optional<std::string>{std::move(tooltip)},
                .minHeight = Style::controlHeight * scale,
                .paddingV = Style::spaceXs * scale,
                .paddingH = Style::spaceMd * scale,
                .radius = Style::scaledRadiusMd(scale),
                .onClick = std::move(onSelect),
            })
        );
      };

      for (std::size_t i = 0; i < outputs.size(); ++i) {
        // Connector name only on the pill (e.g. "DP-1"); the fuller "DP-1 (description)" label is the
        // tooltip and would make the pills too wide.
        addPill(
            outputs[i].value, outputs[i].label, !customSelected && i == selectedOutput,
            [this, matchState, value = outputs[i].value] {
              *matchState = value;
              if (m_editorSheetModal != nullptr) {
                m_editorSheetModal->clearStatusMessage();
                m_editorSheetModal->rebuildBody();
              }
            }
        );
      }
      // Trailing "Custom": clear the match so the free-text input takes over. Rebuild re-derives the
      // selection and the input's visibility.
      addPill(i18n::tr("settings.entities.monitor-override.custom"), {}, customSelected, [this, matchState] {
        matchState->clear();
        if (m_editorSheetModal != nullptr) {
          m_editorSheetModal->clearStatusMessage();
          m_editorSheetModal->rebuildBody();
        }
      });
    }

    body.addChild(std::move(input));
    body.addChild(
        ui::row(
            {
                .align = FlexAlign::Center,
                .justify = FlexJustify::End,
                .gap = Style::spaceSm * scale,
            },
            ui::button({
                .text = i18n::tr("common.actions.cancel"),
                .fontSize = Style::fontSizeBody * scale,
                .variant = ButtonVariant::Ghost,
                .minHeight = Style::controlHeight * scale,
                .paddingV = Style::spaceXs * scale,
                .paddingH = Style::spaceMd * scale,
                .radius = Style::scaledRadiusMd(scale),
                .onClick =
                    [this] {
                      if (m_editorSheetModal != nullptr) {
                        m_editorSheetModal->close();
                      }
                    },
            }),
            ui::button({
                .text = i18n::tr("settings.entities.monitor-override.create"),
                .fontSize = Style::fontSizeBody * scale,
                .variant = ButtonVariant::Primary,
                .minHeight = Style::controlHeight * scale,
                .paddingV = Style::spaceXs * scale,
                .paddingH = Style::spaceMd * scale,
                .radius = Style::scaledRadiusMd(scale),
                .onClick = doCreate,
            })
        )
    );
  };

  m_editorSheetModal->open(
      settings::SettingsSheetRequest{
          .sheetTitle = i18n::tr("settings.entities.monitor-override.new-title"),
          .populateSheetBody = std::move(populate),
      }
  );
}

void SettingsWindow::openSessionActionEntryEditor(std::size_t index) {
  if (m_wayland == nullptr
      || m_renderContext == nullptr
      || m_surface == nullptr
      || m_surface->xdgSurface() == nullptr
      || m_config == nullptr) {
    return;
  }

  const Config& cfg = m_config->config();
  if (index >= sessionSettings(cfg).actions.size()) {
    return;
  }

  if (m_widgetAddPopup != nullptr && m_widgetAddPopup->isOpen()) {
    m_widgetAddPopup->close();
  }
  if (m_searchPickerPopup != nullptr && m_searchPickerPopup->isOpen()) {
    m_searchPickerPopup->close();
  }

  if (m_editorSheetModal == nullptr) {
    m_editorSheetModal = std::make_unique<settings::SettingsSheetModal>();
    m_editorSheetModal->initialize(m_modalHost, [this] { dismissOpenSelectDropdown(); });
  }
  const BarConfig* selectedBar = settings::findBar(cfg, m_selectedBarName);
  const BarMonitorOverride* selectedMonitorOverride = nullptr;
  if (selectedBar != nullptr && !m_selectedMonitorOverride.empty()) {
    selectedMonitorOverride = settings::findMonitorOverride(*selectedBar, m_selectedMonitorOverride);
  }

  auto rowState = std::make_shared<SessionAction>(sessionSettings(cfg).actions[index]);

  const auto persist = [this, rowState, index] {
    if (m_config == nullptr) {
      return;
    }
    auto next = sessionSettings(m_config->config()).actions;
    if (index >= next.size()) {
      return;
    }
    next[index] = *rowState;
    if (m_sessionActionsEditState != nullptr && index < m_sessionActionsEditState->size()) {
      (*m_sessionActionsEditState)[index] = *rowState;
    }
    syncSessionActionInlineSummary(index, *rowState);
    setSettingOverride({"shell", "session", "actions"}, overrideRows(next));
    if (m_editorSheetModal != nullptr && m_editorSheetModal->isOpen()) {
      m_editorSheetModal->setSheetTitle(sessionActionTitle(*rowState));
      m_editorSheetModal->requestLayout();
    }
  };

  const auto removeRow = [this, index] {
    if (m_config == nullptr) {
      return;
    }
    auto next = sessionSettings(m_config->config()).actions;
    if (index >= next.size()) {
      return;
    }
    next.erase(next.begin() + static_cast<std::ptrdiff_t>(index));
    setSettingOverride({"shell", "session", "actions"}, overrideRows(next));
    if (m_editorSheetModal != nullptr) {
      m_editorSheetModal->close();
    }
    requestContentRebuild();
  };

  auto ctx = makeContentContext(cfg, selectedBar, selectedMonitorOverride);
  ctx.openSessionActionEntryEditor = {};
  ctx.closeHostedEditor = [this] {
    if (m_editorSheetModal != nullptr) {
      m_editorSheetModal->close();
    }
  };

  const std::string sheetTitle = sessionActionTitle(*rowState);

  m_editorSheetModal->open(
      settings::SettingsSheetRequest{
          .sheetTitle = sheetTitle,
          .removeAction = removeRow,
          .populateSheetBody =
              [ctx, rowState, persist](Flex& body, float scale) mutable {
                ctx.scale = scale;
                settings::buildSessionActionEntryDetailContent(body, ctx, *rowState, persist);
              },
      }
  );
}

void SettingsWindow::openNotificationFilterEntryEditor(std::size_t index) {
  if (m_wayland == nullptr
      || m_renderContext == nullptr
      || m_surface == nullptr
      || m_surface->xdgSurface() == nullptr
      || m_config == nullptr) {
    return;
  }

  if (m_editorSheetModal != nullptr && m_editorSheetModal->isOpen()) {
    m_editorSheetModal->close();
  }

  const Config& cfg = m_config->config();
  if (index >= notificationSettings(cfg).filters.size()) {
    return;
  }

  if (m_widgetAddPopup != nullptr && m_widgetAddPopup->isOpen()) {
    m_widgetAddPopup->close();
  }
  if (m_searchPickerPopup != nullptr && m_searchPickerPopup->isOpen()) {
    m_searchPickerPopup->close();
  }

  if (m_editorSheetModal == nullptr) {
    m_editorSheetModal = std::make_unique<settings::SettingsSheetModal>();
    m_editorSheetModal->initialize(m_modalHost, [this] { dismissOpenSelectDropdown(); });
  }
  const BarConfig* selectedBar = settings::findBar(cfg, m_selectedBarName);
  const BarMonitorOverride* selectedMonitorOverride = nullptr;
  if (selectedBar != nullptr && !m_selectedMonitorOverride.empty()) {
    selectedMonitorOverride = settings::findMonitorOverride(*selectedBar, m_selectedMonitorOverride);
  }

  auto rowState = std::make_shared<NotificationFilter>(notificationSettings(cfg).filters[index]);
  auto rowKey = std::make_shared<std::string>(rowState->name);

  const auto persist = [this, rowState, rowKey, index] {
    if (m_config == nullptr) {
      return;
    }
    auto next = notificationSettings(m_config->config()).filters;
    auto target = std::ranges::find(next, *rowKey, &NotificationFilter::name);
    if (target == next.end() && index < next.size()) {
      target = next.begin() + static_cast<std::ptrdiff_t>(index);
    }
    if (target == next.end()) {
      return;
    }
    const auto targetIndex = static_cast<std::size_t>(std::distance(next.begin(), target));
    next[targetIndex] = *rowState;
    normalizeNotificationFilterNames(next);
    *rowState = next[targetIndex];
    *rowKey = rowState->name;
    setSettingOverride({"notification", "filter"}, overrideRows(next));
    requestContentRebuild();
    if (m_editorSheetModal != nullptr && m_editorSheetModal->isOpen()) {
      m_editorSheetModal->requestLayout();
    }
  };

  const auto removeRow = [this, index] {
    if (m_config == nullptr) {
      return;
    }
    auto next = notificationSettings(m_config->config()).filters;
    if (index >= next.size()) {
      return;
    }
    next.erase(next.begin() + static_cast<std::ptrdiff_t>(index));
    normalizeNotificationFilterNames(next);
    setSettingOverride({"notification", "filter"}, overrideRows(next));
    if (m_editorSheetModal != nullptr) {
      m_editorSheetModal->close();
    }
    requestContentRebuild();
  };

  auto ctx = makeContentContext(cfg, selectedBar, selectedMonitorOverride);
  ctx.openNotificationFilterEntryEditor = {};
  ctx.closeHostedEditor = [this] {
    if (m_editorSheetModal != nullptr) {
      m_editorSheetModal->close();
    }
  };

  m_editorSheetModal->open(
      settings::SettingsSheetRequest{
          .sheetTitle = settings::notification_apps::title(*desktopEntriesSnapshot(), *rowState),
          .removeAction = removeRow,
          .populateSheetBody =
              [ctx, rowState, persist](Flex& body, float scale) mutable {
                ctx.scale = scale;
                settings::buildNotificationFilterEntryDetailContent(body, ctx, *rowState, persist);
              },
      }
  );
}

void SettingsWindow::openNewCalendarAccountEditor() {
  if (m_config == nullptr) {
    return;
  }
  const std::vector<std::string> enabled{"calendar", "enabled"};
  std::function<void()> restore;
  if (!calendarSettings(m_config->config()).enabled) {
    restore = [this, enabled, overridden = m_config->hasOverride(enabled),
               accounts = calendarSettings(m_config->config()).accounts.size()] {
      if (m_config == nullptr || calendarSettings(m_config->config()).accounts.size() > accounts) {
        return;
      }
      if (overridden) {
        setSettingOverride(enabled, false);
      } else {
        clearSettingOverride(enabled);
      }
    };
    setSettingOverride(enabled, true);
  }
  openCalendarAccountEditor(std::nullopt, std::move(restore));
}

void SettingsWindow::openCalendarAccountEditor(
    std::optional<std::string> accountId, std::function<void()> onClosed
) {
  if (m_wayland == nullptr
      || m_renderContext == nullptr
      || m_surface == nullptr
      || m_surface->xdgSurface() == nullptr
      || m_config == nullptr) {
    return;
  }

  if (m_editorSheetModal != nullptr && m_editorSheetModal->isOpen()) {
    m_editorSheetModal->close();
  }
  if (m_widgetAddPopup != nullptr && m_widgetAddPopup->isOpen()) {
    m_widgetAddPopup->close();
  }
  if (m_searchPickerPopup != nullptr && m_searchPickerPopup->isOpen()) {
    m_searchPickerPopup->close();
  }

  const Config& cfg = m_config->config();
  auto draft = std::make_shared<CalendarAccountDraft>();
  if (accountId.has_value()) {
    const CalendarConfig::Account* account = findCalendarAccount(cfg, *accountId);
    if (account == nullptr
        || (account->type != "caldav"
            && account->type != "google"
            && account->type != "ics"
            && !account->here())) {
      return;
    }
    draft->creating = false;
    draft->id = account->id;
    draft->name = account->displayName;
    draft->username = account->username;
    draft->serverUrl = account->serverUrl;
    draft->credentialSource = account->credentialSource;
    draft->passwordFile = account->passwordFile;
    draft->clientCertFile = account->clientCertFile;
    draft->clientKeyFile = account->clientKeyFile;
    draft->color = account->color;
    draft->calendars = account->calendars;
    if (account->type == "google") {
      draft->provider = CalendarAccountProvider::Google;
    } else if (account->type == "ics") {
      draft->provider = CalendarAccountProvider::IcsFileURL;
    } else if (account->here()) {
      draft->provider =
          account->type == "android" ? CalendarAccountProvider::Android : CalendarAccountProvider::Vdir;
      draft->path = account->path;
      const std::string rawDiscovery =
          m_config->stateString(kCalendarDiscoveryOwner, account->id + "_calendars").value_or(std::string{});
      draft->discoveredCalendars = calendar::parseCalendarSources(rawDiscovery);
    } else {
      draft->provider =
          account->provider == "custom" ? CalendarAccountProvider::CustomCalDav : CalendarAccountProvider::ICloud;
      const std::string rawDiscovery =
          m_config->stateString(kCalendarDiscoveryOwner, account->id + "_calendars").value_or(std::string{});
      draft->discoveredCalendars = calendar::parseCalendarSources(rawDiscovery);
    }
  }

  if (m_editorSheetModal == nullptr) {
    m_editorSheetModal = std::make_unique<settings::SettingsSheetModal>();
    m_editorSheetModal->initialize(m_modalHost, [this] { dismissOpenSelectDropdown(); });
  }

  const std::string title = draft->creating ? i18n::tr("settings.calendar-accounts.add-title")
                                            : i18n::tr("settings.calendar-accounts.edit-title");

  std::function<void()> removeAccount;
  if (!draft->creating && m_config->isOverrideOnlyCalendarAccount(draft->id)) {
    removeAccount = [this, draft, accountId = draft->id] {
      if (m_config == nullptr || m_calendarService == nullptr) {
        return;
      }
      if (draft->credentialOperationInFlight) {
        return;
      }
      draft->credentialOperationInFlight = true;
      m_calendarService->deleteAccount(
          accountId, [this, accountId] { return m_config->deleteCalendarAccountOverride(accountId); },
          [this, draft, accountId](CalendarService::CredentialOperationResult result) {
            draft->credentialOperationInFlight = false;
            if (result != CalendarService::CredentialOperationResult::Success) {
              const std::string message = result == CalendarService::CredentialOperationResult::ConfigError
                  ? i18n::tr("settings.calendar-accounts.delete-error")
                  : calendarCredentialError(result);
              markSettingsWriteError(message);
              return;
            }
            (void)m_config->setStateString(kCalendarDiscoveryOwner, accountId + "_calendars", "");
            markSettingsWriteSuccess(true);
            if (m_editorSheetModal != nullptr) {
              m_editorSheetModal->close();
            }
          }
      );
    };
  }

  auto populateSheetBody = [this, draft](Flex& body, float scale) mutable {
    if (m_config != nullptr && offlineMode(m_config->config())) {
      body.addChild(
          settings::makeOfflineModeNotice(scale, i18n::tr("settings.window.offline-mode-notice.calendar-account"))
      );
    }

    auto addField = [scale](Flex& parent, const std::string& label, std::unique_ptr<Node> control) {
      auto field = ui::column({
          .align = FlexAlign::Stretch,
          .gap = Style::spaceXs * scale,
      });
      field->addChild(
          ui::label({
              .text = label,
              .fontSize = Style::fontSizeCaption * scale,
              .fontWeight = FontWeight::Medium,
              .color = colorSpecFromRole(ColorRole::Label2),
          })
      );
      field->addChild(std::move(control));
      parent.addChild(std::move(field));
    };

    std::vector<CalendarAccountProvider> providers;
    std::vector<ui::SegmentedOption> providerOptions;
    std::size_t selectedProvider = 0;
    for (const auto& [provider, glyph] : {
             std::pair{CalendarAccountProvider::ICloud, "brand-apple"},
             std::pair{CalendarAccountProvider::CustomCalDav, "calendar-cog"},
             std::pair{CalendarAccountProvider::Google, "brand-google"},
             std::pair{CalendarAccountProvider::IcsFileURL, "link"},
             std::pair{CalendarAccountProvider::Vdir, "folder"},
             std::pair{CalendarAccountProvider::Android, "brand-android"},
         }) {
      if (provider == CalendarAccountProvider::Android && draft->provider != provider && !AndroidModel::available()) {
        continue;
      }
      if (provider == CalendarAccountProvider::Google && draft->provider != provider && !calendar::kGoogleSignInOffered) {
        continue;
      }
      if (provider == draft->provider) {
        selectedProvider = providers.size();
      }
      providers.push_back(provider);
      providerOptions.push_back({.label = calendarProviderTitle(provider), .glyph = glyph});
    }
    addField(
        body, i18n::tr("settings.calendar-accounts.provider-label"),
        ui::segmented({
            .options = std::move(providerOptions),
            .selectedIndex = selectedProvider,
            .scale = scale,
            .enabled = draft->creating,
            .equalSegmentWidths = true,
            .onChange = [this, draft, providers](std::size_t index) {
              if (index >= providers.size()) {
                return;
              }
              const CalendarAccountProvider provider = providers[index];

              draft->provider = provider;
              if (provider == CalendarAccountProvider::Google || provider == CalendarAccountProvider::Vdir
                  || provider == CalendarAccountProvider::Android) {
                draft->credentialSource = CalendarCredentialSource::SecretService;
                draft->passwordFile.clear();
              }
              if (provider != CalendarAccountProvider::CustomCalDav) {
                draft->clientCertFile.clear();
                draft->clientKeyFile.clear();
                draft->clientCertInvalid = false;
                draft->clientKeyInvalid = false;
              }
              bool isDefaultId = draft->id.empty()
                  || draft->id == "personal_icloud"
                  || draft->id == "home_nextcloud"
                  || draft->id == "personal_google"
                  || draft->id == "subscription"
                  || draft->id == "local_calendar"
                  || draft->id == "android_apps";
              if (provider == CalendarAccountProvider::Google && isDefaultId) {
                draft->id = "personal_google";
              } else if (provider == CalendarAccountProvider::CustomCalDav && isDefaultId) {
                draft->id = "home_nextcloud";
              } else if (provider == CalendarAccountProvider::ICloud && isDefaultId) {
                draft->id = "personal_icloud";
              } else if (provider == CalendarAccountProvider::IcsFileURL && isDefaultId) {
                draft->id = "subscription";
              } else if (provider == CalendarAccountProvider::Vdir && isDefaultId) {
                draft->id = "local_calendar";
              } else if (provider == CalendarAccountProvider::Android && isDefaultId) {
                draft->id = "android_apps";
              }
              if (m_editorSheetModal != nullptr) {
                m_editorSheetModal->rebuildBody();
              }
            },
        })
    );

    Input* idInput = nullptr;
    addField(
        body, i18n::tr("settings.calendar-accounts.id-label"),
        ui::input({
            .out = &idInput,
            .value = draft->id,
            .placeholder = "personal_icloud",
            .invalid = draft->idInvalid,
            .enabled = draft->creating,
            .onChange = [draft](const std::string& value) {
              if (draft->creating) {
                draft->id = value;
              }
              draft->idInvalid = false;
            },
        })
    );

    Input* nameInput = nullptr;
    addField(
        body, i18n::tr("settings.calendar-accounts.name-label"),
        ui::input({
            .out = &nameInput,
            .value = draft->name,
            .placeholder = i18n::tr("settings.calendar-accounts.name-placeholder"),
            .onChange = [draft](const std::string& value) { draft->name = value; },
        })
    );

    Input* usernameInput = nullptr;
    Input* passwordInput = nullptr;
    Input* passwordFileInput = nullptr;
    Input* clientCertInput = nullptr;
    Input* clientKeyInput = nullptr;
    Input* serverInput = nullptr;
    Input* pathInput = nullptr;
    if (draft->provider != CalendarAccountProvider::Google
        && draft->provider != CalendarAccountProvider::IcsFileURL
        && draft->provider != CalendarAccountProvider::Vdir
        && draft->provider != CalendarAccountProvider::Android) {
      addField(
          body, i18n::tr("settings.calendar-accounts.credential-source-label"),
          ui::segmented({
              .options =
                  std::vector<ui::SegmentedOption>{
                      {.label = i18n::tr("settings.calendar-accounts.credential-source-keyring"), .glyph = "key"},
                      {.label = i18n::tr("settings.calendar-accounts.credential-source-file"), .glyph = "file-text"},
                  },
              .selectedIndex = draft->credentialSource == CalendarCredentialSource::File ? 1U : 0U,
              .scale = scale,
              .enabled = draft->creating,
              .equalSegmentWidths = true,
              .onChange = [this, draft](std::size_t index) {
                draft->credentialSource =
                    index == 1 ? CalendarCredentialSource::File : CalendarCredentialSource::SecretService;
                draft->password.clear();
                draft->passwordFile.clear();
                draft->passwordInvalid = false;
                draft->passwordFileInvalid = false;
                if (m_editorSheetModal != nullptr) {
                  m_editorSheetModal->rebuildBody();
                }
              },
          })
      );
      addField(
          body, i18n::tr("settings.calendar-accounts.username-label"),
          ui::input({
              .out = &usernameInput,
              .value = draft->username,
              .placeholder = i18n::tr("settings.calendar-accounts.username-placeholder"),
              .invalid = draft->usernameInvalid,
              .onChange = [draft](const std::string& value) {
                draft->username = value;
                draft->usernameInvalid = false;
              },
          })
      );
      if (draft->credentialSource == CalendarCredentialSource::SecretService) {
        addField(
            body, i18n::tr("settings.calendar-accounts.password-label"),
            ui::input({
                .out = &passwordInput,
                .value = {},
                .placeholder = draft->creating ? i18n::tr("settings.calendar-accounts.password-placeholder")
                                               : i18n::tr("settings.calendar-accounts.password-keep-placeholder"),
                .passwordMode = true,
                .invalid = draft->passwordInvalid,
                .onChange = [draft](const std::string& value) {
                  draft->password = value;
                  draft->passwordInvalid = false;
                },
            })
        );
      } else {
        addField(
            body, i18n::tr("settings.calendar-accounts.password-file-label"),
            ui::input({
                .out = &passwordFileInput,
                .value = draft->passwordFile,
                .placeholder = "/run/agenix/andromeda-caldav",
                .invalid = draft->passwordFileInvalid,
                .enabled = draft->creating,
                .onChange = [draft](const std::string& value) {
                  draft->passwordFile = value;
                  draft->passwordFileInvalid = false;
                },
            })
        );
      }
    }
    if (draft->provider == CalendarAccountProvider::CustomCalDav) {
      addField(
          body, i18n::tr("settings.calendar-accounts.server-url-label"),
          ui::input({
              .out = &serverInput,
              .value = draft->serverUrl,
              .placeholder = "https://cloud.example.com/remote.php/dav/",
              .invalid = draft->serverUrlInvalid,
              .onChange = [draft](const std::string& value) {
                draft->serverUrl = value;
                draft->serverUrlInvalid = false;
              },
          })
      );
      addField(
          body, i18n::tr("settings.calendar-accounts.client-cert-label"),
          ui::input({
              .out = &clientCertInput,
              .value = draft->clientCertFile,
              .placeholder = "/path/to/client.pem",
              .invalid = draft->clientCertInvalid,
              .onChange = [draft](const std::string& value) {
                draft->clientCertFile = value;
                draft->clientCertInvalid = false;
              },
          })
      );
      addField(
          body, i18n::tr("settings.calendar-accounts.client-key-label"),
          ui::input({
              .out = &clientKeyInput,
              .value = draft->clientKeyFile,
              .placeholder = "/path/to/client.key",
              .invalid = draft->clientKeyInvalid,
              .onChange = [draft](const std::string& value) {
                draft->clientKeyFile = value;
                draft->clientKeyInvalid = false;
              },
          })
      );
    }
    if (draft->provider == CalendarAccountProvider::IcsFileURL) {
      addField(
          body, i18n::tr("settings.calendar-accounts.ics-url-label"),
          ui::input({
              .out = &serverInput,
              .value = draft->serverUrl,
              .placeholder = "https://example.com/calendar.ics",
              .invalid = draft->serverUrlInvalid,
              .onChange = [draft](const std::string& value) {
                draft->serverUrl = value;
                draft->serverUrlInvalid = false;
              },
          })
      );
    }
    if (draft->provider == CalendarAccountProvider::Vdir) {
      addField(
          body, i18n::tr("settings.calendar-accounts.vdir-path-label"),
          ui::input({
              .out = &pathInput,
              .value = draft->path,
              .placeholder = "~/.local/share/calendars",
              .invalid = draft->pathInvalid,
              .onChange = [draft](const std::string& value) {
                draft->path = value;
                draft->pathInvalid = false;
              },
          })
      );
    }

    addField(
        body, i18n::tr("settings.calendar-accounts.color-label"),
        settings::makeColorSpecSelect(
            settings::ColorSpecSelectOptions{
                .roles = {},
                .selectedValue = draft->color,
                .allowNone = true,
                .allowCustomColor = true,
                .noneLabel = {},
                .fontSize = Style::fontSizeBody * scale,
                .controlHeight = Style::controlHeight * scale,
                .glyphSize = Style::fontSizeBody * scale,
                .flexGrow = true,
            },
            [draft](const std::string& value) { draft->color = StringUtils::trim(value); },
            [draft] { draft->color.clear(); }
        )
    );

    if (!draft->creating && draft->provider != CalendarAccountProvider::Google && !draft->discoveredCalendars.empty()) {
      auto calendars = ui::column({
          .align = FlexAlign::Stretch,
          .gap = Style::spaceXs * scale,
      });
      calendars->addChild(
          ui::label({
              .text = i18n::tr("settings.calendar-accounts.calendars-label"),
              .fontSize = Style::fontSizeCaption * scale,
              .fontWeight = FontWeight::Medium,
              .color = colorSpecFromRole(ColorRole::Label2),
          })
      );

      auto list = ui::column({
          .align = FlexAlign::Stretch,
          .gap = Style::spaceXs * scale,
          .padding = Style::spaceSm * scale,
          .fill = colorSpecFromRole(ColorRole::SolidThin),
          .radius = Style::scaledRadiusMd(scale),
      });
      for (const CalendarSource& source : draft->discoveredCalendars) {
        const bool checked = calendarSourceChecked(*draft, source);
        auto row = ui::row({
            .align = FlexAlign::Center,
            .gap = Style::spaceSm * scale,
            .fillWidth = true,
        });
        auto info = ui::column({
            .align = FlexAlign::Start,
            .gap = 2.0F * scale,
            .flexGrow = 1.0F,
        });
        info->addChild(
            ui::label({
                .text = source.name.empty() ? source.id : source.name,
                .fontSize = Style::fontSizeBody * scale,
                .fontWeight = FontWeight::Medium,
                .color = colorSpecFromRole(ColorRole::Label1),
                .maxLines = 1,
                .ellipsize = TextEllipsize::End,
            })
        );
        if (!source.name.empty()) {
          info->addChild(
              ui::label({
                  .text = source.id,
                  .fontSize = Style::fontSizeCaption * scale,
                  .color = colorSpecFromRole(ColorRole::Label2),
                  .maxLines = 1,
                  .ellipsize = TextEllipsize::End,
              })
          );
        }
        row->addChild(std::move(info));
        row->addChild(
            ui::toggle({
                .checked = checked,
                .scale = scale,
                .onChange = [this, draft, sourceId = source.id](bool on) {
                  draft->calendars =
                      calendar::setCalendarSourceChecked(draft->discoveredCalendars, draft->calendars, sourceId, on);
                  if (m_editorSheetModal != nullptr) {
                    m_editorSheetModal->rebuildBody();
                  }
                },
            })
        );
        list->addChild(std::move(row));
      }
      calendars->addChild(std::move(list));
      body.addChild(std::move(calendars));
    }

    const auto persistAccount = [this, draft, idInput, nameInput, usernameInput, passwordInput, passwordFileInput,
                                 clientCertInput, clientKeyInput, serverInput,
                                 pathInput](bool closeAfter, bool connectAfter) {
      if (m_config == nullptr) {
        return;
      }
      if (draft->credentialOperationInFlight) {
        return;
      }

      draft->id = draft->creating ? trimInput(idInput) : draft->id;
      draft->name = trimInput(nameInput);
      draft->color = StringUtils::trim(draft->color);
      draft->username = trimInput(usernameInput);
      draft->password = trimInput(passwordInput);
      if (passwordFileInput != nullptr) {
        draft->passwordFile = trimInput(passwordFileInput);
      }
      if (clientCertInput != nullptr) {
        draft->clientCertFile = trimInput(clientCertInput);
      }
      if (clientKeyInput != nullptr) {
        draft->clientKeyFile = trimInput(clientKeyInput);
      }
      draft->serverUrl = trimInput(serverInput);
      if (pathInput != nullptr) {
        draft->path = trimInput(pathInput);
      }

      draft->idInvalid = false;
      draft->usernameInvalid = false;
      draft->passwordInvalid = false;
      draft->passwordFileInvalid = false;
      draft->clientCertInvalid = false;
      draft->clientKeyInvalid = false;
      draft->serverUrlInvalid = false;
      draft->pathInvalid = false;

      if (!validCalendarAccountId(draft->id)) {
        draft->idInvalid = true;
      }
      if (draft->creating && calendarAccountIdExists(m_config->config(), draft->id)) {
        draft->idInvalid = true;
      }

      const bool caldav = draft->provider == CalendarAccountProvider::ICloud
          || draft->provider == CalendarAccountProvider::CustomCalDav;
      const bool ics = draft->provider == CalendarAccountProvider::IcsFileURL;
      const bool vdir = draft->provider == CalendarAccountProvider::Vdir;
      if (caldav && draft->username.empty()) {
        draft->usernameInvalid = true;
      }
      if ((draft->provider == CalendarAccountProvider::CustomCalDav || ics) && draft->serverUrl.empty()) {
        draft->serverUrlInvalid = true;
      }
      if (caldav
          && draft->credentialSource == CalendarCredentialSource::File
          && (draft->passwordFile.empty() || !std::filesystem::path(draft->passwordFile).is_absolute())) {
        draft->passwordFileInvalid = true;
      }
      if (caldav) {
        const auto absolute = [](const std::string& value) { return std::filesystem::path(value).is_absolute(); };
        const bool hasCert = !draft->clientCertFile.empty();
        const bool hasKey = !draft->clientKeyFile.empty();
        // The cert and the key are only usable as a pair, so a lone one marks the missing side invalid.
        draft->clientCertInvalid = hasCert ? !absolute(draft->clientCertFile) : hasKey;
        draft->clientKeyInvalid = hasKey ? !absolute(draft->clientKeyFile) : hasCert;
      }
      if (vdir) {
        const std::filesystem::path checkPath =
            draft->path.empty() ? calendar::defaultVdirPath() : FileUtils::expandUserPath(draft->path);
        std::error_code ec;
        if (!std::filesystem::exists(checkPath, ec) || !std::filesystem::is_directory(checkPath, ec)) {
          draft->pathInvalid = true;
        }
      }
      if (draft->idInvalid
          || draft->usernameInvalid
          || draft->passwordInvalid
          || draft->passwordFileInvalid
          || draft->clientCertInvalid
          || draft->clientKeyInvalid
          || draft->serverUrlInvalid
          || draft->pathInvalid) {
        showTransientStatus(i18n::tr("settings.calendar-accounts.invalid"), true);
        return;
      }

      std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> overrides;
      if (draft->creating) {
        overrides.push_back({{"calendar", "enabled"}, true});
      }
      const std::vector<std::string> base = {"calendar", "account", draft->id};

      std::string type = "caldav";
      if (draft->provider == CalendarAccountProvider::Google)
        type = "google";
      else if (ics)
        type = "ics";
      else if (vdir)
        type = "vdir";
      else if (draft->provider == CalendarAccountProvider::Android)
        type = "android";

      overrides.push_back({{base[0], base[1], base[2], "type"}, type});
      overrides.push_back({{base[0], base[1], base[2], "name"}, draft->name});
      overrides.push_back({{base[0], base[1], base[2], "color"}, draft->color});
      // Manual calendar selection is currently populated by CalDAV discovery; Google uses CalendarList selected.
      overrides.push_back({{base[0], base[1], base[2], "calendars"}, draft->calendars});
      if (caldav) {
        overrides.push_back(
            {{base[0], base[1], base[2], "provider"}, std::string(calendarProviderKey(draft->provider))}
        );
        overrides.push_back({{base[0], base[1], base[2], "username"}, draft->username});
        if (draft->creating) {
          overrides.push_back(
              {{base[0], base[1], base[2], "credential_source"},
               draft->credentialSource == CalendarCredentialSource::File ? std::string("file")
                                                                         : std::string("secret-service")}
          );
          overrides.push_back({{base[0], base[1], base[2], "password_file"}, draft->passwordFile});
        }
        // Plain paths, not secrets, so they stay editable after creation.
        overrides.push_back({{base[0], base[1], base[2], "client_cert_file"}, draft->clientCertFile});
        overrides.push_back({{base[0], base[1], base[2], "client_key_file"}, draft->clientKeyFile});
      }
      if (draft->provider == CalendarAccountProvider::CustomCalDav || ics) {
        overrides.push_back({{base[0], base[1], base[2], "server_url"}, draft->serverUrl});
      }
      if (vdir) {
        overrides.push_back({{base[0], base[1], base[2], "path"}, draft->path});
      }

      // Keys the target provider does not own. They ship in the same commit as the new values: a
      // separate clear would publish an account that is neither the old shape nor the new one.
      std::vector<std::vector<std::string>> staleKeys;
      if (!draft->creating) {
        if (!caldav) {
          staleKeys.push_back({base[0], base[1], base[2], "provider"});
          staleKeys.push_back({base[0], base[1], base[2], "username"});
          staleKeys.push_back({base[0], base[1], base[2], "credential_source"});
          staleKeys.push_back({base[0], base[1], base[2], "password_file"});
          staleKeys.push_back({base[0], base[1], base[2], "client_cert_file"});
          staleKeys.push_back({base[0], base[1], base[2], "client_key_file"});
        }
        if (draft->provider != CalendarAccountProvider::CustomCalDav && !ics) {
          staleKeys.push_back({base[0], base[1], base[2], "server_url"});
        }
        if (!vdir) {
          staleKeys.push_back({base[0], base[1], base[2], "path"});
        }
      }

      std::string connectActivationToken;
      if (connectAfter && m_wayland != nullptr && m_surface != nullptr) {
        connectActivationToken = m_wayland->requestActivationToken(m_surface->wlSurface());
      }

      if (!caldav) {
        if (!m_config->mutateOverrides(overrides, staleKeys, nullptr)) {
          markSettingsWriteError(i18n::tr("settings.calendar-accounts.save-error"));
          return;
        }
        markSettingsWriteSuccess(closeAfter);
        if (connectAfter && m_calendarService != nullptr) {
          DeferredCall::callLaterIfAlive(m_aliveGuard, [this, accountId = draft->id, activationToken = std::move(connectActivationToken)] {
            m_calendarService->connectGoogleAccount(accountId, activationToken);
          });
        }
        if (closeAfter && m_editorSheetModal != nullptr) {
          m_editorSheetModal->close();
        }
        return;
      }

      if (m_calendarService == nullptr) {
        markSettingsWriteError(i18n::tr("settings.calendar-accounts.secret-service-error"));
        return;
      }
      std::string password = std::move(draft->password);
      draft->password.clear();
      if (passwordInput != nullptr) {
        passwordInput->setValue("");
      }
      draft->credentialOperationInFlight = true;
      m_calendarService->saveCalDavAccount(
          draft->id, draft->credentialSource, draft->passwordFile, std::move(password),
          [this, overrides = std::move(overrides), staleKeys = std::move(staleKeys)] mutable {
            return m_config->mutateOverrides(overrides, staleKeys, nullptr);
          },
          [this, draft, closeAfter](CalendarService::CredentialOperationResult result) {
            draft->credentialOperationInFlight = false;
            if (result == CalendarService::CredentialOperationResult::MissingCredential) {
              draft->passwordInvalid = true;
              showTransientStatus(i18n::tr("settings.calendar-accounts.invalid"), true);
              if (m_editorSheetModal != nullptr) {
                m_editorSheetModal->rebuildBody();
              }
              return;
            }
            if (result != CalendarService::CredentialOperationResult::Success) {
              markSettingsWriteError(calendarCredentialError(result));
              return;
            }
            m_calendarService->requestRefresh();
            markSettingsWriteSuccess(closeAfter);
            if (closeAfter && m_editorSheetModal != nullptr) {
              m_editorSheetModal->close();
            }
          }
      );
    };

    auto actions = ui::row({
        .align = FlexAlign::Center,
        .justify = FlexJustify::End,
        .gap = Style::spaceSm * scale,
    });
    actions->addChild(
        ui::button({
            .text = i18n::tr("common.actions.cancel"),
            .variant = ButtonVariant::Secondary,
            .minHeight = Style::controlHeight * scale,
            .paddingH = Style::spaceMd * scale,
            .radius = Style::scaledRadiusMd(scale),
            .onClick = [this] {
              if (m_editorSheetModal != nullptr) {
                m_editorSheetModal->close();
              }
            },
        })
    );
    const bool connect = calendar::kGoogleSignInOffered && draft->provider == CalendarAccountProvider::Google;
    if (!draft->creating && connect) {
      actions->addChild(
          ui::button({
              .text = i18n::tr("settings.calendar-accounts.save"),
              .glyph = "device-floppy",
              .variant = ButtonVariant::Secondary,
              .minHeight = Style::controlHeight * scale,
              .paddingH = Style::spaceMd * scale,
              .radius = Style::scaledRadiusMd(scale),
              .onClick = [persistAccount] { persistAccount(true, false); },
          })
      );
    }
    actions->addChild(
        ui::button({
            .text = connect ? i18n::tr("settings.calendar-accounts.save-connect")
                            : i18n::tr("settings.calendar-accounts.save"),
            .glyph = connect ? "brand-google" : "device-floppy",
            .variant = ButtonVariant::Primary,
            .minHeight = Style::controlHeight * scale,
            .paddingH = Style::spaceMd * scale,
            .radius = Style::scaledRadiusMd(scale),
            .onClick = [persistAccount, connect] { persistAccount(true, connect); },
        })
    );
    body.addChild(std::move(actions));
  };

  m_editorSheetModal->open(
      settings::SettingsSheetRequest{
          .sheetTitle = title,
          .removeAction = removeAccount,
          .populateSheetBody = std::move(populateSheetBody),
          .onClosed = std::move(onClosed),
      }
  );
}

void SettingsWindow::openBarWidgetEditorSheet(
    std::string title, std::function<void(Flex&)> populate, std::function<void()> removeAction
) {
  if (m_wayland == nullptr
      || m_renderContext == nullptr
      || m_surface == nullptr
      || m_surface->xdgSurface() == nullptr
      || m_config == nullptr) {
    return;
  }

  if (m_editorSheetModal != nullptr && m_editorSheetModal->isOpen()) {
    m_editorSheetModal->close();
  }
  if (m_widgetAddPopup != nullptr && m_widgetAddPopup->isOpen()) {
    m_widgetAddPopup->close();
  }
  if (m_searchPickerPopup != nullptr && m_searchPickerPopup->isOpen()) {
    m_searchPickerPopup->close();
  }

  if (m_editorSheetModal == nullptr) {
    m_editorSheetModal = std::make_unique<settings::SettingsSheetModal>();
    m_editorSheetModal->initialize(m_modalHost, [this] { dismissOpenSelectDropdown(); });
  }

  const Config& cfg = m_config->config();
  const BarConfig* selectedBar = settings::findBar(cfg, m_selectedBarName);
  const BarMonitorOverride* selectedMonitorOverride = nullptr;
  if (selectedBar != nullptr && !m_selectedMonitorOverride.empty()) {
    selectedMonitorOverride = settings::findMonitorOverride(*selectedBar, m_selectedMonitorOverride);
  }

  auto sctx = makeContentContext(cfg, selectedBar, selectedMonitorOverride);
  // In the sheet, "rebuild" means re-run the body in place; "close" tears the sheet down.
  sctx.requestRebuild = [this] {
    if (m_editorSheetModal != nullptr) {
      m_editorSheetModal->rebuildBody();
    }
  };
  sctx.closeHostedEditor = [this] { DeferredCall::callLaterIfAlive(m_aliveGuard, [this] { closeWidgetInspectorPopup(); }); };
  // A rename changes the edited widget's id: apply it, then retitle and rebuild the sheet.
  sctx.renameWidgetInstance =
      [this](
          std::string oldName, std::string newName,
          std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> referenceOverrides
      ) {
        std::string updatedTitle = newName;
        renameWidgetInstance(std::move(oldName), std::move(newName), std::move(referenceOverrides));
        if (m_config != nullptr) {
          const std::string display = settings::widgetReferenceInfo(m_config->config(), updatedTitle).title;
          if (!display.empty()) {
            updatedTitle = display;
          }
        }
        if (m_editorSheetModal != nullptr) {
          m_editorSheetModal->setSheetTitle(updatedTitle);
          m_editorSheetModal->rebuildBody();
        }
      };

  m_editorSheetModal->open(
      settings::SettingsSheetRequest{
          .sheetTitle = std::move(title),
          .removeAction = std::move(removeAction),
          // The factory the bodies build with holds the scale of its context.
          .populateSheetBody = [this, sctx, populate = std::move(populate)](Flex& body, float scale) mutable {
            sctx.scale = scale;
            m_editorSheetFactory = std::make_unique<settings::SettingsControlFactory>(sctx);
            populate(body);
          },
      }
  );
}

void SettingsWindow::openWidgetInspectorEditor(std::vector<std::string> laneListPath, std::string widgetName) {
  DeferredCall::callLaterIfAlive(m_aliveGuard, [this, laneListPath = std::move(laneListPath), widgetName = std::move(widgetName)] mutable {
    m_editingWidgetName = widgetName;
    m_editingCapsuleGroupId.clear();
    m_renamingWidgetName.clear();
    m_pendingDeleteWidgetSettingPath.clear();
    m_editorSheetListPath = std::move(laneListPath);
    std::string title = widgetName;
    if (m_config != nullptr) {
      const std::string display = settings::widgetReferenceInfo(m_config->config(), widgetName).title;
      if (!display.empty()) {
        title = display;
      }
    }
    openBarWidgetEditorSheet(std::move(title), [this](Flex& body) {
      if (m_editorSheetFactory == nullptr) {
        return;
      }
      auto ctx = settings::makeBarWidgetEditorContext(*m_editorSheetFactory);
      settings::buildWidgetInspectorBody(body, m_editorSheetListPath, ctx);
    });
  });
}

void SettingsWindow::openCapsuleGroupEditor(std::vector<std::string> laneListPath, std::string groupId) {
  DeferredCall::callLaterIfAlive(m_aliveGuard, [this, laneListPath = std::move(laneListPath), groupId = std::move(groupId)] mutable {
    m_editingCapsuleGroupId = std::move(groupId);
    m_editingWidgetName.clear();
    m_renamingWidgetName.clear();
    m_pendingDeleteWidgetSettingPath.clear();
    m_editorSheetListPath = std::move(laneListPath);
    openBarWidgetEditorSheet(i18n::tr("settings.entities.widget.group.title"), [this](Flex& body) {
      if (m_editorSheetFactory == nullptr) {
        return;
      }
      auto ctx = settings::makeBarWidgetEditorContext(*m_editorSheetFactory);
      settings::buildCapsuleGroupBody(body, m_editorSheetListPath, ctx);
    });
  });
}

void SettingsWindow::openPluginSourceCreateEditor(std::optional<PluginSourceConfig> existing) {
  DeferredCall::callLaterIfAlive(m_aliveGuard, [this, existing = std::move(existing)] {
    if (m_config == nullptr || m_pluginManager == nullptr) {
      return;
    }

    auto draft = std::make_shared<PluginSourceDraft>();
    if (existing.has_value()) {
      draft->kind = existing->kind;
      draft->name = existing->name;
      draft->location = existing->location;
      draft->enabled = existing->enabled;
      draft->editing = true;
    }
    const bool nameLocked = draft->editing;
    const bool fieldsLocked = draft->editing && isDefaultPluginSourceName(draft->name);
    const std::string title = draft->editing ? i18n::tr("settings.plugins.sources.edit-title")
                                             : i18n::tr("settings.plugins.sources.add-title");

    std::function<void()> removeAction;
    if (draft->editing && !isDefaultPluginSourceName(draft->name)) {
      removeAction = [this, name = draft->name] {
        if (m_pluginManager == nullptr) {
          return;
        }
        m_pluginManager->removeSource(name);
        markPluginListDirty();
        markSettingsWriteSuccess(false);
        DeferredCall::callLaterIfAlive(m_aliveGuard, [this] {
          if (m_editorSheetModal != nullptr) {
            m_editorSheetModal->close();
          }
          requestSceneRebuild();
        });
      };
    }

    openBarWidgetEditorSheet(
        title,
        [this, draft, nameLocked, fieldsLocked](Flex& body) {
          const float scale = uiScale();
          auto addField = [scale](Flex& parent, const std::string& label, std::unique_ptr<Node> control) {
            auto field = ui::column({
                .align = FlexAlign::Stretch,
                .gap = Style::spaceXs * scale,
            });
            field->addChild(
                ui::label({
                    .text = label,
                    .fontSize = Style::fontSizeCaption * scale,
                    .fontWeight = FontWeight::Medium,
                    .color = colorSpecFromRole(ColorRole::Label2),
                })
            );
            field->addChild(std::move(control));
            parent.addChild(std::move(field));
          };

          if (!draft->error.empty()) {
            body.addChild(
                ui::label({
                    .text = draft->error,
                    .fontSize = Style::fontSizeCaption * scale,
                    .fontWeight = FontWeight::Medium,
                    .color = colorSpecFromRole(ColorRole::DangerText),
                })
            );
          }

          addField(
              body, i18n::tr("settings.plugins.sources.kind-label"),
              ui::segmented({
                  .options =
                      std::vector<ui::SegmentedOption>{
                          {.label = i18n::tr("settings.plugins.sources.kind.git"), .glyph = "brand-git"},
                          {.label = i18n::tr("settings.plugins.sources.kind.path"), .glyph = "folder"},
                      },
                  .selectedIndex = pluginSourceKindIndex(draft->kind),
                  .scale = scale,
                  .enabled = !fieldsLocked,
                  .equalSegmentWidths = true,
                  .onChange =
                      [this, draft](std::size_t index) {
                        draft->kind = index == 1 ? PluginSourceKind::Path : PluginSourceKind::Git;
                        draft->error.clear();
                        if (m_editorSheetModal != nullptr) {
                          m_editorSheetModal->rebuildBody();
                        }
                      },
                  .configure =
                      [](Segmented& seg) {
                        if (seg.focusArea() != nullptr) {
                          // Stable key so rebuildBody can restore Left/Right focus after kind changes.
                          seg.focusArea()->setTabFocusKey("plugin-source-kind");
                        }
                      },
              })
          );

          Input* nameInput = nullptr;
          addField(
              body, i18n::tr("settings.plugins.sources.name-label"),
              ui::input({
                  .out = &nameInput,
                  .value = draft->name,
                  .placeholder = i18n::tr("settings.plugins.sources.name-placeholder"),
                  .invalid = draft->nameInvalid,
                  .enabled = !nameLocked,
                  .onChange = [draft](const std::string& value) {
                    draft->name = value;
                    draft->nameInvalid = false;
                    draft->error.clear();
                  },
              })
          );

          Input* locationInput = nullptr;
          addField(
              body, i18n::tr("settings.plugins.sources.location-label"),
              ui::input({
                  .out = &locationInput,
                  .value = draft->location,
                  .placeholder = draft->kind == PluginSourceKind::Git
                      ? i18n::tr("settings.plugins.sources.location-placeholder-git")
                      : i18n::tr("settings.plugins.sources.location-placeholder-path"),
                  .invalid = draft->locationInvalid,
                  .enabled = !fieldsLocked,
                  .onChange = [draft](const std::string& value) {
                    draft->location = value;
                    draft->locationInvalid = false;
                    draft->error.clear();
                  },
              })
          );

          auto actions = ui::row({
              .align = FlexAlign::Center,
              .justify = FlexJustify::End,
              .gap = Style::spaceSm * scale,
              .fillWidth = true,
          });
          actions->addChild(
              ui::button({
                  .text = i18n::tr("common.actions.cancel"),
                  .fontSize = Style::fontSizeCaption * scale,
                  .variant = ButtonVariant::Default,
                  .onClick = [this] {
                    if (m_editorSheetModal != nullptr) {
                      m_editorSheetModal->close();
                    }
                  },
              })
          );
          actions->addChild(
              ui::button({
                  .text = draft->editing ? i18n::tr("settings.plugins.sources.save")
                                         : i18n::tr("settings.plugins.sources.add"),
                  .glyph = draft->editing ? "device-floppy" : "add",
                  .fontSize = Style::fontSizeCaption * scale,
                  .glyphSize = Style::fontSizeBody * scale,
                  .variant = ButtonVariant::Primary,
                  .onClick = [this, draft, nameInput, locationInput] {
                    if (m_config == nullptr || m_pluginManager == nullptr) {
                      return;
                    }
                    draft->name = StringUtils::trim(nameInput != nullptr ? nameInput->value() : draft->name);
                    draft->location =
                        StringUtils::trim(locationInput != nullptr ? locationInput->value() : draft->location);
                    draft->nameInvalid = false;
                    draft->locationInvalid = false;
                    draft->error.clear();

                    if (!isValidPluginSourceName(draft->name)) {
                      draft->nameInvalid = true;
                      draft->error = i18n::tr("settings.plugins.sources.errors.invalid-name");
                    } else if (!draft->editing && pluginSourceNameExists(m_config->config(), draft->name)) {
                      draft->nameInvalid = true;
                      draft->error = i18n::tr("settings.plugins.sources.errors.duplicate-name");
                    } else if (draft->location.empty()) {
                      draft->locationInvalid = true;
                      draft->error = i18n::tr("settings.plugins.sources.errors.location-required");
                    }

                    if (!draft->error.empty()) {
                      if (m_editorSheetModal != nullptr) {
                        m_editorSheetModal->rebuildBody();
                      }
                      return;
                    }

                    m_pluginManager->addSource(
                        PluginSourceConfig{
                            .kind = draft->kind,
                            .name = draft->name,
                            .location = draft->location,
                            .enabled = draft->enabled,
                        }
                    );
                    markPluginListDirty();
                    markSettingsWriteSuccess(false);
                    DeferredCall::callLaterIfAlive(m_aliveGuard, [this] {
                      if (m_editorSheetModal != nullptr) {
                        m_editorSheetModal->close();
                      }
                      requestSceneRebuild();
                    });
                  },
              })
          );
          body.addChild(std::move(actions));
        },
        std::move(removeAction)
    );
  });
}

bool SettingsWindow::askPluginPermissions(const scripting::PluginManifest& manifest) {
  if (!isOpen() || m_pluginManager == nullptr) {
    return false;
  }
  const auto& p = manifest.permissions;
  std::vector<std::string> wants;
  const auto add = [&wants](bool on, const char* key) {
    if (on) {
      wants.push_back(i18n::tr(key));
    }
  };
  add(p.network, "settings.plugins.perm-network");
  add(p.process, "settings.plugins.perm-process");
  add(p.clipboardRead, "settings.plugins.perm-clipboard");
  add(p.environment, "settings.plugins.perm-environment");
  add(p.calendar, "settings.plugins.perm-calendar");
  if (!p.filesRead.empty()) {
    wants.push_back(i18n::tr("settings.plugins.perm-files-read") + " (" + StringUtils::join(p.filesRead, ", ") + ")");
  }
  if (!p.filesWrite.empty()) {
    wants.push_back(i18n::tr("settings.plugins.perm-files-write") + " (" + StringUtils::join(p.filesWrite, ", ") + ")");
  }
  const bool runs = scripting::PluginRegistry::instance().findManifest(manifest.id) != nullptr;
  std::string body = i18n::tr("settings.plugins.allow-body", "permissions", StringUtils::join(wants, ", "));
  if (p.process) {
    body += " " + i18n::tr("settings.plugins.allow-body-process");
  }
  settings::showSettingsAlert(
      m_modalHost,
      settings::SettingsAlertRequest{
          .title = i18n::tr(
              runs ? "settings.plugins.allow-title-update" : "settings.plugins.allow-title", "name", manifest.name
          ),
          .body = std::move(body),
          .buttons = {
              {.text = i18n::tr("common.actions.cancel")},
              {.text = i18n::tr("settings.plugins.allow"),
               .onClick =
                   [this, id = manifest.id, permissions = manifest.permissions] {
                     if (m_pluginManager != nullptr) {
                       m_pluginManager->allow(id, permissions);
                       markPluginListDirty();
                       requestSceneRebuild();
                     }
                   }},
          },
          .scale = uiScale(),
      }
  );
  return true;
}

void SettingsWindow::openPluginSettingsEditor(std::string pluginId) {
  DeferredCall::callLaterIfAlive(m_aliveGuard, [this, pluginId = std::move(pluginId)] mutable {
    if (m_config == nullptr) {
      return;
    }
    const auto* manifest = scripting::PluginRegistry::instance().findManifest(pluginId);
    const auto status = std::ranges::find(m_pluginList, pluginId, &scripting::PluginStatus::id);
    if (manifest == nullptr && status == m_pluginList.end()) {
      return;
    }

    m_editingWidgetName.clear();
    m_editingCapsuleGroupId.clear();
    m_renamingWidgetName.clear();
    m_pendingDeleteWidgetSettingPath.clear();
    m_editorSheetListPath.clear();

    const std::string name = manifest != nullptr && !manifest->name.empty() ? manifest->name
        : status != m_pluginList.end()                                      ? status->name
                                                                            : pluginId;
    const std::string source = status != m_pluginList.end() ? status->source : std::string{};
    // Plugins of a folder source (and local ones) live in the user's own folder: Settings does not delete them.
    const bool removable = !source.empty()
        && source != "local"
        && !std::ranges::any_of(
            m_config->config().features.get<PluginsConfig>().sources,
            [&](const PluginSourceConfig& s) { return s.name == source && s.kind == PluginSourceKind::Path; }
        );
    std::function<void()> removeAction;
    if (removable) {
      removeAction = [this, pluginId, name] {
        settings::showSettingsAlert(
            m_modalHost,
            settings::SettingsAlertRequest{
                .title = i18n::tr("settings.plugins.plugins.delete-confirm-title", "name", name),
                .body = i18n::tr("settings.plugins.plugins.delete-confirm-desc"),
                .buttons = {
                    {.text = i18n::tr("common.actions.cancel")},
                    {.text = i18n::tr("settings.plugins.plugins.delete"),
                     .variant = ButtonVariant::Destructive,
                     .onClick =
                         [this, pluginId] {
                           if (m_editorSheetModal != nullptr) {
                             m_editorSheetModal->close();
                           }
                           if (m_pluginManager != nullptr) {
                             m_pluginManager->remove(pluginId);
                             markPluginListDirty();
                             requestSceneRebuild();
                           }
                         }},
                },
                .scale = uiScale(),
            }
        );
      };
    }

    openBarWidgetEditorSheet(
        name,
        [this, pluginId, source](Flex& body) {
          using namespace settings::page_rows;
          if (m_config == nullptr) {
            return;
          }
          const float scale = uiScale();
          const auto* current = scripting::PluginRegistry::instance().findManifest(pluginId);
          const auto listed = std::ranges::find(m_pluginList, pluginId, &scripting::PluginStatus::id);

          Flex* about = settings::addSettingsGroupCard(body, i18n::tr("settings.plugins.page-about"), scale);
          const std::string version = current != nullptr ? current->version
              : listed != m_pluginList.end()             ? listed->version
                                                         : std::string{};
          addInfoRow(*about, "", i18n::tr("settings.plugins.page-version"), version, scale);
          addInfoRow(*about, "", i18n::tr("settings.plugins.page-source"), source.empty() ? std::string("local") : source,
                     scale);
          if (current != nullptr && !current->author.empty()) {
            addInfoRow(*about, "", i18n::tr("settings.plugins.page-author"), current->author, scale);
          }
          settings::addSettingsRowSeparators(*about, scale);
          if (current != nullptr && !current->description.empty()) {
            addFootnote(*about, current->description, scale);
          }

          Flex* permissions = settings::addSettingsGroupCard(body, i18n::tr("settings.plugins.page-permissions"), scale);
          if (current == nullptr || current->permissions.empty()) {
            addInfoRow(*permissions, "", i18n::tr("settings.plugins.page-no-permissions"), {}, scale);
          } else {
            const auto& p = current->permissions;
            const std::pair<bool, std::pair<const char*, const char*>> flags[] = {
                {p.network, {"world", "settings.plugins.perm-network"}},
                {p.process, {"terminal-2", "settings.plugins.perm-process"}},
                {p.clipboardRead, {"clipboard", "settings.plugins.perm-clipboard"}},
                {p.environment, {"variable", "settings.plugins.perm-environment"}},
                {p.calendar, {"calendar", "settings.plugins.perm-calendar"}},
            };
            for (const auto& [on, meta] : flags) {
              if (on) {
                addInfoRow(*permissions, meta.first, i18n::tr(meta.second), {}, scale);
              }
            }
            if (!p.filesRead.empty()) {
              addInfoRow(*permissions, "folder", i18n::tr("settings.plugins.perm-files-read"),
                         StringUtils::join(p.filesRead, ", "), scale);
            }
            if (!p.filesWrite.empty()) {
              addInfoRow(*permissions, "folder", i18n::tr("settings.plugins.perm-files-write"),
                         StringUtils::join(p.filesWrite, ", "), scale);
            }
          }
          settings::addSettingsRowSeparators(*permissions, scale);
          addFootnote(*permissions, i18n::tr("settings.plugins.page-permissions-footnote"), scale);

          if (current != nullptr && settings::pluginHasSettings(*current) && m_editorSheetFactory != nullptr) {
            settings::buildPluginSettingsEditor(
                body, m_config->config(), *m_editorSheetFactory, pluginId, *current, true, scale
            );
          }
        },
        std::move(removeAction)
    );
    if (manifest != nullptr && !scripting::PluginGrants::instance().allows(pluginId, manifest->permissions)) {
      (void)askPluginPermissions(*manifest); // an update or an imported setup asks for more than was allowed
    }
  });
}

void SettingsWindow::openPluginStore() {
  if (m_config == nullptr || m_pluginManager == nullptr) {
    return;
  }
  // Refresh the browsable catalog off the UI thread (throttled) and read it there too:
  // discoverCatalog clones on first browse and lazy-fetches catalog blobs from the
  // blobless clone, both network-bound. Only the sheet build runs on the main thread.
  auto* manager = m_pluginManager;
  PluginsConfig pluginsSnapshot = m_config->config().features.get<PluginsConfig>();
  struct StoreData {
    std::vector<settings::StoreCatalogEntry> catalog;
    std::unordered_map<std::string, std::string> owners;
  };
  // Throttle bookkeeping happens here on the main thread; the git fetch and catalog reads run on the worker.
  auto fetchSources = manager->claimStaleCatalogFetches(pluginsSnapshot);
  const LatestRequest::Ticket ticket = m_pluginStoreRequest.begin();
  SharedWorker::instance().post<StoreData>(
      std::weak_ptr<void>(m_aliveGuard),
      [fetchSources = std::move(fetchSources), pluginsSnapshot = std::move(pluginsSnapshot)] {
        scripting::PluginManager::fetchCatalogSources(fetchSources);

        const auto activePlugins = scripting::PluginManager::list(pluginsSnapshot, scripting::CatalogAccess::Network);
    std::unordered_map<std::string, std::string> owners;
      for (const auto& plugin : activePlugins) {
        owners.emplace(plugin.id, plugin.source);
      }
      std::vector<settings::StoreCatalogEntry> catalog;
      for (const auto& source : pluginsSnapshot.sources) {
        if (!source.enabled) {
          continue;
        }
        auto result = scripting::discoverCatalog(source, scripting::CatalogAccess::Network);
        if (!result.ok) {
          continue;
        }
        for (auto& entry : result.entries) {
          const auto owner = owners.find(entry.id);
          if (owner == owners.end() || owner->second != source.name) {
            continue;
          }
          catalog.push_back(
              settings::StoreCatalogEntry{
                  .entry = std::move(entry),
                  .source = source.name,
                  .sourceConfig = source,
              }
          );
        }
      }
        return StoreData{.catalog = std::move(catalog), .owners = std::move(owners)};
      },
      [this, ticket](StoreData data) mutable {
        if (!m_pluginStoreRequest.current(ticket)) {
          return;
        }
        auto catalog = std::move(data.catalog);
        auto owners = std::move(data.owners);
      if (m_wayland == nullptr
          || m_renderContext == nullptr
          || m_surface == nullptr
          || m_surface->xdgSurface() == nullptr
          || m_config == nullptr
          || m_pluginManager == nullptr) {
        return;
      }

      if (m_editorSheetModal != nullptr && m_editorSheetModal->isOpen()) {
        m_editorSheetModal->close();
      }

      const float scale = uiScale();
      auto catalogOwners = std::make_shared<std::unordered_map<std::string, std::string>>(std::move(owners));

      auto catalogLookup = std::make_shared<std::unordered_map<std::string, settings::StoreCatalogEntry>>();
      for (const auto& entry : catalog) {
        catalogLookup->emplace(entry.entry.id, entry);
      }

      auto storeContent = std::make_shared<settings::PluginStoreContent>(
          std::move(catalog), m_config,
          settings::PluginStoreCallbacks{
              .setEnabled =
                  [this, catalogLookup](std::string id, bool enable) {
                    if (m_pluginManager == nullptr) {
                      return;
                    }
                    if (enable) {
                      (void)m_pluginManager->enable(id);
                      m_pluginListRefresh.advance();
                      m_pluginListDirty = false;
                      auto existing = std::ranges::find_if(m_pluginList, [&](const auto& p) { return p.id == id; });
                      if (existing != m_pluginList.end()) {
                        existing->enabled = true;
                      } else {
                        scripting::PluginStatus placeholder{.id = id, .name = id, .enabled = true};
                        if (auto it = catalogLookup->find(id); it != catalogLookup->end()) {
                          placeholder.name = it->second.entry.name;
                          placeholder.version = it->second.entry.version;
                          placeholder.icon = it->second.entry.icon;
                          placeholder.description = it->second.entry.description;
                          placeholder.source = it->second.source;
                        }
                        m_pluginList.push_back(std::move(placeholder));
                      }
                    } else {
                      m_pluginManager->disable(id);
                      m_pluginListDirty = true;
                    }
                    // Keep the store open, rebuild the sheet body so Add swaps to the install spinner.
                    requestContentRebuild(
                        /*refreshRegistry=*/false, /*refreshFilterRow=*/false, /*rebuildEditorSheet=*/true
                    );
                  },
              .isEnabling = [this](
                                const std::string& id
                            ) { return m_pluginManager != nullptr && m_pluginManager->isEnabling(id); },
              .isInstalled = [this](
                                 const std::string& id
                             ) { return m_pluginManager != nullptr && m_pluginManager->isMaterialized(id); },
              .ownsPlugin =
                  [this](const std::string& id, const std::string& source) {
                    const auto plugin = std::ranges::find(m_pluginList, id, &scripting::PluginStatus::id);
                    return plugin == m_pluginList.end() || plugin->source == source;
                  },
              .scale = scale,
          },
          &m_pluginFileCache, &m_pluginStoreScrollState
      );

      m_pluginFileCache.setOnReady([storeContent](
                                       const std::string& pluginId, const std::string& filename, const std::string& path
                                   ) { storeContent->onFileReady(pluginId, filename, path); });

      if (m_editorSheetModal == nullptr) {
        m_editorSheetModal = std::make_unique<settings::SettingsSheetModal>();
        m_editorSheetModal->initialize(m_modalHost, [this] { dismissOpenSelectDropdown(); });
      }

      storeContent->setOnRebuildNeeded([this] {
        if (m_pluginStoreSheetOpen && m_editorSheetModal != nullptr) {
          m_editorSheetModal->rebuildBody();
        }
      });

      m_editorSheetModal->open(
          settings::SettingsSheetRequest{
              .sheetTitle = i18n::tr("settings.plugins.store.title"),
              .removeAction = nullptr,
              .createLeadingAction = [storeContent](float scale) -> std::unique_ptr<Node> {
                if (!storeContent->isDetailView()) {
                  return nullptr;
                }
                return ui::button({
                    .glyph = Style::rtl() ? "chevron-right" : "chevron-left",
                    .glyphSize = Style::fontSizeBody * scale,
                    .variant = ButtonVariant::Ghost,
                    .tooltip = i18n::tr("settings.plugins.store.back-to-catalog"),
                    .minWidth = Style::controlHeight * scale,
                    .minHeight = Style::controlHeight * scale,
                    .padding = Style::spaceXs * scale,
                    .radius = Style::scaledRadiusMd(scale),
                    .onClick = [storeContent] { storeContent->closeDetail(); },
                });
              },
              .createHeaderAction = [this, storeContent](float scale) -> std::unique_ptr<Node> {
                const auto pageUrl = storeContent->detailPageUrl();
                const auto sourceUrl = storeContent->detailSourceUrl();
                if (!pageUrl.has_value() && !sourceUrl.has_value()) {
                  return nullptr;
                }
                auto actions = ui::row({.align = FlexAlign::Center, .gap = Style::spaceXs * scale});
                if (pageUrl.has_value()) {
                  actions->addChild(
                      ui::button({
                          .glyph = "external-link",
                          .glyphSize = Style::fontSizeBody * scale,
                          .variant = ButtonVariant::Ghost,
                          .tooltip = i18n::tr("settings.plugins.store.open-page"),
                          .minWidth = Style::controlHeight * scale,
                          .minHeight = Style::controlHeight * scale,
                          .padding = Style::spaceXs * scale,
                          .radius = Style::scaledRadiusMd(scale),
                          .onClick = [this, url = *pageUrl] { openBrowserUrl(url); },
                      })
                  );
                }
                if (sourceUrl.has_value()) {
                  actions->addChild(
                      ui::button({
                          .glyph = "brand-git",
                          .glyphSize = Style::fontSizeBody * scale,
                          .variant = ButtonVariant::Ghost,
                          .tooltip = i18n::tr("settings.plugins.store.open-source"),
                          .minWidth = Style::controlHeight * scale,
                          .minHeight = Style::controlHeight * scale,
                          .padding = Style::spaceXs * scale,
                          .radius = Style::scaledRadiusMd(scale),
                          .onClick = [this, url = *sourceUrl] { openBrowserUrl(url); },
                      })
                  );
                }
                return actions;
              },
              .populateSheetBody =
                  [storeContent, this](Flex& body, float scale) {
                    if (m_renderContext == nullptr) {
                      return;
                    }
                    storeContent->setScale(scale);
                    if (m_config != nullptr && offlineMode(m_config->config())) {
                      body.addChild(
                          settings::makeOfflineModeNotice(
                              scale, i18n::tr("settings.window.offline-mode-notice.plugin-store")
                          )
                      );
                    }
                    storeContent->populateBody(body, m_surface->renderTarget().renderer());
                  },
              .minWidth = 800.0F,
              .maxWidth = 1100.0F,
              .parentFraction = 0.85F,
              .fillParentHeight = true,
              .scrollableBody = false,
              .onCloseRequested = [storeContent] -> bool {
                if (storeContent->isDetailView()) {
                  storeContent->closeDetail();
                  return true;
                }
                return false;
              },
              .preDispatchKeyboard =
                  [storeContent, this](const KeyboardEvent& event) {
                    InputArea* focused = m_editorSheetModal != nullptr ? m_editorSheetModal->focusedArea() : nullptr;
                    return storeContent->handleKeyEvent(
                        event.sym, event.modifiers, event.pressed, event.preedit, focused
                    );
                  },
              .onClosed =
                  [storeContent, this] {
                    storeContent->detachGrid();
                    m_pluginFileCache.setOnReady(nullptr);
                    storeContent->setOnRebuildNeeded(nullptr);
                    m_pluginStoreSheetOpen = false;
                  },
          }
      );
      m_pluginStoreSheetOpen = m_editorSheetModal->isOpen();
    }
  );
}

void SettingsWindow::closeWidgetInspectorPopup() {
  if (m_editorSheetModal != nullptr) {
    m_editorSheetModal->close();
  }
  m_editorSheetFactory.reset();
  m_editingWidgetName.clear();
  m_editingCapsuleGroupId.clear();
  requestContentRebuild();
}

void SettingsWindow::saveSupportReport() {
  if (m_config == nullptr) {
    return;
  }

  FileDialogOptions options;
  options.mode = FileDialogMode::Save;
  options.defaultFilename = "andromeda-support-report.toml";
  options.title = i18n::tr("settings.window.support-report-title");
  options.extensions = {".toml"};

  const bool opened = FileDialog::open(std::move(options), [this](std::optional<std::filesystem::path> result) {
    if (!result.has_value() || m_config == nullptr) {
      return;
    }

    auto path = *result;
    if (path.extension().empty()) {
      path += ".toml";
    }

    std::string content = m_config->buildSupportReport(systemReport());
    BlockingPool::instance().run<bool>(
        path, m_aliveGuard, [path, content = std::move(content)] { return andromeda::writeSynced(path, content); },
        [this](bool written) {
          m_statusMessage = i18n::tr(written ? "settings.window.support-report-saved" : "settings.errors.support-report");
          m_statusIsError = !written;
          requestSceneRebuild();
        }
    );
  });

  if (!opened) {
    m_statusMessage = i18n::tr("settings.errors.support-report");
    m_statusIsError = true;
    requestSceneRebuild();
  }
}

void SettingsWindow::saveConfigExport(settings::ConfigExportMode mode) {
  if (m_config == nullptr) {
    return;
  }

  const bool fullEffective = mode == settings::ConfigExportMode::FullEffective;

  FileDialogOptions options;
  options.mode = FileDialogMode::Save;
  options.defaultFilename = fullEffective ? "andromeda-full-config.toml" : "andromeda-config.toml";
  options.title = fullEffective ? i18n::tr("settings.export-config.full-effective-save-title")
                                : i18n::tr("settings.export-config.merged-user-save-title");
  options.extensions = {".toml"};

  const bool opened = FileDialog::open(std::move(options), [this, mode](std::optional<std::filesystem::path> result) {
    if (!result.has_value() || m_config == nullptr) {
      return;
    }

    auto path = *result;
    if (path.extension().empty()) {
      path += ".toml";
    }

    std::string content = mode == settings::ConfigExportMode::FullEffective ? m_config->buildEffectiveConfig()
                                                                            : m_config->buildMergedUserConfig();
    BlockingPool::instance().run<bool>(
        path, m_aliveGuard, [path, content = std::move(content)] { return andromeda::writeSynced(path, content); },
        [this](bool written) {
          m_statusMessage = i18n::tr(written ? "settings.window.export-config-saved" : "settings.errors.export-config");
          m_statusIsError = !written;
          requestSceneRebuild();
        }
    );
  });

  if (!opened) {
    m_statusMessage = i18n::tr("settings.errors.export-config");
    m_statusIsError = true;
    requestSceneRebuild();
  }
}
