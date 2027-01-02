#pragma once

#include "reading_list.h"
#include "render/core/thumbnail_pipeline.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

class AppWindow;
class Box;
class Image;
class InputArea;
class Node;
class StateStore;

namespace viewer {

  // What a window without a document shows once there is something to go back to: the covers of the last documents, each
  // opening on the page it was left at.
  class KeepReading {
  public:
    KeepReading(AppWindow& window, StateStore& state, std::function<void(const std::filesystem::path&)> open);
    ~KeepReading();
    KeepReading(const KeepReading&) = delete;
    KeepReading& operator=(const KeepReading&) = delete;

    // Null when there is nothing to go back to.
    [[nodiscard]] std::unique_ptr<Node> build(float width, float height);
    // The start page of Office (start_page.cpp): what a new document starts from, then the last documents in rows, and the
    // sidebar with the kinds.
    [[nodiscard]] std::unique_ptr<Node> buildStart(float width, float height);
    [[nodiscard]] std::unique_ptr<Node> buildStartSidebar(float width);
    std::function<void(const std::filesystem::path& from)> openNew; // a new document from this one
    // The nodes of the last build are gone.
    void detach();

  private:
    struct Cover {
      ReadingEntry entry;
      bool fresh = false;      // a new document starts from it
      float width = 0.0F;      // the most its card may take, scaled
      float height = 0.0F;
      float left = 0.0F;       // where that is in its area
      float top = 0.0F;
      bool centered = false;   // the card stands in the middle of it, else at its edge and its foot
      Box* back = nullptr;     // behind all of it: shows the pointer and the keyboard in place of the ring
      Node* card = nullptr;
      Box* paper = nullptr;
      Box* ring = nullptr;
      Image* picture = nullptr;
      Node* line = nullptr;
      bool hovered = false;
      bool focused = false;
    };
    enum class Kind : std::uint8_t { All, Documents, Pdfs };
    [[nodiscard]] std::vector<ReadingEntry> remembered() const;
    // Asks the disk which documents are gone, away from the window, and builds again when that changed.
    void lookForGone();
    [[nodiscard]] std::unique_ptr<Node> buildCover(std::size_t index, float labelWidth);
    // What takes the pointer and the keys for a cover, and its card: the paper, the picture and the ring.
    [[nodiscard]] std::unique_ptr<InputArea> coverArea(std::size_t index, float width, float height, std::string name, std::string about);
    [[nodiscard]] std::unique_ptr<Node> coverCard(Cover& cover, float radius) const;
    [[nodiscard]] std::unique_ptr<Node> buildNew(std::size_t index, float width, const std::string& title, const std::string& note);
    [[nodiscard]] std::unique_ptr<Node> buildRow(std::size_t index, float width);
    // The card takes the page's own shape and stands on the shelf line.
    void place(Cover& cover, float aspect);
    void mark(const Cover& cover);
    void loadCovers();
    void openMenu(const std::string& key, float sceneX, float sceneY);
    void forget(const std::optional<std::string>& key); // none: all of them

    AppWindow& m_window;
    StateStore& m_state;
    std::function<void(const std::filesystem::path&)> m_open;
    std::vector<Cover> m_covers;
    Kind m_kind = Kind::All; // the rows of the start page
    // By path; one without pixels has no picture.
    std::map<std::string, std::optional<thumbnail_pipeline::Pixels>> m_pictures;
    bool m_loading = false;
    std::set<std::filesystem::path> m_gone; // as far as the disk has answered
    bool m_looking = false;
    bool m_looked = false;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace viewer
