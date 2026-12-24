#pragma once

#include "core/latest_request.h"
#include "library.h"
#include "note_hub.h"
#include "page.h"
#include "page_files.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <string>

class AppWindow;
class Display;
class Label;
class Node;

namespace notes {

  // The small window kept on top: one page, without sidebar or list.
  class PinWindow final : public NoteHub::Host {
  public:
    // `hour24` is the desktop's clock and `reminds` its reminder setting, both read at each build; `close` closes
    // this window as its user does.
    PinWindow(AppWindow& window, Display& display, NoteHub& hub, std::function<bool()> hour24,
              std::function<bool()> reminds, std::function<void()> close);
    ~PinWindow();
    PinWindow(const PinWindow&) = delete;
    PinWindow& operator=(const PinWindow&) = delete;

    void show(const std::filesystem::path& note);
    void setCatalogue(std::shared_ptr<const Catalogue> catalogue);
    // The note it shows, or is reading; empty when there is none.
    [[nodiscard]] std::filesystem::path note() const;
    // The note's file has another name or place since it was last asked.
    void setMoved(std::function<void(const std::filesystem::path&)> moved) { m_moved = std::move(moved); }

    [[nodiscard]] Page& page() override { return m_page; }
    [[nodiscard]] AppWindow& window() override { return m_window; }
    void failed(const char* key) override;
    void settled() override;

  private:
    [[nodiscard]] std::unique_ptr<Node> build(float width, float height);
    void arrange(float width, float height);
    void refreshFooter();
    void closeSoon();

    AppWindow& m_window;
    Display& m_display;
    NoteHub& m_hub;
    std::function<bool()> m_hour24;
    std::function<bool()> m_reminds;
    std::function<void()> m_close;
    std::function<void(const std::filesystem::path&)> m_moved;
    Page m_page;
    PageDrop m_drop;
    std::shared_ptr<const Catalogue> m_catalogue = std::make_shared<Catalogue>();
    std::filesystem::path m_note;  // as last shown
    std::filesystem::path m_asked; // being read
    LatestRequest m_load;
    std::string m_failure;

    Node* m_root = nullptr;
    Node* m_head = nullptr;
    Node* m_pageNode = nullptr;
    Label* m_footer = nullptr;

    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };

} // namespace notes
