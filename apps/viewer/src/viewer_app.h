#pragma once

#include "app/desk_app.h"
#include "core/files/directory_watcher.h"
#include "core/files/file_watcher.h"
#include "page_text.h"

#include <filesystem>
#include <map>
#include <memory>

class LinkShare;

namespace desk {
  class FileChooser;
  class PrintDialog;
}

namespace viewer {

  class ViewerTabs;
  class ViewerWindow;

  // andromeda-viewer: one process (DeskApp single instance); an opened file becomes a tab of the active window.
  class ViewerApp final : public DeskApp {
  public:
    static constexpr const char* kAppId = "dev.andromeda.Viewer";
    static constexpr const char* kOfficeId = "dev.andromeda.Office";
    ViewerApp();
    ~ViewerApp() override;

  protected:
    void startup() override;
    void activate(const std::string& activationToken) override;
    void open(const std::vector<std::string>& uris, const std::string& activationToken) override;
    // "search" with one string: searches the active window (the same path as typing in its search field).
    void action(const std::string& name, const std::vector<std::string>& parameter, const std::string& token) override;
    AppWindow& createWindow() override;
    void windowClosed(AppWindow& window) override;

  private:
    void addCommands();
    [[nodiscard]] ViewerWindow* active() const;
    [[nodiscard]] ViewerTabs* activeTabs() const;
    void chooseFile();
    void chooseScans(); // a folder of them
    [[nodiscard]] desk::FileChooser* chooser(); // null without a session bus
    // `office`: a window that has to be made for them is one of Office.
    bool openPaths(AppWindow* target, const std::vector<std::filesystem::path>& paths, const std::string& token, bool office = false);
    // Office is the Viewer under a name and a sign of its own (dev.andromeda.Office.desktop): its windows start with a
    // page to start from, and show every tool of a Word file.
    AppWindow& makeWindow(bool office);
    [[nodiscard]] AppWindow* windowOf(bool office) const; // the one in use, else another; null when there is none
    void show(bool office, const std::string& token);
    void newDocument(AppWindow& window);

    std::unique_ptr<desk::FileChooser> m_chooser;
    std::unique_ptr<desk::PrintDialog> m_printDialog; // outlives the windows: their print calls point at it
    std::unique_ptr<LinkShare> m_linkShare; // null without a session bus
    // Text in pictures, shared by every document; before the windows, whose readers use it.
    std::unique_ptr<picture_text::Client> m_textClient;
    std::unique_ptr<shell_text::Client> m_shell;
    std::unique_ptr<SpeechClient> m_speech;
    std::unique_ptr<picture_text::SettingsFollower> m_textSettings;
    TextShared m_text;
    DirectoryWatcher m_dirs; // the folders of the open files; before the windows, whose documents watch them
    FileWatcher m_files{m_dirs};

    std::map<AppWindow*, std::unique_ptr<ViewerTabs>> m_windows;
  };

} // namespace viewer
