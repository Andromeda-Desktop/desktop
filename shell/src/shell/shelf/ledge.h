#pragma once

#include "render/scene/node.h"
#include "core/signal.h"

#include <functional>
#include <string>

class Box;
class Flex;
class Glyph;
class Label;

namespace shelf {
  // One glass board of the Shelf: the surface things stand on and its front edge, which names the board, or the thing
  // the pointer or the keyboard is on. Its node starts at the back of the surface and is as wide as the panel.
  class Ledge final : public Node {
  public:
    // `open` runs on a press of the board's own name; without it the name is plain text and shows no arrow.
    Ledge(float scale, std::string name, std::function<void()> open);

    // An empty name shows the board's own again.
    void say(std::string name, std::string fact);
    void setTitle(std::string title);
    // Text at the far end of the front edge ("Drag all"); empty hides it.
    void setEnd(std::string text);
    [[nodiscard]] Label* end() const noexcept { return m_end; }
    [[nodiscard]] Flex* button() const noexcept { return m_button; }
    [[nodiscard]] const std::string& said() const noexcept { return m_said; }

  private:
    void doLayout(Renderer& renderer) override;
    void onPaletteToneChanged() override { applyPalette(); }
    void applyPalette();

    float m_scale;
    std::string m_said;
    Box* m_top;
    Box* m_front;
    Box* m_light;
    Box* m_under;
    Flex* m_button;
    Label* m_title;
    Glyph* m_arrow = nullptr;
    Label* m_name;
    Label* m_fact;
    Label* m_end;
    Signal<>::ScopedConnection m_palette;
  };
}
