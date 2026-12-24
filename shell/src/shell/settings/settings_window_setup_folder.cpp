#include "design_tokens.h"
#include "i18n/i18n.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_content_setup.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_window_setup.h"
#include "shell/setup/setup_folder.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/controls/toggle.h"
#include "ui/dialogs/file_dialog.h"
#include "ui/style.h"

#include <cstdlib>

namespace settings {
  namespace {

    // The home folder as "~".
    std::unique_ptr<Node> pathValue(const std::filesystem::path& folder, float scale) {
      std::string text = folder.string();
      if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
        const std::filesystem::path below = folder.lexically_relative(home);
        if (!below.empty() && *below.begin() != "..") {
          text = below == "." ? "~" : "~/" + below.string();
        }
      }
      return ui::label({
          .text = std::move(text),
          .fontSize = Style::fontSizeBody * scale,
          .color = colorSpecFromRole(ColorRole::Label2),
          .maxLines = 1,
          .textAlign = TextAlign::End,
          .ellipsize = TextEllipsize::Middle,
          .flexGrow = 1.0F,
      });
    }

    // A sentence in a row of the card, behind a warning symbol; it wraps where a title would be cut.
    std::unique_ptr<Flex> warningRow(std::string text, float scale) {
      auto row = page_rows::row(scale);
      row->setGap(Tokens::spaceP8 * scale);
      row->setPadding(Tokens::spaceP4 * scale, 0.0F);
      row->addChild(page_rows::symbol("alert-triangle", Tokens::sizeSymbol * scale, ColorRole::Warning));
      row->addChild(
          ui::label({
              .text = std::move(text),
              .fontSize = Tokens::typeBody.size * scale,
              .color = colorSpecFromRole(ColorRole::Label1),
              .maxLines = 6,
              .flexGrow = 1.0F,
          })
      );
      return row;
    }

  } // namespace

  void SetupController::addFolderSection(Flex& content, float scale) {
    if (m_host.folder == nullptr) {
      return;
    }
    setup::Folder& folder = *m_host.folder;
    m_hearsFolder = true;
    folder.setChanged([this] { m_host.rebuildPage(); });
    folder.shown();

    Flex* card = page_rows::addSection(content, i18n::tr("settings.setup.folder.title"), nullptr, scale);
    Flex* keep = page_rows::addTwoLineRow(
        *card, "folder", i18n::tr("settings.setup.folder.keep"), i18n::tr("settings.setup.folder.keep-body"), scale
    );
    keep->addChild(
        ui::toggle({
            .checked = folder.kept(),
            .scale = scale,
            .onChange = [this](bool on) {
              if (on) {
                chooseFolder();
              } else {
                turnOffFolder();
              }
              // The switch follows the folder, not the click.
              m_host.rebuildPage();
            },
        })
    );

    if (folder.kept()) {
      const setup::FolderStatus& status = folder.status();
      auto location = page_rows::labelRow({}, i18n::tr("settings.setup.folder.location"), scale);
      if (status.path.has_value()) {
        location->addChild(pathValue(*status.path, scale));
      } else {
        location->addChild(page_rows::valueText("—", scale));
      }
      location->addChild(setupRowButton(i18n::tr("settings.setup.folder.change"), scale, [this] { chooseFolder(); }));
      card->addChild(std::move(location));
    }

    const std::optional<setup::Folder::Trouble>& trouble = folder.problem();
    const bool missing = trouble.has_value() && trouble->kind == setup::FolderProblem::Missing;
    const bool newer = trouble.has_value() && trouble->kind == setup::FolderProblem::Newer;
    // A missing or newer folder has nothing to review.
    if (!folder.status().outside.empty() && !missing && !newer) {
      auto row = warningRow(i18n::tr("settings.setup.folder.changed"), scale);
      row->addChild(setupRowButton(i18n::tr("settings.setup.folder.review"), scale, [this] {
        if (const auto& path = m_host.folder->status().path) {
          openImport(*path);
        }
      }));
      row->addChild(setupRowButton(i18n::tr("settings.setup.folder.keep-mine"), scale, [this] { askKeepMine(); }));
      card->addChild(std::move(row));
    }
    if (trouble.has_value()) {
      auto row = warningRow(setup::Folder::problemText(*trouble), scale);
      if (newer && m_host.openPage) {
        row->addChild(setupRowButton(i18n::tr("settings.setup.folder.update"), scale, [this] {
          m_host.openPage("software-update");
        }));
      }
      if (missing) {
        row->addChild(setupRowButton(i18n::tr("settings.setup.folder.choose-again"), scale, [this] {
          chooseFolder();
        }));
      }
      card->addChild(std::move(row));
    }
    addSettingsRowSeparators(*card, scale);
    page_rows::addFootnote(*card, i18n::tr("settings.setup.folder.note"), scale);
  }

  void SetupController::chooseFolder() {
    FileDialogOptions options;
    options.mode = FileDialogMode::SelectFolder;
    options.title = i18n::tr("settings.setup.folder.title");
    options.chooseFolderLabel = i18n::tr("settings.setup.import.choose-folder");
    const bool opened = FileDialog::open(std::move(options), [this](std::optional<std::filesystem::path> folder) {
      if (!folder.has_value()) {
        return;
      }
      if (m_sheet == Sheet::Folder) {
        m_folderChoice = std::move(*folder);
        m_sheetModal.clearStatusMessage();
        rebuildSheet();
      } else {
        openFolderSheet(std::move(*folder));
      }
    });
    if (!opened) {
      alert(
          i18n::tr("settings.setup.folder.failed-title"), i18n::tr("settings.setup.errors.no-dialog"),
          {{i18n::tr("settings.setup.alerts.close"), {}}}
      );
    }
  }

  void SetupController::openFolderSheet(std::filesystem::path folder) {
    m_folderChoice = std::move(folder);
    m_export = {};
    const std::set<setup::Part>& kept = m_host.folder->status().parts;
    m_export.parts = kept.empty() ? std::set<setup::Part>(kStartParts.begin(), kStartParts.end()) : kept;
    openSheet(Sheet::Folder, i18n::tr("settings.setup.folder.keep"));
    previewExportRows();
    listOwnFiles();
  }

  void SetupController::populateFolder(Flex& body) {
    const float scale = m_host.scale();
    Flex& card = addSetupCard(body, scale);
    auto location = page_rows::labelRow({}, i18n::tr("settings.setup.folder.location"), scale);
    location->addChild(pathValue(m_folderChoice, scale));
    location->addChild(setupRowButton(i18n::tr("settings.setup.folder.change"), scale, [this] { chooseFolder(); }));
    card.addChild(std::move(location));
    // What the folder keeps is chosen from the export sheet's list.
    populateExport(body);
  }

  void SetupController::addFolderButtons(std::vector<SetupFooterButton>& buttons, std::function<void()> cancel) {
    buttons.push_back({.text = i18n::tr("common.actions.cancel"), .onClick = std::move(cancel)});
    buttons.push_back({
        .text = i18n::tr("settings.setup.folder.turn-on"),
        .primary = true,
        .enabled = m_export.all.has_value() && !m_export.parts.empty(),
        .busy = m_export.writing || m_busy,
        .onClick = [this] { turnOnFolder(); },
        .out = &m_defaultButton,
    });
  }

  void SetupController::turnOnFolder() {
    m_export.writing = true;
    m_sheetModal.clearStatusMessage();
    rebuildSheet();
    // The folder outlives this page.
    m_host.folder->set(
        m_folderChoice, m_export.parts, [this, alive = std::weak_ptr<void>(m_alive)](setup::Result<bool> result) {
          if (alive.expired() || m_sheet != Sheet::Folder) {
            return;
          }
          m_export.writing = false;
          if (result.has_value()) {
            closeSheet();
          } else {
            m_sheetModal.setStatusMessage(setup::errorText(result.error()), true);
            rebuildSheet();
          }
        }
    );
  }

  void SetupController::turnOffFolder() {
    m_host.folder->off([this, alive = std::weak_ptr<void>(m_alive)](setup::Result<void> result) {
      if (!alive.expired() && !result.has_value()) {
        folderFailed(result.error());
      }
    });
  }

  void SetupController::askKeepMine() {
    alert(
        i18n::tr("settings.setup.folder.keep-mine-title"), i18n::tr("settings.setup.folder.keep-mine-body"),
        {{i18n::tr("common.actions.cancel"), {}},
         {i18n::tr("settings.setup.folder.keep-mine"), [this] {
            m_host.folder->keepMine([this, alive = std::weak_ptr<void>(m_alive)](setup::Result<setup::Wrote> wrote) {
              if (!alive.expired() && !wrote.has_value()) {
                folderFailed(wrote.error());
              }
            });
          }}}
    );
  }

  void SetupController::takeKeptFolder() {
    if (m_host.folder == nullptr) {
      return;
    }
    const std::optional<std::filesystem::path>& kept = m_host.folder->status().path;
    std::error_code error;
    if (kept.has_value() && std::filesystem::equivalent(m_source, *kept, error)) {
      // What goes wrong stays with the folder, which the section shows.
      m_host.folder->take([](const setup::Result<void>&) {});
    }
  }

  void SetupController::folderFailed(const setup::Error& error) {
    alert(
        i18n::tr("settings.setup.folder.failed-title"), setup::errorText(error),
        {{i18n::tr("settings.setup.alerts.close"), {}}}
    );
  }

} // namespace settings
