#pragma once

#include "shell/bar/widget.h"

#include <array>

class Box;
class Glyph;

// Show Desktop: the eye of the Andromeda logo at the bar's far end (Desktop Layouts, Windows). A click minimizes every
// window on the workspace and a second click brings them back; the click is the widget's default gesture. The eye is
// closed in the logo's smile at rest, opens under the pointer and blinks when it is pressed.
class ShowDesktopWidget : public Widget {
public:
  struct Options {};

  ShowDesktopWidget(bool verticalBar, Options options);

  void create() override;
  // The eye that opens is the hover state.
  [[nodiscard]] bool wantsBarHoverTint() const noexcept override { return false; }

  // The bar's own room between its end and its last item. The widget at the end adds what is missing to it, so its
  // target reaches the corner of the screen; an item after the widget: nullopt.
  void setRoomAfter(std::optional<float> room) noexcept { m_roomAfter = room; }

private:
  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  void onGestureDispatch(noctalia::bar::Gesture gesture, const noctalia::bar::WidgetAction& action) override;
  void setHovered(bool hovered);
  void moveTo(float open);
  void applyOpen(float open);

  Box* m_visor = nullptr;
  Glyph* m_smile = nullptr;
  std::array<Box*, 2> m_pupils{};
  AnimationManager::Id m_anim = 0;
  std::optional<float> m_roomAfter;
  // 0 = the closed smile, 1 = open.
  float m_open = 0.0F;
  // Logical pixels per pixel of the drawing.
  float m_unit = 1.0F;
  bool m_hovered = false;
  bool m_verticalBar = false;
};
