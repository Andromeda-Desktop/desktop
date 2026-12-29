#include "shell/settings/settings_window_setup.h"
#include "widgets/placed_widgets.h"

#include "config/config_service.h"
#include "core/deferred_call.h"
#include "design_tokens.h"
#include "dock/dock_settings.h"
#include "i18n/i18n.h"
#include "protocols/xdg_dirs.h"
#include "shell/settings/settings_alert.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_content_setup.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_modal_host.h"
#include "shell/settings/settings_window.h"
#include "shell/setup/setup_folder.h"
#include "shell/setup/setup_steps.h"
#include "time/time_format.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/dialogs/file_dialog.h"
#include "ui/files/file_format.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wallpaper/wallpaper_choices.h"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <format>

namespace settings {
  namespace {

    constexpr std::string_view kExtension = ".andromeda-setup";
    // The busy state shows only when an answer takes longer than this.
    constexpr std::chrono::milliseconds kBusyAfter{300};
    // The body of the import sheet with a five-part file, so that the answer does not change the sheet's size.
    constexpr float kImportBodyHeight = 392.0F;

    constexpr std::array<setup::Part, 9> kExportParts{
        setup::Part::Look,  setup::Part::Desktop, setup::Part::Input,  setup::Part::App,     setup::Part::Apps,
        setup::Part::Files, setup::Part::System,  setup::Part::Machine, setup::Part::Command,
    };
    constexpr std::array<setup::Part, 8> kImportParts{
        setup::Part::Look, setup::Part::Desktop, setup::Part::Input,  setup::Part::App,
        setup::Part::Apps, setup::Part::Files,   setup::Part::System, setup::Part::Machine,
    };

    // How many of `names` this computer lacks.
    std::size_t missingOf(const std::vector<setup::AppName>& names) {
      return static_cast<std::size_t>(std::ranges::count(names, true, &setup::AppName::missing));
    }

    // "6 to install": what an import installs, and past that what is left to the user.
    std::string appsValue(const setup::Apps& apps) {
      const bool pacman = setup::hasPacman();
      const std::size_t packaged = missingOf(apps.repo) + missingOf(apps.tools);
      const std::size_t installs = missingOf(apps.flatpak) + (pacman ? packaged : 0);
      const std::size_t yours = missingOf(apps.aur) + (pacman ? 0 : packaged);
      if (installs > 0) {
        return i18n::tr("settings.setup.apps.to-install", "count", installs);
      }
      return yours > 0 ? i18n::tr("settings.setup.apps.yourself", "count", yours)
                       : i18n::tr("settings.setup.apps.installed");
    }

    // The missing apps by source, then those that are here.
    std::vector<settings::SetupNameList> appLists(const setup::Apps& apps) {
      const bool pacman = setup::hasPacman();
      std::vector<settings::SetupNameList> out;
      std::vector<std::string> here;
      std::vector<std::string> yours;
      const auto group = [&](const std::vector<setup::AppName>& names, const char* title, bool installs) {
        std::vector<std::string> missing;
        for (const setup::AppName& app : names) {
          (!app.missing ? here : installs ? missing : yours).push_back(setup::shownName(app.name));
        }
        if (!missing.empty()) {
          out.push_back({.title = i18n::tr(title), .names = std::move(missing)});
        }
      };
      group(apps.repo, "settings.setup.apps.repo", pacman);
      group(apps.tools, "settings.setup.apps.tools", pacman);
      group(apps.flatpak, "settings.setup.apps.flatpak", true);
      group(apps.aur, "settings.setup.apps.aur", false);
      if (!yours.empty()) {
        out.push_back(
            {.title = i18n::tr(pacman ? "settings.setup.apps.aur-yourself" : "settings.setup.apps.install-yourself"),
             .names = std::move(yours)}
        );
      }
      if (!here.empty()) {
        out.push_back({.title = i18n::tr("settings.setup.apps.here"), .names = std::move(here)});
      }
      return out;
    }

    template <typename... Handlers> struct Overloaded : Handlers... {
      using Handlers::operator()...;
    };

    // "Today 16:03", "2 Dec 09:41".
    std::string whenText(std::int64_t seconds) {
      const auto at = static_cast<std::time_t>(seconds);
      const std::time_t now = std::time(nullptr);
      std::tm local{};
      std::tm today{};
      localtime_r(&at, &local);
      localtime_r(&now, &today);
      const std::string clock = formatLocalUnixTime(seconds, "%H:%M");
      if (local.tm_year == today.tm_year && local.tm_yday == today.tm_yday) {
        return i18n::tr("settings.setup.page.today", "time", clock);
      }
      if (local.tm_year == today.tm_year) {
        return formatLocalUnixTime(seconds, "%-d %b") + " " + clock;
      }
      return setup::dayText(seconds) + " " + clock;
    }

    std::filesystem::path makePictureFolder() {
      const std::string runtime = xdg::runtimeDir();
      std::string pattern = (runtime.empty() ? std::filesystem::temp_directory_path() : std::filesystem::path(runtime))
                                / "andromeda-setup-XXXXXX";
      return ::mkdtemp(pattern.data()) != nullptr ? std::filesystem::path(pattern) : std::filesystem::path{};
    }

    // The desktop a file describes: this one with the file's bar, dock, mode and wallpaper.
    desktop_layout::Miniature
    pictureOf(const setup::Plan& plan, desktop_layout::Miniature desktop, const std::filesystem::path& pictures) {
      for (const setup::Change& change : plan.changes) {
        if (change.owner != "shell") {
          continue;
        }
        const auto text = change.now.is_string() ? change.now.get<std::string>() : std::string{};
        const bool bar = change.path.starts_with("bar.");
        if (change.path == "theme.mode" && (text == "light" || text == "dark")) {
          desktop.light = text == "light";
        } else if (bar && change.path.ends_with(".position") && !text.empty()) {
          desktop.barPosition = text;
        } else if (bar && change.path.ends_with(".islands") && change.now.is_boolean()) {
          desktop.islands = change.now.get<bool>();
        } else if (bar && change.path.ends_with(".enabled") && change.now.is_boolean()) {
          desktop.bar = change.now.get<bool>();
        } else if (change.path == "dock.enabled" && change.now.is_boolean()) {
          desktop.dock = change.now.get<bool>() ? std::optional(desktop.dock.value_or(DockEdge::Bottom)) : std::nullopt;
        } else if (change.path == "dock.position" && desktop.dock.has_value()) {
          for (const auto& edge : kDockEdges) {
            if (edge.key == text) {
              desktop.dock = edge.value;
            }
          }
        }
      }
      if (const auto it = plan.pictures.find("shell:wallpaper.default"); it != plan.pictures.end()) {
        desktop.wallpaper = (pictures / std::filesystem::path(it->second).filename()).string();
      }
      return desktop;
    }

  } // namespace

  SetupController::SetupController(Host host) : m_host(std::move(host)) {
    m_sheetModal.initialize(*m_host.modals, m_host.dismissSelectDropdown);
  }

  SetupController::~SetupController() {
    if (m_hearsFolder) {
      m_host.folder->setChanged({});
    }
    std::error_code error;
    if (!m_pictures.empty()) {
      std::filesystem::remove_all(m_pictures, error);
    }
  }

  void SetupController::setupsChanged() { m_listStale = true; }

  void SetupController::pageHidden() {
    m_entries.clear();
    m_listError.clear();
    m_listStale = true;
  }

  void SetupController::rebuildSheet() { m_sheetModal.rebuildBody(); }

  bool SetupController::installing() const { return m_host.steps != nullptr && m_host.steps->installing(); }

  void SetupController::stepsChanged() {
    if (m_sheet == Sheet::Import) {
      rebuildSheet();
    }
  }

  void SetupController::addContent(Flex& content, float scale) {
    if (m_listStale) {
      m_listStale = false;
      m_client.list([this](setup::Result<std::vector<setup::Entry>> entries) {
        const std::string failed = entries.has_value() ? std::string{} : setup::errorText(entries.error());
        std::vector<setup::Entry> now = entries.has_value() ? std::move(*entries) : std::vector<setup::Entry>{};
        const bool same = std::ranges::equal(now, m_entries, [](const auto& a, const auto& b) {
          return a.number == b.number && a.name == b.name && a.applied == b.applied && a.restored == b.restored;
        });
        if (!same || failed != m_listError) {
          m_entries = std::move(now);
          m_listError = failed;
          m_host.rebuildPage();
        }
      });
    }

    SetupPageView view{
        .desktop = desktop_layout::miniatureOf(m_host.config(), isResolvedLightTheme(), m_host.wallpaper()),
        .previous = {},
        .previousError = m_listError,
        .onImport = [this] { chooseImportFile(); },
        .onExport = [this] { openExport(); },
        .afterHero =
            [this, scale](Flex& page) {
              if (m_host.steps != nullptr) {
                addSetupSteps(page, scale, *m_host.steps);
              }
              addFolderSection(page, scale);
            },
    };
    for (const setup::Entry& entry : m_entries) {
      view.previous.push_back({
          .title = setup::previousTitle(entry),
          .when = whenText(entry.applied),
          .restore = [this, entry] { askRestore(entry); },
      });
    }
    addSetupPage(
        content, {.scale = scale, .renderer = m_host.renderer(), .redraw = [this] { m_host.rebuildPage(); }},
        std::move(view)
    );
  }

  void SetupController::alert(
      std::string title, std::string body, std::vector<std::pair<std::string, std::function<void()>>> buttons,
      std::function<void()> dismissed
  ) {
    SettingsAlertRequest request{
        .title = std::move(title),
        .body = std::move(body),
        .buttons = {},
        .defaultIndex = buttons.size() - 1,
        .scale = m_host.scale(),
        .footerButtons = true,
        .onDismissed = std::move(dismissed),
    };
    for (std::size_t i = 0; i < buttons.size(); ++i) {
      request.buttons.push_back({
          .text = std::move(buttons[i].first),
          .variant = i + 1 == buttons.size() ? ButtonVariant::Primary : ButtonVariant::Default,
          .onClick = std::move(buttons[i].second),
      });
    }
    showSettingsAlert(*m_host.modals, std::move(request));
  }

  void SetupController::askRestore(const setup::Entry& entry) {
    const auto busy = [this] {
      alert(
          i18n::tr("settings.setup.alerts.installing-title"), i18n::tr("settings.setup.alerts.installing-restore"),
          {{i18n::tr("settings.setup.alerts.close"), {}}}
      );
    };
    if (installing()) {
      busy();
      return;
    }
    alert(
        i18n::tr("settings.setup.page.restore-title", "date", setup::dayText(entry.applied)), {},
        {{i18n::tr("common.actions.cancel"), {}},
         {i18n::tr("settings.setup.page.restore"), [this, busy, number = entry.number] {
            // The install may have started while the question stood.
            if (installing()) {
              DeferredCall::callLaterIfAlive(m_alive, busy);
              return;
            }
            restore(number);
          }}}
    );
  }

  void SetupController::restore(std::int64_t number) {
    if (m_host.steps != nullptr) {
      m_host.steps->hold();
    }
    m_client.restore(number, [this](setup::Result<setup::Restored> result) {
      if (m_host.steps != nullptr) {
        m_host.steps->release();
      }
      if (!result.has_value()) {
        const bool stopped = result.error().mayHaveChanged();
        alert(
            i18n::tr(stopped ? "settings.setup.alerts.restore-stopped-title"
                             : "settings.setup.alerts.restore-failed-title"),
            stopped ? setup::stoppedText(result.error()) : setup::errorText(result.error()),
            {{i18n::tr("settings.setup.alerts.close"), {}}}
        );
      } else {
        restored(*result);
      }
      m_listStale = true;
      m_host.rebuildPage();
    });
  }

  void SetupController::restored(const setup::Restored& report) {
    // A restore that changes something brings its steps with its keep; one that changes nothing may have skipped some.
    if (m_host.steps != nullptr) {
      m_host.steps->reread();
    }
    // The question to keep it stands on top now.
    if (report.number.has_value()) {
      m_restoreReport = report;
      return;
    }
    reportRestore(report);
  }

  void SetupController::setupAnswered(bool kept) {
    const std::optional<setup::Restored> report = std::exchange(m_restoreReport, std::nullopt);
    if (kept && report.has_value()) {
      reportRestore(*report);
    }
  }

  void SetupController::reportRestore(const setup::Restored& report) {
    std::string body;
    if (report.skipped > 0) {
      body = i18n::trp("settings.setup.alerts.restore-skipped", static_cast<long>(report.skipped));
    }
    if (!report.stays.empty()) {
      body += (body.empty() ? "" : " ")
          + i18n::tr("settings.setup.alerts.restore-stays", "names", setup::namesText(report.stays));
    }
    if (body.empty()) {
      return;
    }
    alert(
        i18n::tr("settings.setup.alerts.restored-title"), std::move(body),
        {{i18n::tr("settings.setup.alerts.done"), {}}}
    );
  }

  // Sheets

  void SetupController::openSheet(Sheet sheet, std::string title) {
    m_sheetModal.close();
    m_sheet = sheet;
    m_view = View::Parts;
    m_misfitOpen = false;
    m_openEntries.clear();
    m_defaultButton = nullptr;
    m_sheetModal.resetScroll();
    m_sheetModal.open({
        .sheetTitle = std::move(title),
        .removeAction = {},
        .createLeadingAction = [this](float s) -> std::unique_ptr<Node> {
          if (m_view == View::Parts) {
            return nullptr;
          }
          return ui::button({
              .glyph = Style::rtl() ? "chevron-right" : "chevron-left",
              .name = i18n::tr("common.actions.back"),
              .glyphSize = Tokens::sizeSymbol * s,
              .variant = ButtonVariant::Ghost,
              .minWidth = Tokens::sizeControlM * s,
              .minHeight = Tokens::sizeControlM * s,
              .padding = 0.0F,
              .radius = Tokens::sizeControlM * 0.5F * s,
              .onClick = [this] { showView(View::Parts, m_viewPart); },
          });
        },
        .createHeaderAction = {},
        .populateSheetBody = [this](Flex& body, float /*scale*/) { populateBody(body); },
        .onCloseRequested = [this] {
          // An import that runs ends in the sheet.
          return m_sheet == Sheet::Import && std::holds_alternative<setup::Applying>(m_import.state());
        },
        .preDispatchKeyboard = {},
        .onClosed = [this] { sheetClosed(); },
        .dialog = true,
        .createFooter = [this](float /*scale*/) { return buildFooter(); },
        .initialFocusArea = [this] {
          return m_defaultButton != nullptr ? m_defaultButton->inputArea() : nullptr;
        },
    });
  }

  void SetupController::closeSheet() { m_sheetModal.close(); }

  void SetupController::sheetClosed() {
    m_sheet = Sheet::None;
    m_defaultButton = nullptr;
    m_busyTimer.stop();
    m_busy = false;
    m_client.cancelPreviews();
    if (!m_pictures.empty()) {
      std::error_code error;
      std::filesystem::remove_all(m_pictures, error);
      m_pictures.clear();
    }
  }

  void SetupController::showView(View view, setup::Part part) {
    m_view = view;
    m_viewPart = part;
    // What was said belongs to the view it was said on; an answer still to come says its own.
    m_sheetModal.clearStatusMessage();
    m_sheetModal.resetScroll();
    m_sheetModal.setSheetTitle(
        view == View::Held && part == setup::Part::Apps && listsExportParts() ? i18n::tr("settings.setup.apps.list")
            : view == View::Changes || view == View::Held ? setup::partName(part)
            : view == View::Commands ? setup::partName(setup::Part::Command)
            : view == View::Own      ? setup::partName(setup::Part::Files)
            : m_sheet == Sheet::Export ? i18n::tr("settings.setup.export.title")
            : m_sheet == Sheet::Folder ? i18n::tr("settings.setup.folder.keep")
                                       : i18n::tr("settings.setup.import.title")
    );
    rebuildSheet();
  }

  void SetupController::waitForAnswer() {
    m_busy = false;
    m_busyTimer.start(kBusyAfter, [this] {
      m_busy = true;
      rebuildSheet();
    });
  }

  void SetupController::answered() {
    m_busyTimer.stop();
    m_busy = false;
  }

  void SetupController::populateBody(Flex& body) {
    m_defaultButton = nullptr;
    switch (m_sheet) {
    case Sheet::Export:
    case Sheet::Folder:
      if (m_view == View::Own) {
        populateOwnList(body);
      } else if (m_view == View::Held) {
        populateExportList(body, m_viewPart);
      } else if (m_sheet == Sheet::Folder) {
        populateFolder(body);
      } else {
        populateExport(body);
      }
      break;
    case Sheet::Import:
      populateImport(body);
      break;
    case Sheet::None:
      break;
    }
    // What brings programs or removes a file turns on by its own control alone, never by a click on its text.
    if (m_view == View::Parts || m_view == View::Changes) {
      SettingsControlFactory::bindRowClicks(body);
    }
  }

  // Export

  void SetupController::openExport() {
    m_export = {};
    m_export.parts = {kStartParts.begin(), kStartParts.end()};
    openSheet(Sheet::Export, i18n::tr("settings.setup.export.title"));
    previewExportRows();
    listOwnFiles();
  }

  void SetupController::previewExportRows() {
    waitForAnswer();
    // Your own files have their own list: more of them than a setup carries would refuse the whole answer here.
    std::set<setup::Part> rows(kExportParts.begin(), kExportParts.end());
    rows.erase(setup::Part::Files);
    m_client.previewExport(
        rows,
        [this](setup::Result<setup::ExportPreview> preview) {
          answered();
          if (!preview.has_value()) {
            m_sheetModal.setStatusMessage(setup::errorText(preview.error()), true);
          } else {
            m_export.all = std::move(*preview);
            previewExportSize();
          }
          rebuildSheet();
        }
    );
  }

  void SetupController::listOwnFiles() {
    m_client.ownFiles([this](setup::Result<setup::OwnList> list) {
      if (!listsExportParts()) {
        return;
      }
      if (!list.has_value()) {
        m_sheetModal.setStatusMessage(setup::errorText(list.error()), true);
      } else {
        m_export.own = std::move(*list);
        if (m_export.own->entries.empty()) {
          m_export.parts.erase(setup::Part::Files);
          m_export.ownPreview.reset();
        } else {
          previewOwnFiles();
        }
        if (m_export.all.has_value()) {
          previewExportSize();
        }
      }
      rebuildSheet();
    });
  }

  void SetupController::previewOwnFiles() {
    m_client.previewOwnFiles([this](setup::Result<setup::ExportPreview> preview) {
      if (!listsExportParts()) {
        return;
      }
      if (!preview.has_value()) {
        m_export.ownPreview.reset();
        showPreviewError(preview.error());
      } else {
        m_export.ownPreview = std::move(*preview);
      }
      rebuildSheet();
    });
  }

  void SetupController::chooseOwnFiles(bool folder) {
    FileDialogOptions options;
    options.mode = folder ? FileDialogMode::SelectFolder : FileDialogMode::Open;
    options.title = i18n::tr(folder ? "settings.setup.own.add-folder-title" : "settings.setup.own.add-file-title");
    options.showHiddenFiles = true;
    const bool opened = FileDialog::open(std::move(options), [this](std::optional<std::filesystem::path> path) {
      if (path.has_value() && listsExportParts()) {
        changeOwnFiles([this, &path](setup::Client::Done<void> done) {
          m_client.addOwnFiles(*path, [this, done = std::move(done)](setup::Result<void> result) {
            // Whoever adds files wants them along.
            if (result.has_value() && listsExportParts()) {
              m_export.parts.insert(setup::Part::Files);
            }
            done(std::move(result));
          });
        });
      }
    });
    if (!opened) {
      m_sheetModal.setStatusMessage(i18n::tr("settings.setup.errors.no-dialog"), true);
    }
  }

  void SetupController::changeOwnFiles(const std::function<void(setup::Client::Done<void>)>& change) {
    m_export.changingOwn = true;
    m_sheetModal.clearStatusMessage();
    rebuildSheet();
    change([this](setup::Result<void> result) {
      m_export.changingOwn = false;
      if (!listsExportParts()) {
        return;
      }
      if (!result.has_value()) {
        m_sheetModal.setStatusMessage(setup::errorText(result.error()), true);
      } else {
        listOwnFiles();
      }
      rebuildSheet();
    });
  }

  void SetupController::populateOwnList(Flex& body) {
    if (!m_export.own.has_value()) {
      return;
    }
    const float scale = m_host.scale();
    SetupOwnListView view{
        .rows = {},
        .enabled = !m_export.changingOwn,
        .addFolder = [this] { chooseOwnFiles(true); },
        .addFile = [this] { chooseOwnFiles(false); },
    };
    for (const setup::OwnEntry& entry : m_export.own->entries) {
      view.rows.push_back({
          .path = setup::printable(entry.path),
          .detail = setup::ownEntryDetail(entry),
          .folder = entry.folder,
          .remove = [this, path = entry.path] {
            // Deferred: the rebuild destroys the button whose click is still dispatching.
            DeferredCall::callLaterIfAlive(m_alive, [this, path] {
              changeOwnFiles([this, &path](setup::Client::Done<void> done) {
                m_client.removeOwnFiles(path, std::move(done));
              });
            });
          },
      });
    }
    addSetupOwnList(body, scale, std::move(view));
    if (std::string over = ownOverLimit(); !over.empty()) {
      addSetupNote(body, scale, "alert-triangle", std::move(over), ColorRole::Warning);
    }
    // The export reads the files and finds the secrets; the list alone knows the rest.
    setup::Stays stays =
        setup::ownStays(m_export.ownPreview.has_value() ? m_export.ownPreview->leftOut : m_export.own->leftOut);
    if (stays.lines.empty()) {
      return;
    }
    addSetupNotice(
        body, scale, "shield",
        {.text = std::move(stays.text),
         .lines = std::move(stays.lines),
         .open = m_export.ownListStaysOpen,
         .onToggle =
             [this] {
               m_export.ownListStaysOpen = !m_export.ownListStaysOpen;
               DeferredCall::callLaterIfAlive(m_alive, [this] { rebuildSheet(); });
             },
         .link = i18n::tr(m_export.ownListStaysOpen ? "settings.setup.own.hide" : "settings.setup.own.show")}
    );
  }

  void SetupController::previewExportSize() {
    if (m_export.parts.empty()) {
      m_client.cancelExportPreview();
      m_export.chosen.reset();
      return;
    }
    m_client.previewExport(m_export.parts, [this](setup::Result<setup::ExportPreview> preview) {
      if (!preview.has_value()) {
        m_export.chosen.reset();
        showPreviewError(preview.error());
      } else {
        m_export.chosen = std::move(*preview);
      }
      rebuildSheet();
    });
  }

  // A list over the limit says so in the sheet, with the rows to remove, and not in the banner as well.
  void SetupController::showPreviewError(const setup::Error& error) {
    if (error.code != "own-too-large") {
      m_sheetModal.setStatusMessage(setup::errorText(error), true);
    }
  }

  std::string SetupController::ownOverLimit() const {
    return m_export.own.has_value() ? setup::ownOverLimit(*m_export.own) : std::string{};
  }

  void SetupController::populateExport(Flex& body) {
    const float scale = m_host.scale();
    std::vector<SetupPartRow> rows;
    for (const setup::Part part : kExportParts) {
      const bool files = part == setup::Part::Files;
      SetupPartRow row{
          .part = part,
          .value = m_export.all.has_value() ? setup::exportValue(part, *m_export.all) : std::string{},
          .on = m_export.parts.contains(part),
          .enabled = m_export.all.has_value() && !m_export.writing,
          .onSwitch = [this, part](bool on) {
            if (on) {
              m_export.parts.insert(part);
            } else {
              m_export.parts.erase(part);
            }
            m_sheetModal.clearStatusMessage();
            previewExportSize();
            rebuildSheet();
          },
          .onOpen = {},
      };
      if (files) {
        row.value = m_export.own.has_value() ? setup::ownSummary(*m_export.own) : std::string{};
        row.enabled = row.enabled && m_export.own.has_value() && !m_export.own->entries.empty();
        if (m_export.own.has_value()) {
          row.onOpen = [this] { showView(View::Own, setup::Part::Files); };
        }
      }
      if (part == setup::Part::Apps) {
        row.name = i18n::tr("settings.setup.apps.list");
      }
      if ((part == setup::Part::Apps || part == setup::Part::System) && m_export.all.has_value()) {
        row.onOpen = [this, part] { showView(View::Held, part); };
      }
      rows.push_back(std::move(row));
    }
    addSetupParts(body, scale, std::move(rows));
    if (std::string over = ownOverLimit(); !over.empty() && m_export.parts.contains(setup::Part::Files)) {
      addSetupNote(body, scale, "alert-triangle", std::move(over), ColorRole::Warning);
    }
    addSetupNote(body, scale, "shield", i18n::tr("settings.setup.export.never"), ColorRole::Label2);
    if (!m_export.chosen.has_value()) {
      return;
    }
    SetupNotice notice{.open = m_export.leftOutOpen};
    for (const setup::LeftOut& left : m_export.chosen->leftOut) {
      if (left.owner != "files" && (left.reason == "secret" || left.reason == "home")) {
        notice.lines.push_back(
            setup::listedName(m_host.registry(), left.owner, left.path) + ": " + setup::reasonText(left.reason)
        );
      }
    }
    if (!notice.lines.empty()) {
      notice.text = i18n::trp("settings.setup.export.left-out", static_cast<long>(notice.lines.size()));
      notice.onToggle = [this] {
        m_export.leftOutOpen = !m_export.leftOutOpen;
        rebuildSheet();
      };
      addSetupNotice(body, scale, "info-circle", std::move(notice));
    }
    setup::Stays stays = setup::ownStays(m_export.chosen->leftOut);
    if (stays.lines.empty()) {
      return;
    }
    addSetupNotice(
        body, scale, "info-circle",
        {.text = std::move(stays.text),
         .lines = std::move(stays.lines),
         .open = m_export.ownStaysOpen,
         .onToggle = [this] {
           m_export.ownStaysOpen = !m_export.ownStaysOpen;
           rebuildSheet();
         }}
    );
  }

  void SetupController::populateExportList(Flex& body, setup::Part part) {
    if (!m_export.all.has_value()) {
      return;
    }
    const std::string_view owner = setup::partId(part);
    std::vector<std::string> held;
    if (const auto it = m_export.all->parts.find(part); it != m_export.all->parts.end()) {
      for (const setup::Path& path : it->second.paths) {
        held.push_back(setup::listedName(m_host.registry(), path.owner, path.path));
      }
    }
    std::vector<std::string> left;
    for (const setup::LeftOut& out : m_export.all->leftOut) {
      if (out.owner == owner) {
        left.push_back(
            setup::listedName(m_host.registry(), out.owner, out.path) + ": " + setup::reasonText(out.reason)
        );
      }
    }
    const float scale = m_host.scale();
    if (held.empty() && left.empty()) {
      addSetupNote(body, scale, "info-circle", i18n::tr("settings.setup.values.none"), ColorRole::Label2);
      return;
    }
    if (!held.empty()) {
      addSetupNameLists(body, scale, {{.title = {}, .names = std::move(held)}});
    }
    for (std::string& line : left) {
      addSetupNote(body, scale, "alert-triangle", std::move(line), ColorRole::Warning);
    }
  }

  void SetupController::chooseExportFile() {
    FileDialogOptions options;
    options.mode = FileDialogMode::Save;
    options.title = i18n::tr("settings.setup.export.save-title");
    options.extensions = {std::string(kExtension)};
    options.defaultFilename = i18n::tr("settings.setup.export.default-name") + std::string(kExtension);
    options.confirmReplace = true;
    const bool opened = FileDialog::open(std::move(options), [this](std::optional<std::filesystem::path> target) {
      if (target.has_value() && m_sheet == Sheet::Export) {
        writeExport(*target);
      }
    });
    if (!opened) {
      m_sheetModal.setStatusMessage(i18n::tr("settings.setup.errors.no-dialog"), true);
    }
  }

  void SetupController::writeExport(const std::filesystem::path& target) {
    m_export.writing = true;
    m_sheetModal.clearStatusMessage();
    rebuildSheet();
    std::error_code error;
    // The file dialog has asked about a file that is there.
    const bool overwrite = std::filesystem::exists(target, error);
    m_client.writeExport(
        target, target.stem().string(), m_export.parts, overwrite,
        [this, name = target.filename().string()](setup::Result<void> result) {
          m_export.writing = false;
          if (m_sheet != Sheet::Export) {
            return;
          }
          if (result.has_value()) {
            m_sheetModal.setStatusMessage(i18n::tr("settings.setup.export.saved", "name", name), false);
          } else {
            m_sheetModal.setStatusMessage(setup::errorText(result.error()), true);
          }
          rebuildSheet();
        }
    );
  }

  // Import

  void SetupController::chooseImportFile(bool folder) {
    FileDialogOptions options;
    options.mode = folder ? FileDialogMode::SelectFolder : FileDialogMode::Open;
    options.title = i18n::tr("settings.setup.import.open-title");
    options.extensions = {std::string(kExtension)};
    options.chooseFolderLabel = i18n::tr("settings.setup.import.choose-folder");
    const bool opened = FileDialog::open(std::move(options), [this](std::optional<std::filesystem::path> source) {
      if (source.has_value()) {
        openImport(std::move(*source));
      }
    });
    if (!opened) {
      alert(
          i18n::tr("settings.setup.alerts.refused-title"), i18n::tr("settings.setup.errors.no-dialog"),
          {{i18n::tr("settings.setup.alerts.close"), {}}}
      );
    }
  }

  void SetupController::openImport(std::filesystem::path source) {
    m_source = std::move(source);
    const LatestRequest::Ticket ticket = m_import.open();
    openSheet(Sheet::Import, i18n::tr("settings.setup.import.title"));
    previewImport(ticket, setup::Mode::Replace);
  }

  void SetupController::previewImport(LatestRequest::Ticket ticket, setup::Mode mode) {
    // The helper wants an empty folder.
    std::error_code error;
    if (!m_pictures.empty()) {
      std::filesystem::remove_all(m_pictures, error);
    }
    m_pictures = makePictureFolder();
    waitForAnswer();
    m_client.previewApply(m_source, mode, m_pictures, [this, ticket](setup::Result<setup::Plan> plan) {
      if (m_import.previewed(ticket, std::move(plan))) {
        importPreviewed();
      }
    });
  }

  void SetupController::importPreviewed() {
    answered();
    std::visit(
        Overloaded{
            [](const setup::Reading&) {},
            [this](const setup::Refused& refused) {
              closeSheet();
              if (refused.error.code == "newer-format") {
                std::vector<std::pair<std::string, std::function<void()>>> buttons;
                if (m_host.openPage) {
                  buttons = {
                      {i18n::tr("common.actions.cancel"), {}},
                      {i18n::tr("settings.setup.alerts.update"), [this] { m_host.openPage("software-update"); }}
                  };
                } else {
                  buttons = {{i18n::tr("settings.setup.alerts.close"), {}}};
                }
                alert(
                    i18n::tr("settings.setup.alerts.newer-title"), i18n::tr("settings.setup.alerts.newer-body"),
                    std::move(buttons)
                );
              } else {
                alert(
                    i18n::tr("settings.setup.alerts.refused-title"), setup::errorText(refused.error),
                    {{i18n::tr("settings.setup.alerts.close"), {}}}
                );
              }
            },
            [this](const setup::Same&) {
              takeKeptFolder();
              closeSheet();
              alert(
                  i18n::tr("settings.setup.alerts.same-title"), i18n::tr("settings.setup.alerts.same-body"),
                  {{i18n::tr("settings.setup.alerts.done"), {}}}
              );
            },
            [this](const setup::Ready&) { rebuildSheet(); },
            [](const setup::Applying&) {},
            [](const setup::Done&) {},
            [](const setup::Failed&) {},
        },
        m_import.state()
    );
  }

  void SetupController::applyImport() {
    if (installing()) {
      rebuildSheet();
      return;
    }
    const auto request = m_import.apply(m_source);
    if (!request.has_value()) {
      return;
    }
    if (m_host.steps != nullptr) {
      m_host.steps->hold();
    }
    rebuildSheet();
    m_client.apply(*request, [this](setup::Result<void> result) {
      if (m_host.steps != nullptr) {
        m_host.steps->release();
      }
      if (!m_import.applied(std::move(result))) {
        return;
      }
      m_listStale = true;
      if (const auto* failed = std::get_if<setup::Failed>(&m_import.state())) {
        rebuildSheet();
        // Deferred behind the rebuild, which only reaches a sheet with nothing on top of it.
        DeferredCall::callLaterIfAlive(m_alive, [this, error = failed->error] {
          if (error.mayHaveChanged()) {
            // The sheet's plan no longer describes the desktop, so there is nothing to try again with.
            alert(
                i18n::tr("settings.setup.alerts.stopped-title"), setup::stoppedText(error),
                {{i18n::tr("settings.setup.alerts.close"), [this] { closeSheet(); }}}, [this] { closeSheet(); }
            );
            return;
          }
          alert(
              i18n::tr("settings.setup.alerts.failed-title"), setup::errorText(error),
              {{i18n::tr("settings.setup.alerts.close"), [this] { closeSheet(); }},
               {i18n::tr("settings.setup.alerts.try-again"), [this] { applyImport(); }}},
              [this] {
                m_import.dismissFailure();
                rebuildSheet();
              }
          );
        });
      } else {
        closeSheet();
      }
      m_host.rebuildPage();
    });
  }

  const setup::Ready* SetupController::readyState() const {
    if (const auto* ready = std::get_if<setup::Ready>(&m_import.state())) {
      return ready;
    }
    if (const auto* applying = std::get_if<setup::Applying>(&m_import.state())) {
      return &applying->ready;
    }
    if (const auto* failed = std::get_if<setup::Failed>(&m_import.state())) {
      return &failed->ready;
    }
    return nullptr;
  }

  void SetupController::populateImport(Flex& body) {
    const float scale = m_host.scale();
    const setup::Ready* ready = readyState();
    if (ready == nullptr) {
      body.setMinHeight(kImportBodyHeight * scale);
      body.setJustify(FlexJustify::Center);
      if (m_busy) {
        addSetupBusy(body, scale, i18n::tr("settings.setup.import.reading"));
      }
      return;
    }
    body.setJustify(FlexJustify::Start);
    switch (m_view) {
    case View::Parts:
      body.setMinHeight(kImportBodyHeight * scale);
      populateReady(body, *ready);
      break;
    case View::Changes: {
      body.setMinHeight(0.0F);
      const auto it = ready->plan.parts.find(m_viewPart);
      const std::size_t defaults = it != ready->plan.parts.end() ? it->second.defaults : 0;
      // A host without the compositor's actions shows its rows under their ids.
      const auto actions = m_host.actions ? m_host.actions() : std::span<const CompositorAction>{};
      addSetupChanges(
          body, scale,
          {.rows = setup::changeRows(
               m_viewPart, ready->plan, m_host.registry(), actions,
               m_host.config().features.get<LockscreenWidgetsConfig>().widgets
           ),
           .defaults =
               defaults > 0 ? i18n::trp("settings.setup.import.defaults", static_cast<long>(defaults)) : std::string{}}
      );
      break;
    }
    case View::Commands:
      body.setMinHeight(0.0F);
      populateCommands(body, *ready);
      break;
    case View::Held:
      body.setMinHeight(0.0F);
      populateApps(body, *ready);
      break;
    case View::Own:
      body.setMinHeight(0.0F);
      populateOwnEntries(body, *ready);
      break;
    }
  }

  void SetupController::populateApps(Flex& body, const setup::Ready& ready) {
    if (!ready.plan.apps.has_value()) {
      return;
    }
    const float scale = m_host.scale();
    if (ready.changes(setup::Part::Apps) > 0) {
      addSetupNote(body, scale, "info-circle", i18n::tr("settings.setup.apps.updates-too"), ColorRole::Label2);
    }
    addSetupNameLists(body, scale, appLists(*ready.plan.apps));
  }

  void SetupController::populateOwnEntries(Flex& body, const setup::Ready& ready) {
    const bool editable = std::holds_alternative<setup::Ready>(m_import.state());
    std::vector<SetupOwnEntryRow> rows;
    for (const setup::Command& command : ready.plan.commands) {
      if (!command.own.has_value()) {
        continue;
      }
      const std::string key = command.key();
      SetupOwnEntryRow row{
          .path = setup::printable(command.path),
          .detail = setup::ownBroughtDetail(*command.own),
          .folder = command.own->folder,
          .on = ready.commands.contains(key),
          .open = m_openEntries.contains(key),
          .files = {},
          .onToggle = [this, key] {
            if (!m_openEntries.erase(key)) {
              m_openEntries.insert(key);
            }
            DeferredCall::callLaterIfAlive(m_alive, [this] { rebuildSheet(); });
          },
          .onSwitch = [this, key, editable](bool on) {
            if (editable) {
              m_import.setCommand(key, on);
            }
            rebuildSheet();
          },
      };
      if (row.open) {
        for (const setup::OwnFile& file : command.own->files) {
          row.files.push_back(setup::ownFileLine(file, command.path));
        }
      }
      rows.push_back(std::move(row));
    }
    addSetupOwnEntries(body, m_host.scale(), std::move(rows));
  }

  void SetupController::populateReady(Flex& body, const setup::Ready& ready) {
    const float scale = m_host.scale();
    const bool editable = std::holds_alternative<setup::Ready>(m_import.state());
    const setup::Plan& plan = ready.plan;

    const auto now = desktop_layout::miniatureOf(m_host.config(), isResolvedLightTheme(), m_host.wallpaper());
    addSetupHead(
        body, {.scale = scale, .renderer = m_host.renderer(), .redraw = [this] { rebuildSheet(); }},
        {
            .picture = pictureOf(plan, now, m_pictures),
            .name = setup::shownName(plan.name),
            .saved = plan.created.has_value()
                ? i18n::tr("settings.setup.import.saved", "date", setup::dayText(*plan.created))
                : std::string{},
            .version = i18n::tr("settings.setup.import.version", "version", setup::versionText(plan.andromeda)),
        }
    );

    std::vector<SetupPartRow> rows;
    for (const setup::Part part : kImportParts) {
      if (!plan.parts.contains(part)) {
        continue;
      }
      const std::size_t changes = ready.changes(part);
      if (part == setup::Part::Files) {
        SetupPartRow row{
            .part = part,
            .value = changes == 0 ? i18n::tr("settings.setup.import.no-changes")
                                  : setup::ownBroughtSummary(plan.commands),
            .on = ready.partOn(part),
            .enabled = editable && changes > 0,
            .onSwitch = [this](bool on) {
              m_import.setPart(setup::Part::Files, on);
              rebuildSheet();
            },
            .onOpen = {},
        };
        if (changes > 0) {
          row.onOpen = [this] { showView(View::Own, setup::Part::Files); };
        }
        rows.push_back(std::move(row));
        continue;
      }
      SetupPartRow row{
          .part = part,
          .value = changes == 0 ? i18n::tr("settings.setup.import.no-changes")
                                : i18n::trp("settings.setup.import.changes", static_cast<long>(changes)),
          .on = ready.partOn(part),
          .enabled = editable && changes > 0,
          .onSwitch = [this, part](bool on) {
            m_import.setPart(part, on);
            rebuildSheet();
          },
          .onOpen = {},
      };
      if (changes > 0) {
        row.onOpen = [this, part] { showView(View::Changes, part); };
      }
      if (part == setup::Part::Apps && plan.apps.has_value()) {
        row.value = appsValue(*plan.apps);
        // Also when all of them are here: the list says which.
        row.onOpen = [this] { showView(View::Held, setup::Part::Apps); };
        if (changes == 0) {
          row.onSwitch = {};
        }
      }
      // A language or time zone is set by a service that asks for a password of its own.
      const bool password = std::ranges::any_of(plan.changes, [](const setup::Change& change) {
        return change.owner == "system" && (change.path == "language" || change.path == "timezone");
      });
      if (part == setup::Part::System && password) {
        row.value = i18n::tr("settings.setup.import.needs-password");
      }
      rows.push_back(std::move(row));
    }
    const auto commands = std::ranges::count_if(plan.commands, [](const setup::Command& command) {
      return setup::listOf(command) == setup::Part::Command;
    });
    if (commands > 0) {
      const bool offered = ready.changes(setup::Part::Command) > 0;
      SetupPartRow row{
          .part = setup::Part::Command,
          .value = offered ? i18n::tr("settings.setup.import.review", "count", commands)
                           : i18n::tr("settings.setup.import.no-changes"),
          .on = ready.partOn(setup::Part::Command),
          .enabled = editable && offered,
          .onSwitch = [this](bool on) {
            m_import.setPart(setup::Part::Command, on);
            rebuildSheet();
          },
          .onOpen = {},
      };
      if (offered) {
        row.onOpen = [this] { showView(View::Commands, setup::Part::Command); };
      }
      rows.push_back(std::move(row));
    }
    addSetupParts(body, scale, std::move(rows));

    addSetupModeRow(body, scale, ready.mode == setup::Mode::Add, [this](bool add) {
      if (const auto ticket = m_import.setMode(add ? setup::Mode::Add : setup::Mode::Replace)) {
        previewImport(*ticket, add ? setup::Mode::Add : setup::Mode::Replace);
        rebuildSheet();
      }
    });

    SetupNotice notice{.open = m_misfitOpen};
    for (const setup::LeftOut& left : plan.leftOut) {
      notice.lines.push_back(
          setup::listedName(m_host.registry(), left.owner, left.path) + ": " + setup::reasonText(left.reason)
      );
    }
    for (const setup::Path& path : plan.notApplied) {
      notice.lines.push_back(
          setup::listedName(m_host.registry(), path.owner, path.path) + ": "
          + i18n::tr("settings.setup.import.kept-here")
      );
    }
    if (notice.lines.empty()) {
      return;
    }
    notice.text = i18n::trp("settings.setup.import.misfit", static_cast<long>(notice.lines.size()));
    notice.onToggle = [this] {
      m_misfitOpen = !m_misfitOpen;
      rebuildSheet();
    };
    addSetupNotice(body, scale, "info-circle", std::move(notice));
  }

  void SetupController::populateCommands(Flex& body, const setup::Ready& ready) {
    const bool editable = std::holds_alternative<setup::Ready>(m_import.state());
    std::vector<SetupCommandRow> rows;
    for (const setup::Command& command : ready.plan.commands) {
      if (setup::listOf(command) != setup::Part::Command) {
        continue;
      }
      rows.push_back({
          .when = setup::commandTitle(command, m_host.registry()),
          .text = setup::commandShown(command),
          .on = ready.commands.contains(command.key()),
          .plugin = setup::isPlugin(command),
          .onSwitch = [this, key = command.key(), editable](bool on) {
            if (editable) {
              m_import.setCommand(key, on);
            }
            rebuildSheet();
          },
      });
    }
    addSetupCommands(body, m_host.scale(), rows);
  }

  std::unique_ptr<Node> SetupController::buildFooter() {
    const float scale = m_host.scale();
    // Deferred: closing destroys the button whose click is still dispatching.
    const auto closeLater = [this] { DeferredCall::callLaterIfAlive(m_alive, [this] { closeSheet(); }); };
    std::string note;
    std::vector<SetupFooterButton> buttons;
    switch (m_sheet) {
    case Sheet::Export:
    case Sheet::Folder:
      if (m_view == View::Own) {
        if (m_export.own.has_value()) {
          note = i18n::tr(
              "settings.setup.own.total", "size", formatFileSize(m_export.own->bytes), "limit",
              formatFileSize(m_export.own->limit)
          );
        }
        buttons.push_back({
            .text = i18n::tr("settings.setup.import.done"),
            .primary = true,
            .onClick = [this] { showView(View::Parts, m_viewPart); },
            .out = &m_defaultButton,
        });
        break;
      }
      if (m_sheet == Sheet::Folder) {
        addFolderButtons(buttons, closeLater);
        break;
      }
      if (m_export.chosen.has_value()) {
        note = i18n::tr("settings.setup.export.size", "size", formatFileSize(m_export.chosen->bytes));
      }
      buttons.push_back({.text = i18n::tr("common.actions.cancel"), .onClick = closeLater});
      buttons.push_back({
          .text = i18n::tr("settings.setup.export.action"),
          .primary = true,
          .enabled = m_export.all.has_value() && !m_export.parts.empty()
              && (!m_export.parts.contains(setup::Part::Files) || ownOverLimit().empty()),
          .busy = m_export.writing || m_busy,
          .onClick = [this] { chooseExportFile(); },
          .out = &m_defaultButton,
      });
      break;
    case Sheet::Import: {
      if (m_view != View::Parts) {
        if (m_view == View::Own) {
          note = i18n::tr("settings.setup.own.undo-note");
        }
        buttons.push_back({
            .text = i18n::tr("settings.setup.import.done"),
            .primary = true,
            .onClick = [this] { showView(View::Parts, m_viewPart); },
            .out = &m_defaultButton,
        });
        break;
      }
      const setup::Ready* ready = readyState();
      const bool applying = std::holds_alternative<setup::Applying>(m_import.state());
      note = i18n::tr(installing() ? "settings.setup.import.wait-for-apps" : "settings.setup.import.undo-note");
      buttons.push_back({
          .text = i18n::tr("common.actions.cancel"),
          .enabled = !applying,
          .onClick = closeLater,
      });
      buttons.push_back({
          .text = i18n::tr("settings.setup.import.action"),
          .primary = true,
          .enabled = ready != nullptr && ready->canApply() && !installing(),
          .busy = applying || (ready != nullptr && ready->refreshing && m_busy),
          .onClick = [this] { applyImport(); },
          .out = &m_defaultButton,
      });
      break;
    }
    case Sheet::None:
      return nullptr;
    }
    return makeSetupFooter(scale, std::move(note), std::move(buttons));
  }

} // namespace settings

void SettingsWindow::onSetupStepsChanged() {
  if (showsSetupSteps()) {
    requestContentRebuild();
  }
  if (m_setup != nullptr) {
    m_setup->stepsChanged();
  }
}

void SettingsWindow::onSetupAnswered(bool kept) {
  if (m_setup != nullptr) {
    m_setup->setupAnswered(kept);
  }
}

void SettingsWindow::addSetupContent(float scale) {
  if (!settings::settingsPageHasPart(m_selectedSection, "your-setup")) {
    if (m_setup != nullptr) {
      m_setup->pageHidden();
    }
    return;
  }
  if (m_buildPart != "your-setup") {
    return;
  }
  if (m_config == nullptr) {
    return;
  }
  if (m_setup == nullptr) {
    m_setup = std::make_shared<settings::SetupController>(settings::SetupController::Host{
        .modals = &m_modalHost,
        .scale = [this] { return uiScale(); },
        .renderer = [this]() -> Renderer* {
          return m_surface != nullptr ? &m_surface->renderTarget().renderer() : nullptr;
        },
        .rebuildPage =
            [this] {
              if (isOpen()) {
                requestContentRebuild();
              }
            },
        .openPage = [this](const std::string& page) { navigateTo(page); },
        .dismissSelectDropdown = [this] { dismissOpenSelectDropdown(); },
        .registry = [this]() -> const std::vector<settings::SettingEntry>& { return m_settingsRegistry; },
        .config = [this]() -> const Config& { return m_config->config(); },
        .wallpaper = [this] { return wallpaperChoices(*m_config).getDefaultWallpaperPath(); },
        .actions = [this]() -> std::span<const CompositorAction> {
          if (m_compositorSettings == nullptr) {
            return {};
          }
          return m_compositorSettings->actions();
        },
        .folder = m_setupFolder,
        .steps = m_setupSteps,
    });
  }
  m_setup->addContent(*m_contentContainer, scale);
}
