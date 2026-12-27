#pragma once

#include "helper_client.h"
#include "page_order.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class AppLoop;
class AppWindow;
class Node;
namespace desk {
  class FileChooser;
}

namespace viewer {

  class PictureNode;

  // The popover that makes several files of one document: it lists each file it will write, with its name, its first page
  // and which pages go in. They land in a new folder beside the document; the document itself stays as it is.
  class PageSplit {
  public:
    struct Chapter {
      std::string title;
      std::size_t page = 0;
    };
    struct Host {
      AppWindow* window = nullptr;
      std::function<preview::HelperClient*()> helper;
      std::function<std::size_t()> count;
      std::function<std::vector<std::size_t>()> chosen;
      std::function<std::vector<Chapter>()> chapters;
      std::function<desk::FileChooser*()> chooser;
      std::function<void(std::string text, std::string action, std::function<void()> run)> toast;
      std::filesystem::path path;
    };
    explicit PageSplit(Host host);

    void open(const Node* anchor);

  private:
    enum class Way : std::uint8_t { Each, Some, Chapters, Size, Chosen };
    struct Part {
      PageRange pages;
      std::string name; // without its extension
      std::uint32_t bytes = 0; // when it is cut by size
    };
    struct Picture {
      std::vector<std::uint8_t> pixels;
      std::uint32_t width = 0;
      std::uint32_t height = 0;
    };
    [[nodiscard]] std::unique_ptr<Node> build(float s);
    [[nodiscard]] std::unique_ptr<Node> buildList(float s);
    void plan(); // m_parts, after the way
    void askParts(); // where the document is cut by size: only the helper can tell
    void rebuild();
    void askPictures();
    void pickFolder();
    void save();

    Host m_host;
    Way m_way = Way::Each;
    std::vector<Way> m_ways; // those this document has
    int m_each = 2;
    int m_most = 10; // MB
    bool m_cutting = false; // the answer is on its way
    std::uint64_t m_cut = 0;
    std::vector<Part> m_parts;
    std::filesystem::path m_folder; // the new folder goes in there; empty when it has to be picked
    std::map<std::size_t, Picture> m_pictures;     // by page, while the popover is open
    std::map<std::size_t, PictureNode*> m_shown;   // of the content that shows
    bool m_open = false;
    std::uint64_t m_asked = 0;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace viewer
