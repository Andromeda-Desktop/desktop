#pragma once

#include "cut_list.h"
#include "cut_pictures.h"
#include "render/scene/node.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class Box;
class Button;
class Flex;
class Image;
class InputArea;
class Label;
class ProgressBar;

// The bar for cutting a video, in place of its controls: what can be done above, and the pieces as a strip of pictures.
// The picked piece has a frame whose ends can be dragged.
class CutPanel final : public Node {
public:
  struct Actions {
    std::function<void()> playPause;
    std::function<void()> split;
    std::function<void()> remove;
    std::function<void()> add;
    std::function<void()> crop; // begins it, or is done with it
    std::function<void()> turn;
    std::function<void(Button&)> shapes; // a menu at the button
    std::function<void()> whole;              // no crop
    std::function<void()> cancel;
    std::function<void()> save;
    std::function<void(double)> seek; // to a time of the new video
    std::function<void(std::size_t)> pick;
    std::function<void()> hold; // an end was taken hold of
    std::function<void(std::size_t, CutList::End, double)> trim; // to a time of the piece's file
    std::function<void(std::size_t, CutList::End)> dropped;
    std::function<void(float, float)> menu; // at a point of the scene
  };
  struct State {
    bool playing = false;
    bool canSplit = false;
    bool canRemove = false;
    bool canSave = false;
    bool cropping = false; // the tools are those of the crop
    bool cropped = false;
    std::string shape;     // that the crop keeps
    std::optional<double> saving; // 0 to 1
    std::string left;             // how long that still takes
    bool operator==(const State&) const = default;
  };

  // `low`: without the strip, for a crop in a small window.
  [[nodiscard]] static float panelHeight(float scale, bool low = false);
  [[nodiscard]] static float panelWidth(float windowWidth, float scale);

  // The list and the pictures outlive the panel.
  CutPanel(float scale, const CutList& list, CutPictures& pictures, Actions actions);

  // The list changed, or pictures came.
  void refresh() { markLayoutDirty(); }
  // These two say whether anything changed on screen.
  bool setTime(double time);
  bool setState(const State& state);
  void setLow(bool low);
  [[nodiscard]] Box* fill() const noexcept { return m_fill; }
  [[nodiscard]] bool isStrip(const InputArea* area) const noexcept { return area == m_strip; }
  [[nodiscard]] bool dragging() const noexcept { return m_drag.has_value() || m_scrubbing; }

protected:
  void doLayout(Renderer& renderer) override;

private:
  // Pictures side by side from one time of a file to another.
  struct Tiles {
    Node* clip = nullptr;
    std::map<long, Image*> images; // by their number from the beginning of the file
    std::map<long, std::int64_t> shown;
    CutPictures::Source source;
    double step = 0.0; // seconds from one to the next
  };
  struct Piece {
    Tiles tiles;
    Label* length = nullptr;
  };
  struct Drag {
    std::size_t index = 0;
    CutList::End end = CutList::End::From;
    CutLayout held;
    std::vector<CutPiece> before;
    float grabbed = 0.0F; // from the end to where it was taken
  };

  Button* tool(Flex& row, const char* glyph, const std::string& name, const char* tip, std::function<void()> action);
  void layRow(Renderer& renderer, float width);
  void layTiles(Renderer& renderer, Tiles& tiles, const CutPiece& piece, double from, double to, float x, float width);
  void placeHead();
  [[nodiscard]] std::optional<CutList::End> endAt(float x) const;
  void pressed(float x);
  void moved(float x);
  void released();

  float m_scale;
  const CutList& m_list;
  CutPictures& m_pictures;
  Actions m_actions;
  State m_state;
  double m_time = 0.0;
  CutLayout m_layout;
  std::optional<Drag> m_drag;
  bool m_scrubbing = false;
  bool m_low = false;
  std::vector<CutPictures::Wanted> m_wanted;

  Box* m_fill = nullptr;
  Button* m_play = nullptr;
  Label* m_now = nullptr;
  Label* m_all = nullptr;
  Flex* m_tools = nullptr;
  Button* m_split = nullptr;
  Button* m_remove = nullptr;
  Button* m_add = nullptr;
  Button* m_shape = nullptr;
  Button* m_whole = nullptr;
  Button* m_crop = nullptr;
  Button* m_turn = nullptr;
  Button* m_cancel = nullptr;
  Button* m_save = nullptr;
  InputArea* m_strip = nullptr;
  Node* m_view = nullptr; // clips what a drag moves out of the strip
  std::map<int, Piece> m_pieces;
  Tiles m_lead;
  Tiles m_tail;
  Box* m_frame = nullptr;
  Box* m_handles[2] = {nullptr, nullptr};
  Box* m_grips[2] = {nullptr, nullptr};
  Box* m_head = nullptr;
  Label* m_saving = nullptr;
  ProgressBar* m_progress = nullptr;
};
