#include "shell/settings/settings_vpn_route.h"

#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "shell/settings/settings_svg_art.h"
#include "ui/builders.h"
#include "ui/style.h"

#include <format>
#include <utility>
#include <vector>

namespace settings {
  namespace {

    constexpr float kNode = 36.0F;
    constexpr float kLabelWidth = 168.0F;
    constexpr float kLabelHeight = 16.0F;
    constexpr float kLaneStep = 60.0F;
    // The three stops, as parts of the width.
    constexpr float kComputerAt = 0.14F;
    constexpr float kServerAt = 0.5F;
    constexpr float kEndAt = 0.86F;
    constexpr float kBreak = 20.0F;

    std::string stroke(ColorRole role, float alpha, float width) {
      const Color c = colorForRole(role);
      return std::format(
          R"svg(fill="none" stroke-linecap="round" stroke="rgb({:.0f},{:.0f},{:.0f})" stroke-opacity="{:.2f}" stroke-width="{:.1f}")svg",
          c.r * 255.0F, c.g * 255.0F, c.b * 255.0F, c.a * alpha, width
      );
    }

    // Stops stand at parts of the width, which is known only once the page is laid out.
    class Route final : public PictureBox {
    public:
      Route(const VpnRoute& route, float scale) : m_route(route), m_scale(scale) {
        const bool both = route.lane == VpnRoute::Lane::Both;
        const float height = kNode + Tokens::spaceP4 + kLabelHeight + (both ? kLaneStep : 0.0F);
        setFillWidth(true);
        setMinHeight(height * scale);
        auto lines = std::make_unique<SvgArt>(
            [this](float width, float full) { return draw(width / m_scale, full / m_scale); }, 1.0F, height * scale
        );
        m_lines = lines.get();
        addChild(std::move(lines));

        const float top = kNode * 0.5F;
        const float middle = both ? top + kLaneStep * 0.5F : top;
        const auto lit = [&](VpnRoute::Reached at) { return both || (route.reached >= at && !route.broken); };
        stop(kComputerAt, middle, "device-laptop", i18n::tr("settings.vpn.route-computer"), false);
        stop(kServerAt, top, lit(VpnRoute::Reached::End) ? "shield-check" : "shield", route.name,
             lit(VpnRoute::Reached::End), route.nameLabel);
        stop(
            kEndAt, top, route.everything ? "world" : "network",
            i18n::tr(route.everything ? "settings.vpn.route-internet" : "settings.vpn.route-private"),
            lit(VpnRoute::Reached::End)
        );
        if (both) {
          stop(
              kEndAt, top + kLaneStep, route.everything ? "printer" : "world",
              i18n::tr(route.everything ? "settings.vpn.route-nearby" : "settings.vpn.route-rest"), false
          );
        }
        if (route.broken) {
          m_break = place(
              ui::row(
                  {.align = FlexAlign::Center,
                   .justify = FlexJustify::Center,
                   .fill = colorSpecFromRole(ColorRole::Danger),
                   .radius = kBreak * 0.5F * scale,
                   .width = kBreak * scale,
                   .height = kBreak * scale},
                  ui::glyph(
                      {.glyph = "x",
                       .glyphSize = kBreak * 0.6F * scale,
                       .color = colorSpecFromRole(ColorRole::OnAccent)}
                  )
              )
          );
        }
      }

    protected:
      void doLayout(Renderer& renderer) override {
        put(width());
        PictureBox::doLayout(renderer);
      }
      void doArrange(Renderer& renderer, const LayoutRect& rect) override {
        put(rect.width);
        PictureBox::doArrange(renderer, rect);
      }

    private:
      struct Stop {
        float at = 0.0F;
        float y = 0.0F;
        Node* circle = nullptr;
        Node* label = nullptr;
      };

      Node* place(std::unique_ptr<Node> node) {
        node->setParticipatesInLayout(false);
        node->setHitTestVisible(false);
        return addChild(std::move(node));
      }

      void stop(
          float at, float y, std::string_view glyph, const std::string& text, bool lit, Label** words = nullptr
      ) {
        Node* circle = place(
            ui::row(
                {.align = FlexAlign::Center,
                 .justify = FlexJustify::Center,
                 .fill = colorSpecFromRole(lit ? ColorRole::Accent : ColorRole::Fill2),
                 .radius = kNode * 0.5F * m_scale,
                 .width = kNode * m_scale,
                 .height = kNode * m_scale},
                ui::glyph(
                    {.glyph = std::string(glyph),
                     .glyphSize = Tokens::sizeSymbol * m_scale,
                     .color = colorSpecFromRole(lit ? ColorRole::OnAccent : ColorRole::Label1)}
                )
            )
        );
        Node* label = place(
            ui::row(
                {.align = FlexAlign::Center,
                 .justify = FlexJustify::Center,
                 .width = kLabelWidth * m_scale,
                 .height = kLabelHeight * m_scale},
                ui::label(
                    {.out = words,
                     .text = text,
                     .fontSize = Style::fontSizeCaption * m_scale,
                     .color = colorSpecFromRole(ColorRole::Label1),
                     .maxWidth = kLabelWidth * m_scale,
                     .maxLines = 1,
                     .ellipsize = TextEllipsize::End}
                )
            )
        );
        m_stops.push_back({.at = at, .y = y, .circle = circle, .label = label});
      }

      void put(float width) {
        if (width <= 0.0F) {
          return;
        }
        m_lines->resize(width, minHeight());
        const auto x = [&](float at) { return (Style::rtl() ? 1.0F - at : at) * width; };
        for (const Stop& stop : m_stops) {
          stop.circle->setPosition(x(stop.at) - kNode * 0.5F * m_scale, (stop.y - kNode * 0.5F) * m_scale);
          stop.label->setPosition(
              x(stop.at) - kLabelWidth * 0.5F * m_scale, (stop.y + kNode * 0.5F + Tokens::spaceP4) * m_scale
          );
        }
        if (m_break != nullptr) {
          m_break->setPosition(x(breakAt()) - kBreak * 0.5F * m_scale, (kNode - kBreak) * 0.5F * m_scale);
        }
      }

      [[nodiscard]] float breakAt() const {
        return m_route.reached == VpnRoute::Reached::Computer ? (kComputerAt + kServerAt) * 0.5F
                                                              : (kServerAt + kEndAt) * 0.5F;
      }

      [[nodiscard]] std::string draw(float width, float height) const {
        const float clear = kNode * 0.5F + 3.0F;
        const float top = kNode * 0.5F;
        const float a = kComputerAt * width + clear;
        const float b = kServerAt * width;
        const float c = kEndAt * width - clear;
        const std::string through = stroke(ColorRole::Accent, 1.0F, 2.5F);
        const std::string past = stroke(ColorRole::Label3, 1.0F, 2.0F);
        std::string body;
        if (m_route.lane == VpnRoute::Lane::Both) {
          const float middle = top + kLaneStep * 0.5F;
          const float low = top + kLaneStep;
          const float bend = (b - clear - a) * 0.8F;
          body += std::format(
              R"(<path d="M{0:.1f} {1:.1f}C{2:.1f} {1:.1f} {2:.1f} {3:.1f} {4:.1f} {3:.1f}H{5:.1f}" {6}/>)", a, middle,
              a + bend * 0.5F, low, a + bend, c, past
          );
          body += std::format(
              R"(<path d="M{0:.1f} {1:.1f}C{2:.1f} {1:.1f} {2:.1f} {3:.1f} {4:.1f} {3:.1f}H{5:.1f}M{6:.1f} {3:.1f}H{7:.1f}" {8}/>)",
              a, middle, a + bend * 0.5F, top, a + bend, b - clear, b + clear, c, through
          );
        } else {
          const std::string ahead = past + R"( stroke-dasharray="1 6")";
          const auto leg = [&](float from, float to, bool done, bool here) {
            if (done) {
              body += std::format(R"(<path d="M{:.1f} {:.1f}H{:.1f}" {}/>)", from, top, to, through);
            } else if (here) {
              const float at = breakAt() * width;
              const float gap = kBreak * 0.5F + 4.0F;
              body += std::format(R"(<path d="M{:.1f} {:.1f}H{:.1f}" {}/>)", from, top, at - gap, through);
              body += std::format(R"(<path d="M{:.1f} {:.1f}H{:.1f}" {}/>)", at + gap, top, to, ahead);
            } else {
              body += std::format(R"(<path d="M{:.1f} {:.1f}H{:.1f}" {}/>)", from, top, to, ahead);
            }
          };
          using Reached = VpnRoute::Reached;
          leg(a, b - clear, m_route.reached != Reached::Computer, m_route.broken);
          leg(b + clear, c, m_route.reached == Reached::End, m_route.broken && m_route.reached == Reached::Server);
        }
        const std::string flip =
            Style::rtl() ? std::format(R"svg( transform="translate({:.1f} 0) scale(-1 1)")svg", width) : std::string{};
        return std::format(
            R"(<svg xmlns="http://www.w3.org/2000/svg" width="{0:.1f}" height="{1:.1f}" viewBox="0 0 {0:.1f} {1:.1f}"><g{2}>{3}</g></svg>)",
            width, height, flip, body
        );
      }

      VpnRoute m_route;
      float m_scale;
      SvgArt* m_lines = nullptr;
      std::vector<Stop> m_stops;
      Node* m_break = nullptr;
    };

  } // namespace

  std::unique_ptr<Flex> makeVpnRoute(const VpnRoute& route, float scale) {
    return std::make_unique<Route>(route, scale);
  }

} // namespace settings
