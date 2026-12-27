#pragma once

#include "core/timer_manager.h"
#include "render/core/thumbnail_service.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "ui/controls/scroll_view.h"
#include "ui/files/photo_rows.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

class Box;
class Button;
class Flex;
class Glyph;
class Image;
class InputArea;
class Label;
struct KeyboardEvent;

// The photo library (docs/design/rulebook/09c-launcher-lock-cc.md 9.20): photos in their own shapes, by the day they
// were taken, with the years down the side. A click opens a photo; its round mark picks it, and once one is picked a
// click picks more and a bar has what can be done with them. Only the photos in view hold a node and a picture.
class PhotoGrid final : public Node {
public:
  struct Item {
    std::string path;
    float aspect = 1.5F;
    int seconds = -1; // of a video; -1: not known
    bool video = false;
    bool raw = false;
  };
  // A day, or a place on the Places page.
  struct Section {
    std::size_t first = 0;
    std::string title;
    std::string detail; // after the title, quieter
    int year = 0;       // 0: no place on the year rail
    int month = 0;      // 1-12
    std::string opens;  // set: a click on the title goes to Host::openSection with it
  };
  struct Data {
    std::vector<Item> items;
    std::vector<Section> sections;
    std::string emptyGlyph; // what the page says without photos
    std::string emptyTitle;
    std::string emptyBody;
    std::vector<std::string> months; // names, January first: what the rail says while it is dragged
  };

  struct Host {
    std::function<void()> invalidate;
    std::function<void(std::size_t index)> open;
    std::function<void(const std::string& opens)> openSection;
    std::function<void()> selectionChanged; // State::acting() too
    std::function<void(std::size_t index, float sceneX, float sceneY)> menu; // the selection holds the item
    std::function<bool(const std::string& path)> drag; // starts a drag of the picked photos, or of this one alone
    std::function<void(std::string_view action, float sceneX, float sceneY)> action; // "share", "favourite", "paste", "trash"
    std::function<std::string()> pasteFrom; // the photo whose edit can go on the picked ones; empty: none
    std::function<bool(const std::string& path)> starred;
    std::function<std::uint32_t()> modifiers;
    std::function<void(InputArea*)> focus;
    std::function<void(PhotoGrid*)> gone; // the node is on its way out
  };

  // What outlives the node: a rebuild of the window, and a look at one photo.
  struct State {
    ScrollViewState scroll;
    std::set<std::string> selected; // paths
    std::string cursor;             // the photo the keys are on
    std::string anchor;             // where a Shift selection starts
    bool ring = false;              // the cursor shows: a key moved it last
    std::string reveal;             // the next layout brings this photo into view

    // What a command acts on: the picked photos, else the one with the ring.
    [[nodiscard]] std::set<std::string> acting() const {
      return !selected.empty() || !ring ? selected : std::set<std::string>{cursor};
    }
  };

  PhotoGrid(float scale, ThumbnailService* thumbnails, AnimationManager& animations, Host host, std::shared_ptr<State> state);
  ~PhotoGrid() override;
  PhotoGrid(const PhotoGrid&) = delete;
  PhotoGrid& operator=(const PhotoGrid&) = delete;

  // The photo at the top of the view stays there when others come or go above it.
  void setData(std::shared_ptr<const Data> data);
  void refresh(); // stars or thumbnails changed
  bool onKey(const KeyboardEvent& event);
  void clearSelection();
  void selectAll();
  [[nodiscard]] InputArea* focusArea() const noexcept { return m_input; }
  // px from the bottom edge that a message has to leave free.
  [[nodiscard]] float bottomRoom() const;
  void appendGeometry(std::string& out) const; // E2E (DESK_FILES_GEOMETRY)

protected:
  void doLayout(Renderer& renderer) override;
  void doArrange(Renderer& renderer, const LayoutRect& rect) override;

private:
  class Canvas;
  class Tile;
  struct Heading {
    Flex* row = nullptr;
    Glyph* chevron = nullptr;
    Label* title = nullptr;
    Label* detail = nullptr;
    std::size_t section = static_cast<std::size_t>(-1);
  };
  struct Month { // one mark of the year rail
    int year = 0;
    int month = 0;
    std::size_t section = 0;
    float y = 0.0F;
  };

  void layoutRows(float width);
  void layoutTiles(Renderer& renderer);
  void layoutHeadings(Renderer& renderer, float top, float bottom);
  void layoutRail(Renderer& renderer);
  void layoutBar(Renderer& renderer);
  [[nodiscard]] LayoutRect itemRect(std::size_t index) const;
  [[nodiscard]] std::optional<std::size_t> indexAt(float x, float y) const;
  [[nodiscard]] std::optional<std::size_t> indexOf(const std::string& path) const;
  [[nodiscard]] std::size_t rowOf(std::size_t index) const;
  [[nodiscard]] bool onMark(std::size_t index, float x, float y) const; // the round mark in a photo's corner
  [[nodiscard]] std::optional<std::size_t> openSectionAt(float x, float y) const; // a title that opens
  [[nodiscard]] std::optional<std::size_t> monthAt(float railY) const;
  void setHovered(std::optional<std::size_t> index);
  void press(const InputArea::PointerData& data);
  void move(const InputArea::PointerData& data);
  void release(const InputArea::PointerData& data);
  void toggle(std::size_t index);
  void selectRange(std::size_t from, std::size_t to);
  void moveCursor(std::size_t index, bool extend);
  void reveal(std::size_t index);
  void goToMonth(std::size_t month);
  void changed(); // the selection
  void redraw();

  float m_scale;
  ThumbnailService* m_thumbs;
  AnimationManager& m_animations;
  Host m_host;
  std::shared_ptr<State> m_state;
  std::shared_ptr<const Data> m_data;
  ThumbnailService::Subscription m_thumbWake;

  ScrollView* m_scroll = nullptr;
  Canvas* m_canvas = nullptr;
  InputArea* m_input = nullptr;
  std::vector<Tile*> m_tiles; // pool; an unused one is hidden
  std::vector<Heading> m_headings;

  Node* m_rail = nullptr;
  InputArea* m_railInput = nullptr;
  std::vector<Label*> m_years;
  std::vector<Box*> m_ticks;
  Box* m_railNow = nullptr;
  Flex* m_railChip = nullptr; // "June 2024" beside the pointer
  Label* m_railChipText = nullptr;
  std::vector<Month> m_months;
  std::optional<std::size_t> m_railHover;
  bool m_railDrag = false;

  Box* m_barShadow = nullptr;
  Flex* m_bar = nullptr;
  Label* m_count = nullptr;
  Button* m_starButton = nullptr;
  std::array<Button*, 5> m_barButtons{};
  Image* m_pastePicture = nullptr; // of the photo whose edit it is
  std::string m_pastePath;         // the thumbnail held for it

  Node* m_empty = nullptr;
  std::string m_emptyKey;

  PhotoRows m_rows;
  std::vector<std::size_t> m_starts;
  std::vector<float> m_aspects;
  float m_rowsWidth = -1.0F;
  std::optional<std::pair<std::string, float>> m_keep; // this photo stays this far from the top across new data

  std::optional<std::size_t> m_hovered;
  std::optional<std::size_t> m_pressed;
  bool m_markPress = false; // the press was on a round mark: a drag from there picks a run
  bool m_dragged = false;
  float m_pressX = 0.0F;
  float m_pressY = 0.0F;
  std::set<std::string> m_beforeRun;
};
