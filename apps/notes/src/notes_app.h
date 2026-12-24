#pragma once

#include "app/desk_app.h"

#include <chrono>
#include <memory>
#include <string>
#include <vector>

class LinkShare;

namespace notes {

  class Library;
  class NotesWindow;
  struct Catalogue;

  // One window over one Notes folder.
  class NotesApp final : public DeskApp {
  public:
    static constexpr const char* kAppId = "dev.andromeda.Notes";

    NotesApp();
    ~NotesApp() override;

  protected:
    void startup() override;
    void shutdown() override;
    void open(const std::vector<std::string>& uris, const std::string& activationToken) override;
    [[nodiscard]] AppWindow& createWindow() override;
    void windowClosed(AppWindow& window) override;

  private:
    void addCommands();
    void listShown();

    std::chrono::steady_clock::time_point m_started = std::chrono::steady_clock::now();
    bool m_listLogged = false;
    std::unique_ptr<LinkShare> m_linkShare;
    std::shared_ptr<const Catalogue> m_catalogue;
    std::unique_ptr<NotesWindow> m_view;
    std::unique_ptr<Library> m_library;
  };

} // namespace notes
