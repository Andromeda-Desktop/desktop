#pragma once

#include "compositors/settings_control.h"
#include "core/timer_manager.h"
#include "shell/settings/settings_registry.h"
#include "shell/settings/settings_sheet_modal.h"
#include "shell/setup/setup_client.h"
#include "shell/setup/setup_import_model.h"

#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

struct Config;
class Button;
class Flex;
class Renderer;

namespace setup {
  class Folder;
  class Steps;
}

namespace settings {

  class SettingsModalHost;
  struct SetupFooterButton;

  // The runs and state of the Your Setup page, its export and import sheets and their alerts.
  class SetupController {
  public:
    struct Host {
      SettingsModalHost* modals = nullptr;
      std::function<float()> scale;
      std::function<Renderer*()> renderer;
      std::function<void()> rebuildPage;
      std::function<void(const std::string&)> openPage;
      std::function<void()> dismissSelectDropdown;
      std::function<const std::vector<SettingEntry>&()> registry;
      std::function<const Config&()> config;
      std::function<std::string()> wallpaper;
      std::function<std::span<const CompositorAction>()> actions; // the compositor's own, for their names
      setup::Folder* folder = nullptr;                            // the kept folder; null: none is shown or taken
      setup::Steps* steps = nullptr;                              // what runs after a setup is kept
    };

    explicit SetupController(Host host);
    ~SetupController();
    SetupController(const SetupController&) = delete;
    SetupController& operator=(const SetupController&) = delete;

    void addContent(Flex& content, float scale);
    // Another page is shown: nothing is kept or asked for.
    void pageHidden();
    // The setups on disk may have changed.
    void setupsChanged();
    void rebuildSheet();
    // What runs after a setup was kept has changed: an import waits while apps are installed.
    void stepsChanged();
    // The applied setup was kept, or undone.
    void setupAnswered(bool kept);
    // Asks for a setup file, or for a setup folder, and opens the import sheet for it.
    void chooseImportFile(bool folder = false);

  private:
    struct Export {
      std::set<setup::Part> parts;
      std::optional<setup::ExportPreview> all;    // every part, for the rows
      std::optional<setup::ExportPreview> chosen; // the switched-on parts, for the size and what stays here
      bool leftOutOpen = false;
      bool writing = false;
      std::optional<setup::OwnList> own;              // your own files
      std::optional<setup::ExportPreview> ownPreview; // what of them an export leaves here
      bool ownStaysOpen = false;                      // the list on the sheet's first page
      bool ownListStaysOpen = false;                  // and the one under the list of your own files
      bool changingOwn = false;
    };
    enum class Sheet : std::uint8_t { None, Export, Import, Folder };
    enum class View : std::uint8_t { Parts, Changes, Commands, Own, Held };

    // What a new export or folder starts with.
    static constexpr std::array<setup::Part, 5> kStartParts{
        setup::Part::Look, setup::Part::Desktop, setup::Part::Input, setup::Part::App, setup::Part::Apps
    };

    // The Folder section, its sheet and its questions (settings_window_setup_folder.cpp).
    void addFolderSection(Flex& content, float scale);
    void chooseFolder();
    void openFolderSheet(std::filesystem::path folder);
    void populateFolder(Flex& body);
    void addFolderButtons(std::vector<SetupFooterButton>& buttons, std::function<void()> cancel);
    void turnOnFolder();
    void turnOffFolder();
    void askKeepMine();
    void takeKeptFolder();
    void folderFailed(const setup::Error& error);

    void openExport();
    void previewExportRows();
    void previewExportSize();
    void listOwnFiles();
    void previewOwnFiles();
    void showPreviewError(const setup::Error& error);
    [[nodiscard]] std::string ownOverLimit() const;
    void chooseOwnFiles(bool folder);
    void changeOwnFiles(const std::function<void(setup::Client::Done<void>)>& change);
    void populateOwnList(Flex& body);
    // What an export takes of the apps or of the system, and what of it cannot be read.
    void populateExportList(Flex& body, setup::Part part);
    void populateOwnEntries(Flex& body, const setup::Ready& ready);
    void chooseExportFile();
    void writeExport(const std::filesystem::path& target);
    void openImport(std::filesystem::path source);
    void previewImport(LatestRequest::Ticket ticket, setup::Mode mode);
    void importPreviewed();
    void applyImport();
    void askRestore(const setup::Entry& entry);
    void restore(std::int64_t number);
    void restored(const setup::Restored& report);
    void reportRestore(const setup::Restored& report);
    [[nodiscard]] bool installing() const;

    // The sheet lists what an export takes: the export's and the kept folder's.
    [[nodiscard]] bool listsExportParts() const noexcept {
      return m_sheet == Sheet::Export || m_sheet == Sheet::Folder;
    }
    void openSheet(Sheet sheet, std::string title);
    void closeSheet();
    void sheetClosed();
    void showView(View view, setup::Part part);
    void waitForAnswer();
    void answered();
    void populateBody(Flex& body);
    [[nodiscard]] std::unique_ptr<Node> buildFooter();
    void populateExport(Flex& body);
    void populateImport(Flex& body);
    void populateReady(Flex& body, const setup::Ready& ready);
    void populateCommands(Flex& body, const setup::Ready& ready);
    void populateApps(Flex& body, const setup::Ready& ready);
    [[nodiscard]] const setup::Ready* readyState() const;

    // The last button is the default one; `dismissed` runs when the alert closes without a button.
    void alert(
        std::string title, std::string body, std::vector<std::pair<std::string, std::function<void()>>> buttons,
        std::function<void()> dismissed = {}
    );

    Host m_host;
    setup::Client m_client;
    SettingsSheetModal m_sheetModal;
    Sheet m_sheet = Sheet::None;

    std::vector<setup::Entry> m_entries;
    std::string m_listError; // why there is no list
    bool m_listStale = true;
    std::optional<setup::Restored> m_restoreReport; // said once the restored setup is kept

    Export m_export;
    setup::ImportModel m_import;
    std::filesystem::path m_source;
    std::filesystem::path m_pictures;     // the dry run's wallpaper; removed when the sheet closes
    std::filesystem::path m_folderChoice; // what the folder sheet would keep
    bool m_hearsFolder = false;
    View m_view = View::Parts;
    setup::Part m_viewPart = setup::Part::Look;
    bool m_misfitOpen = false;
    std::set<std::string> m_openEntries; // Command::key() of the own entries whose files are listed

    Timer m_busyTimer;
    bool m_busy = false; // an answer has taken long enough to say so
    Button* m_defaultButton = nullptr;
    std::shared_ptr<void> m_alive = std::make_shared<char>();
  };

} // namespace settings
