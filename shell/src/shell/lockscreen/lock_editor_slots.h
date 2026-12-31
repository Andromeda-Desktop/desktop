#pragma once

#include "lockscreen/lockscreen_settings.h"
#include "shell/auth/auth_layout.h"

#include <array>
#include <string>
#include <vector>

class Label;
class Node;
class RectNode;
class Renderer;

// The places of the lock screen's widget row and of the card under it, while the editor's Widgets tab is open: a "+"
// on each empty place, an outline on the one under the pointer. Draws and hit-tests only.
class LockEditorSlots {
public:
  using Rect = AuthRect;
  static constexpr int kPlaces = 4;
  // lockscreen.bottom_slot values, in the order the chip walks them.
  static constexpr std::array<const char*, 4> kBottomNames{"media", "phone", "notifications", "none"};

  enum class Target { None, Place, BottomSlot };
  struct Hit {
    Target target = Target::None;
    int index = -1;
    bool operator==(const Hit&) const = default;
  };

  struct State {
    bool active = false;
    // Row places shown (0 = no row in this layout) and how many hold a widget.
    int places = 0;
    int placed = 0;
    bool bottom = false;
    Hit hover;
    bool operator==(const State&) const = default;
  };

  void build(Node& root);
  // placeRects = the row's places (LockCards::widgetRect), bottomRect = the bottom slot card; scale = ui_scale.
  void layout(
      Renderer& renderer, const State& state, const std::vector<Rect>& placeRects, Rect bottomRect, float scale
  );
  [[nodiscard]] Hit hitTest(float x, float y) const;

private:
  struct Place {
    RectNode* outline = nullptr;
    Label* plus = nullptr;
    Rect rect;
  };

  State m_state;
  Node* m_group = nullptr;
  std::array<Place, kPlaces> m_places{};
  RectNode* m_bottom = nullptr;
  Rect m_bottomRect;
};
