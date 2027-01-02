#pragma once

#include "core/timer_manager.h"
#include "document_model.h"
#include "helper_client.h"
#include "image_loader.h"
#include "page_extras.h"
#include "page_grid.h"
#include "page_split.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class AppLoop;
class AppWindow;
class Button;
class Flex;
class Input;
class Node;
class Renderer;
struct KeyboardEvent;
namespace desk {
  class FileChooser;
}

namespace viewer {

  // Another PDF that is open, with its changes.
  struct OpenPdf {
    std::string name;
    std::filesystem::path path;
    // Gives it not locked; null when that failed.
    std::function<void(std::function<void(std::shared_ptr<preview::SharedFd>)>)> copy;
  };

  // The document as a grid of its pages: they move, turn, go, double, become a file of their own, and those of another
  // file come in from the sidebar or from the Files app. The helper makes each change; the window tells what came of it.
  class PagesView {
  public:
    struct Host {
      AppLoop* loop = nullptr;
      AppWindow* window = nullptr;
      std::function<preview::HelperClient*()> helper; // of the document
      std::function<PageSize(std::size_t page)> size; // in points, as the file has it
      // The pages change; `done` gets the id of the reply.
      std::function<void(preview::HelperMsg msg, std::vector<std::uint8_t> body, std::shared_ptr<preview::SharedFd> fd,
                         std::function<void(std::uint32_t id)> done, std::function<void()> refused)>
          change;
      std::function<void(std::size_t page)> read; // to the page as it is read
      std::function<void()> bars;                 // what they say changed
      std::function<void()> sidebar;              // builds it again
      std::function<void(std::string text, std::string action, std::function<void()> run)> toast;
      std::function<ColorSpec()> paper;
      std::function<std::vector<OpenPdf>()> others;
      std::function<desk::FileChooser*()> chooser;
      std::function<std::vector<PageSplit::Chapter>()> chapters;
      std::function<void(std::vector<std::size_t> pages)> clean; // makes clean pages of scans; empty: stops that
      std::function<std::string()> cleaning;                     // how far that is, or nothing
      std::filesystem::path path;
    };
    explicit PagesView(Host host);
    ~PagesView();
    PagesView(const PagesView&) = delete;
    PagesView& operator=(const PagesView&) = delete;

    void start(std::size_t count, std::size_t page); // `page`: in view until now
    [[nodiscard]] PagePictures& pictures() noexcept { return m_grid.pictures(); }
    [[nodiscard]] std::unique_ptr<Node> build(Renderer& renderer, float width, float height, float below);
    [[nodiscard]] std::unique_ptr<Node> buildSidebar(float width);
    void forget();
    void forgetSidebar();
    // The tools for the chosen pages, into the bar.
    void addTools(Flex& bar, bool wide);
    void addSizes(Flex& bar);
    [[nodiscard]] bool onKey(const KeyboardEvent& event);
    [[nodiscard]] std::size_t current() const { return m_grid.current(); }
    void stand(std::size_t page) { m_grid.setCurrent(page); }
    void chooseAll() { m_grid.chooseAll(); }
    void resize(int steps); // larger or smaller pictures
    void moved(const std::vector<std::uint32_t>& was, const std::vector<std::size_t>& redraw, const std::vector<std::size_t>& resized);

    void turn(int quarters);
    void takeOut();
    void twice();
    void blank();
    void ownFile();
    void pickSource();
    void choose(const std::vector<std::size_t>& pages) { m_grid.choose(pages); }
    void move(std::size_t gap); // the chosen pages there
    void menu(float x, float y, bool grid = true); // for the chosen pages; `grid`: over this view
    void split(); // opens the popover for that
    void numbers();   // and those of the bar above: what stands at the edges of the pages
    void watermark();
    void sizes(); // opens the panel for the size of the pages
    void clean(); // the chosen pages, or all of them
    // Scans are among the pages. True when that is news.
    bool setScans(bool some) { return std::exchange(m_scans, some) != some; }
    // Files from another app over the pages, or dropped there: the whole of each goes in. False: not over them.
    bool aimFiles(float sceneX, float sceneY);
    bool dropFiles(const std::vector<std::filesystem::path>& paths, float sceneX, float sceneY);
    void endAim() { m_grid.endAim(); }

  private:
    // The file in the sidebar.
    struct Source {
      enum class State : std::uint8_t { None, Loading, Locked, Ready, Failed };
      State state = State::None;
      std::string name;
      std::filesystem::path path;
      std::shared_ptr<preview::SharedFd> copy; // the open document it is, with its changes
      std::unique_ptr<preview::HelperClient> helper;
      std::vector<PageSize> sizes;
    };
    // Pages that are chosen once the document has them.
    struct Coming {
      std::size_t first = 0;
      std::size_t count = 0;
      std::size_t all = 0; // pages of the document by then
    };
    void arrange(const Order& order, std::optional<Coming> choose = std::nullopt);
    void drag(PageGrid::Drag phase, float x, float y, bool ours);
    [[nodiscard]] std::size_t afterChosen() const; // the gap after the last chosen page, or the end
    void put(std::shared_ptr<preview::SharedFd> pdf, std::size_t gap, std::function<void()> refused);
    void addFiles(const std::vector<std::filesystem::path>& paths, std::size_t gap);
    void putNext();
    void putFile(const std::filesystem::path& path);
    void putPicture(const std::filesystem::path& path, std::function<void(std::uint32_t)> done, std::function<void()> refused);
    preview::ImageDecoder m_pictures;

    void chooseSource();
    void openSource(std::string name, std::filesystem::path path, std::shared_ptr<preview::SharedFd> copy);
    void askSource(const std::string& password);
    void askSizes(std::size_t first, std::size_t count);
    void closeSource();
    void addFromSource(std::size_t gap);

    Host m_host;
    PageGrid m_grid;
    PageGrid m_other;
    PageExtras m_extras;
    PageSplit m_split;
    Source m_source;
    std::optional<Coming> m_coming;
    int m_offered = 0; // changes until the message that offers to undo one is out of date
    std::vector<std::filesystem::path> m_files; // dropped, still to go in
    std::size_t m_filesAt = 0;
    std::size_t m_filesIn = 0;     // pages of them that are in
    std::size_t m_filesBefore = 0; // pages of the document without them
    bool m_scans = false;
    Button* m_splitButton = nullptr;
    Button* m_numbersButton = nullptr;
    Button* m_watermarkButton = nullptr;
    Button* m_sizeButton = nullptr;
    Timer m_openTimer;
    Button* m_sourceButton = nullptr;
    Button* m_addButton = nullptr;
    Input* m_password = nullptr;
    bool m_wrong = false; // the password
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace viewer
