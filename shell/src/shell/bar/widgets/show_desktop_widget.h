#pragma once

#include "core/signal.h"
#include "core/timer_manager.h"
#include "render/animation/animation.h"
#include "shell/bar/bar_eye_feed.h"
#include "shell/bar/widget.h"
#include "shell/bar/widgets/bar_eye_mind.h"

#include <array>
#include <cstdint>
#include <string_view>

class Box;
class Glyph;

// Show Desktop: the eye of the Andromeda logo at the bar's far end (Desktop Layouts, Windows). A click minimizes every
// window on the workspace and a second click brings them back; the click is the widget's default gesture. The eye is
// closed in the logo's smile at rest, opens under the pointer and blinks when it is pressed. With "Moves on Its Own" it
// also has moods: BarEyeMind says which, this class draws them and moves the eye there on springs. It asks for frames
// only while it moves.
class ShowDesktopWidget : public Widget {
public:
  struct Options {
    bool moves = true;
  };

  // feed: what happens on the desktop, or null.
  ShowDesktopWidget(std::string_view barPosition, BarEyeFeed* feed, Options options);

  void create() override;
  void placed() override;
  [[nodiscard]] bool onPointerEvent(const PointerEvent& event) override;
  // The eye that opens is the hover state.
  [[nodiscard]] bool wantsBarHoverTint() const noexcept override { return false; }

  // The bar's own room between its end and its last item. The widget at the end adds what is missing to it, so its
  // target reaches the corner of the screen; an item after the widget: nullopt. The first item gets the same at the
  // start.
  void setRoomAfter(std::optional<float> room) noexcept { m_roomAfter = room; }
  void setRoomBefore(std::optional<float> room) noexcept { m_roomBefore = room; }
  // Nobody sees the bar: a fullscreen window lies over it, or the screen is off.
  void setPaused(bool paused);

private:
  // What a pose is made of; each part moves on a spring of its own. The sizes and places are in pixels of the drawing.
  enum Part : std::uint8_t { Open, Happy, Flat, Lid, PupilWidth, PupilHeight, LookX, LookY, kParts };
  struct Moving {
    float value = 0.0F;
    float target = 0.0F;
    AnimationManager::Id anim = 0;
  };

  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  void doUpdate(Renderer& renderer) override;
  void onGestureDispatch(noctalia::bar::Gesture gesture, const noctalia::bar::WidgetAction& action) override;
  void onNews(BarEyeFeed::News news);
  void setHovered(bool hovered);
  void syncStill();
  // Moves what differs between the pose drawn and the mind's.
  void follow();
  void moveTo(Part part, float target, const desk::motion::SpringConfig& spring, Threshold unit);
  void blink();
  void apply();
  // The eye's middle along the bar, on the bar's surface.
  [[nodiscard]] float middleAlong() const;

  Box* m_visor = nullptr;
  Glyph* m_smile = nullptr;
  Glyph* m_happy = nullptr;
  std::array<Box*, 2> m_pupils{};
  std::array<Box*, 2> m_lids{};
  std::array<Moving, kParts> m_parts{};
  BarEyeFeed* m_feed = nullptr;
  Signal<BarEyeFeed::News>::ScopedConnection m_news;
  Timer m_timer;
  BarEyeMind m_mind;
  BarEyePose m_shown;
  std::uint32_t m_blinks = 0;
  std::optional<float> m_roomAfter;
  std::optional<float> m_roomBefore;
  // Logical pixels per pixel of the drawing.
  float m_unit = 1.0F;
  // The bar's length.
  float m_length = 0.0F;
  std::int64_t m_minute = 0;
  bool m_moves = false;
  bool m_hovered = false;
  bool m_paused = false;
  bool m_verticalBar = false;
  // From the bar into the screen: right or down is 1.
  float m_inward = 1.0F;
};
