#pragma once

#include "core/signal.h"
#include "render/scene/hover_tracker.h"
#include "ui/controls/flex.h"
#include "ui/style.h"

#include <functional>
#include <memory>
#include <vector>

class Button;

// Close, minimize and maximize of a window that draws its own header, in the desktop's button style and side
// (appearance.title_bar.style, Style::windowButtonsLeft). Read at build: a change of either needs a rebuild.
class WindowButtons : public Flex, public HoverTracker {
public:
  struct Spec {
    float scale = 1.0F;
    float paddingH = 0.0F; // px at each end, already scaled
    // Andromeda only: buttons inked like the header's other ghost buttons, with no danger wash on close.
    bool ghost = false;
    bool maximized = false;
    bool active = true;
    Signal<bool>* activeChanged = nullptr; // the window's focus from now on
    // An empty callback leaves its button out.
    std::function<void()> close;
    std::function<void()> minimize;
    std::function<void()> maximize;
    Button** maximizeOut = nullptr;
  };

  // The width of `count` buttons, without the padding.
  [[nodiscard]] static float width(Style::WindowButtonStyle style, int count, float scale) noexcept;

  explicit WindowButtons(Spec spec);

  void hoverMoved(InputArea* area) override;

private:
  void
  addAndromeda(bool close, const char* glyph, float glyphSize, bool ghost, std::function<void()> onClick, Button** out);
  void addWindows(bool close, const char* glyph, float glyphSize, std::function<void()> onClick, Button** out);
  void addLight(Color color, const char* glyph, std::function<void()> onClick, Button** out);
  void setActive(bool active);
  void paintLights();

  struct Light {
    Button* button = nullptr;
    Color color;
  };

  float m_scale = 1.0F;
  bool m_active = true;
  bool m_hovered = false;
  std::vector<Light> m_lights;
  Signal<bool>::ScopedConnection m_activeConnection;
};
