#pragma once

#include "by_ear.h"
#include "render/scene/node.h"

#include <functional>
#include <string>

class Box;
class Button;
class Label;
class Slider;

// When the subtitles show, in the Tracks menu: earlier or later by hand, or by ear.
class SubtitleTiming final : public Node {
public:
  static constexpr double kStep = 0.1;  // seconds of one press on Earlier or Later
  static constexpr double kReach = 5.0; // of the slider, each way
  static constexpr double kMost = 600.0;
  struct Host {
    std::function<double()> delay;     // seconds the subtitles come later than they say
    std::function<void(double)> set;
    std::function<double()> now;       // the time in the film, this moment
    std::function<void()> changed;     // something looks different
  };
  // Whole steps, inside what can be set.
  [[nodiscard]] static double fitted(double delay);
  [[nodiscard]] static std::string text(double delay);
  [[nodiscard]] static float blockHeight(); // logical px at scale 1

  SubtitleTiming(float scale, float width, Host host);
  [[nodiscard]] bool focused() const;

private:
  void doLayout(Renderer& renderer) override;
  void move(double delay);
  void press(ByEar::Press press);
  void sync();

  float m_scale;
  Host m_host;
  ByEar m_byEar;
  Box* m_line = nullptr;
  Label* m_title = nullptr;
  Label* m_delay = nullptr;
  Button* m_earlier = nullptr;
  Slider* m_slider = nullptr;
  Button* m_later = nullptr;
  Label* m_hint = nullptr;
  Button* m_heard = nullptr;
  Button* m_seen = nullptr;
  bool m_syncing = false;
};
