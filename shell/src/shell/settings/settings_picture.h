#pragma once

#include "ui/controls/flex.h"
#include "ui/controls/image.h"
#include "ui/palette.h"

#include <functional>
#include <memory>
#include <string>
#include <string_view>

class Renderer;

namespace settings {

  // Small drawings of the desktop: the pictures of the first screen, and a choice shown as what it does.
  namespace picture {

    struct Place {
      float x = 0.0F;
      float y = 0.0F;
      float w = 0.0F;
      float h = 0.0F;
    };

    // fill="…" with the colour and its alpha as the palette has them now.
    [[nodiscard]] std::string fill(const Color& c, float alpha = 1.0F);
    [[nodiscard]] std::string fill(ColorRole role, float alpha = 1.0F);
    [[nodiscard]] std::string rect(const Place& r, float radius, const std::string& paint);
    // Added to a light drawing's shapes, or a white one is lost on a pale wallpaper; empty in the dark.
    [[nodiscard]] std::string paleEdge();

    // Bar, dock and menus over the wallpaper, and the paper of a window.
    [[nodiscard]] Color glassColor();
    [[nodiscard]] Color paperColor();
    // A window alone on the wallpaper: lighter than a page in the dark, or a dark wallpaper hides it.
    [[nodiscard]] Color sheetColor();
    // White on any wallpaper, a little dimmer in the dark.
    [[nodiscard]] Color brightColor();
    // How a drawing loads the wallpaper: from one small copy, as a page shows it in several sizes.
    [[nodiscard]] ImageRequest wallpaperRequest(int size);

  } // namespace picture

  // Everything in a picture stands at its own place, which a row or column leaves without a layout.
  class PictureBox : public Flex {
  protected:
    void doLayout(Renderer& renderer) override;
    void doArrange(Renderer& renderer, const LayoutRect& rect) override;

  private:
    void layoutParts(Renderer& renderer);
  };

  // Drawn in units of its own (`unitWidth` by `unitHeight`) and scaled to `width` on screen.
  class Picture {
  public:
    Picture(float width, float unitWidth, float unitHeight, float radius);

    [[nodiscard]] float scale() const { return m_scale; }
    // The wallpaper file in `at`; the plane shows where there is none.
    void wallpaper(Renderer* renderer, const std::string& path, const picture::Place& at, float radius);
    // SVG shapes in the picture's units; `body` runs again when the palette changes.
    void art(std::function<std::string()> body);
    void symbol(std::string_view glyph, float cx, float cy, float size, ColorRole role);
    // Any node, centred on (cx, cy); it takes no press.
    void stand(std::unique_ptr<Node> node, float cx, float cy);
    // A part that can be pressed: it lights up under the pointer and names itself.
    void part(const picture::Place& at, float radius, std::string_view label, std::function<void()> press);

    Flex& root() { return *m_root; }
    std::unique_ptr<Flex> take() { return std::move(m_root); }

  private:
    float m_unitWidth;
    float m_unitHeight;
    float m_unitRadius;
    float m_scale;
    std::unique_ptr<Flex> m_root;
  };

} // namespace settings
