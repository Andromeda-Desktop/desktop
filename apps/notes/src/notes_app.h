#pragma once

#include "app/desk_app.h"

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

class LinkShare;

namespace notes {

  class Library;
  class NoteHub;
  class NotesWindow;
  class PinWindow;
  struct Catalogue;

  // The main window over one Notes folder, and the small one kept on top.
  class NotesApp final : public DeskApp {
  public:
    static constexpr const char* kAppId = "dev.andromeda.Notes";

    NotesApp();
    ~NotesApp() override;

  protected:
    void startup() override;
    void shutdown() override;
    void activate(const std::string& activationToken) override;
    void open(const std::vector<std::string>& uris, const std::string& activationToken) override;
    [[nodiscard]] AppWindow& createWindow() override;
    void windowClosed(AppWindow& window) override;

  private:
    void addCommands();
    void listShown();
    void keepOnTop(const std::filesystem::path& note);
    // The note the small window holds, for the next start; empty when the user closed it.
    void rememberPinned(const std::filesystem::path& note);

    std::chrono::steady_clock::time_point m_started = std::chrono::steady_clock::now();
    bool m_listLogged = false;
    bool m_exiting = false;
    std::filesystem::path m_restorePin;
    std::unique_ptr<LinkShare> m_linkShare;
    std::shared_ptr<const Catalogue> m_catalogue;
    std::unique_ptr<Library> m_library;
    std::unique_ptr<NoteHub> m_hub;
    std::unique_ptr<NotesWindow> m_view;
    std::unique_ptr<PinWindow> m_pin;
  };

} // namespace notes
