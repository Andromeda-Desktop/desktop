#include "shell/settings/settings_display_models.h"

#include <algorithm>
#include <cmath>
#include <format>

namespace settings {

  namespace {

    // Frames are black on every desktop, light or dark, and so is a screen that is off.
    constexpr const char* kFrame = "#16171a";
    constexpr const char* kDark = "#26282d";
    constexpr const char* kStripe = "#3a3d44";

    std::string hex(const Color& c) {
      const auto byte = [](float v) { return static_cast<int>(std::lround(std::clamp(v, 0.0F, 1.0F) * 255.0F)); };
      return std::format("#{:02x}{:02x}{:02x}", byte(c.r), byte(c.g), byte(c.b));
    }

    std::string box(float x, float y, float w, float h, float radius, const std::string& paint) {
      return std::format(
          R"svg(<rect x="{:.1f}" y="{:.1f}" width="{:.1f}" height="{:.1f}" rx="{:.1f}" {}/>)svg", x, y, w, h, radius,
          paint
      );
    }

  } // namespace

  DisplayModelArt displayModelArt(const DisplayModelSpec& m) {
    const bool shut = m.laptop && m.screen == DisplayModelScreen::Closed;
    const float middle = m.x + m.w * 0.5F;
    const float bottom = m.y + m.h;
    const std::string stand = std::format(R"(fill="{}" fill-opacity="{:.2f}")", hex(m.stand), m.stand.a);
    std::string body;

    // The deck reaches a little past the screen; a monitor stands on a neck and a foot.
    const float side = m.laptop ? std::clamp(m.w * 0.07F, 4.0F, 10.0F) : 0.0F;
    if (m.laptop) {
      body += box(m.x - side, bottom + 1.0F, m.w + 2.0F * side, 5.0F, 2.5F, stand);
    } else {
      const float foot = std::clamp(m.w * 0.36F, 16.0F, 56.0F);
      const float neck = std::clamp(m.w * 0.1F, 6.0F, 16.0F);
      body += box(middle - neck * 0.5F, bottom, neck, kDisplayModelStand - 4.0F, 0.0F, stand)
          + box(middle - foot * 0.5F, bottom + kDisplayModelStand - 4.0F, foot, 4.0F, 2.0F, stand);
    }

    if (shut) {
      // The lid lies on the deck, and a dashed line keeps the place of the screen.
      body += box(m.x, bottom - 3.0F, m.w, 4.0F, 2.0F, stand)
          + box(m.x + 1.0F, m.y + 1.0F, m.w - 2.0F, m.h - 6.0F, kDisplayModelRound,
                std::format(
                    R"(fill="none" stroke="{}" stroke-opacity="{:.2f}" stroke-width="1.5" stroke-dasharray="4 4")",
                    hex(m.stand), m.stand.a
                ));
    } else {
      body += box(m.x, m.y, m.w, m.h, kDisplayModelRound, std::format(R"(fill="{}")", kFrame));
      const float x = m.x + kDisplayModelBezel;
      const float y = m.y + kDisplayModelBezel;
      const float w = std::max(0.0F, m.w - 2.0F * kDisplayModelBezel);
      const float h = std::max(0.0F, m.h - 2.0F * kDisplayModelBezel);
      const float radius = kDisplayModelRound - kDisplayModelBezel;
      body += box(x, y, w, h, radius, std::format(R"(fill="{}")", kDark));
      if (m.screen == DisplayModelScreen::Striped) {
        body +=
            std::format(
                R"svg(<pattern id="stripes" width="8" height="8" patternUnits="userSpaceOnUse" patternTransform="rotate(45)">)svg"
                R"svg(<rect width="4" height="8" fill="{}"/></pattern>)svg",
                kStripe
            )
            + box(x, y, w, h, radius, R"svg(fill="url(#stripes)")svg");
      }
    }

    // In the bounds whatever the state, so the image keeps one size.
    const float ring = m.ringOffset + m.ringWidth * 0.5F;
    if (m.selected || m.hovered) {
      body +=
          box(m.x - m.ringOffset, m.y - m.ringOffset, m.w + 2.0F * m.ringOffset, m.h + 2.0F * m.ringOffset,
              kDisplayModelRound + m.ringOffset,
              std::format(
                  R"(fill="none" stroke="{}" stroke-opacity="{}" stroke-width="{:.1f}")", hex(m.accent),
                  m.selected ? "1" : "0.45", m.ringWidth
              ));
    }

    const float over = std::max(ring, side) + 1.0F;
    const float under = std::max(ring, kDisplayModelStand) + 1.0F;
    DisplayModelArt out{
        .x = m.x - over, .y = m.y - ring - 1.0F, .w = m.w + 2.0F * over, .h = m.h + ring + 1.0F + under, .svg = {}
    };
    out.svg = std::format(
        R"svg(<svg xmlns="http://www.w3.org/2000/svg" x="{0:.1f}" y="{1:.1f}" width="{2:.1f}" height="{3:.1f}" viewBox="{0:.1f} {1:.1f} {2:.1f} {3:.1f}">{4}</svg>)svg",
        out.x, out.y, out.w, out.h, body
    );
    return out;
  }

} // namespace settings
