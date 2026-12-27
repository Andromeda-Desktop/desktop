#pragma once

#include "render/core/texture_handle.h"
#include "render/scene/node.h"
#include "ui/controls/focus_ring.h"
#include "ui/files/photo_edit.h"
#include "ui/files/photo_parts.h"

#include <array>
#include <cstddef>
#include <functional>
#include <string>

class Box;
class Button;
class Flex;
class InputArea;
class Label;
class Renderer;
class TextureShaderNode;

// The row over the photo editor's sliders (rulebook 9.19): on its left what they act on, the whole photo or one of its
// parts; in its middle how to choose a part, or what can be done with the chosen one.
class PhotoPartsBar final : public Node {
public:
  // What a press on the photo does to the parts.
  // Remove: it goes from the photo. Then the row has only its middle, and only while there is something to say.
  enum class Picking : std::uint8_t { None, New, Add, Take, Remove };

  struct Host {
    std::function<void(int)> choose; // -1 = the whole photo
    std::function<void(int)> point;  // the pointer is on this part's picture; -1 = on none
    std::function<void(Picking)> pick;
    std::function<void()> everythingElse;
    std::function<void()> remove;
    std::function<void()> download;
    std::function<void()> cancelDownload;
  };
  struct Look {
    bool enabled = false;
    int chosen = -1;
    std::size_t parts = 0;
    Picking picking = Picking::None;
    bool waiting = false; // for the thing that was pressed
    bool missed = false;  // there was none
    bool unfilled = false; // too little of the photo was left to fill a place from
    photo_parts::Finder::State finder = photo_parts::Finder::State::None;
    int percent = 0;
    std::string size;
    bool operator==(const Look&) const = default;
  };

  PhotoPartsBar(float scale, Host host);

  void show(const Look& look);
  [[nodiscard]] const Look& look() const { return m_look; }
  void setPicture(std::size_t part, TextureHandle picture);
  // Lays the row out; gives the room, from the left, that its first capsule leaves for the straighten ruler.
  float layoutRow(Renderer& renderer, float width);
  [[nodiscard]] bool middle() const; // it needs the middle of the row
  // Enter or Space on a control the keyboard reached.
  bool activateFocused();
  void setFill(float alpha); // of its capsules, over the photo or beside it
  void appendGeometry(std::string& out) const;

  static constexpr float kH = 32.0F;

private:
  struct Chip {
    Node* node = nullptr;
    TextureShaderNode* picture = nullptr;
    Box* plate = nullptr;
    Box* ring = nullptr;
    InputArea* area = nullptr;
  };
  void buildLeft();
  void buildMiddle();
  void syncChips();

  float m_s;
  Host m_host;
  Look m_look;
  Flex* m_left = nullptr;
  Button* m_whole = nullptr;
  Button* m_add = nullptr; // "Part"
  Node* m_chipsNode = nullptr;
  std::array<Chip, photo_edit::kMostParts> m_chips{};
  Flex* m_middle = nullptr;
  Node* m_words = nullptr;
  Label* m_hint = nullptr;
  Button* m_get = nullptr;    // the download, or trying it again
  Button* m_stop = nullptr;   // of the download
  Button* m_more = nullptr;
  Button* m_less = nullptr;
  Button* m_rest = nullptr;
  Button* m_remove = nullptr;
  Button* m_done = nullptr;
};
