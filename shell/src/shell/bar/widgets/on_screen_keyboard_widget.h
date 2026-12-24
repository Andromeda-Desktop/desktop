#pragma once

#include "shell/bar/widget.h"
#include "shell/bar/widget_custom_image.h"

#include <cstdint>
#include <functional>
#include <string>

class Glyph;
class Image;

// Opens and closes the on-screen keyboard; the click is the widget's default gesture.
class OnScreenKeyboardWidget : public Widget {
public:
  enum class Show : std::uint8_t {
    Touch, // only on a computer with a touch screen
    Always,
  };

  struct Options {
    Show show = Show::Touch;
    std::string glyph = "keyboard";
    std::string customImage;
    bool customImageColorize = false;
  };

  // Read at every layout: a touch screen can be plugged in, and the keyboard switched off.
  struct State {
    bool enabled = false;
    bool touchScreen = false;
  };
  OnScreenKeyboardWidget(std::function<State()> state, Options options);

  void create() override;

private:
  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  void doUpdate(Renderer& renderer) override;
  [[nodiscard]] bool wanted() const;

  std::function<State()> m_state;
  Show m_show;
  std::string m_glyphId;
  WidgetCustomImage m_customImage;
  Glyph* m_glyph = nullptr;
  Image* m_image = nullptr;
};
