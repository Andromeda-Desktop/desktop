#pragma once

#include "reading_list.h"
#include "render/core/thumbnail_pipeline.h"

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
    // The nodes of the last build are gone.
    void detach();

  private:
    struct Cover {
      ReadingEntry entry;
      Node* card = nullptr;
      Box* paper = nullptr;
      Box* ring = nullptr;
      Image* picture = nullptr;
      Node* line = nullptr;
      bool hovered = false;
      bool focused = false;
    };
    [[nodiscard]] std::vector<ReadingEntry> remembered() const;
    // Asks the disk which documents are gone, away from the window, and builds again when that changed.
    void lookForGone();
    [[nodiscard]] std::unique_ptr<Node> buildCover(std::size_t index, float labelWidth);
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
    // By path; one without pixels has no picture.
    std::map<std::string, std::optional<thumbnail_pipeline::Pixels>> m_pictures;
    bool m_loading = false;
    std::set<std::filesystem::path> m_gone; // as far as the disk has answered
    bool m_looking = false;
    bool m_looked = false;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace viewer
