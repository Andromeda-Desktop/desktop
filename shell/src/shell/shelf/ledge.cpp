#include "shell/shelf/ledge.h"

#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "tokens/shelf.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <algorithm>
#include <utility>

namespace shelf {
  namespace {
    // Light on the board's surface, from its back edge to its front, and on its front, from top to bottom.
    struct Light {
      float back, front, edge, frontTop, frontBottom, under;
    };
    constexpr Light kDark{.back = 0.02F, .front = 0.16F, .edge = 0.55F, .frontTop = 0.2F, .frontBottom = 0.08F, .under = 0.34F};
    constexpr Light kBright{.back = 0.1F, .front = 0.6F, .edge = 1.0F, .frontTop = 0.85F, .frontBottom = 0.5F, .under = 0.14F};

    RoundedRectStyle fading(const Color& from, const Color& to) {
      RoundedRectStyle style;
      style.fillMode = FillMode::LinearGradient;
      style.gradientDirection = GradientDirection::Vertical;
      style.gradientStops = {{{0.0F, from}, {1.0F, to}, {1.0F, to}, {1.0F, to}}};
      return style;
    }
  }

  Ledge::Ledge(float scale, std::string name, std::function<void()> open) : m_scale(scale) {
    const float s = scale;
    for (Box** box : {&m_top, &m_front, &m_light, &m_under}) addChild(ui::box({.out = box}));
    const auto label = [s](Label** out, ColorRole role, FontWeight weight) {
      return ui::label({.out = out, .fontSize = Tokens::typeFootnote.size * s, .fontWeight = weight,
                        .color = colorSpecFromRole(role), .maxLines = 1});
    };
    const bool opens = open != nullptr;
    auto button = ui::row({.out = &m_button, .align = FlexAlign::Center, .gap = Tokens::spaceP2 * s, .paddingH = Tokens::spaceP4 * s,
                           .radius = Style::scaledRadius(Tokens::radiusR4, s), .minHeight = Tokens::sizeHitMin * s,
                           .maxHeight = Tokens::sizeHitMin * s, .onClick = std::move(open),
                           .hoverFill = opens ? std::optional(colorSpecFromRole(ColorRole::Fill1)) : std::nullopt});
    button->addChild(label(&m_title, ColorRole::Label1, FontWeight::SemiBold));
    m_title->setText(name);
    if (opens) {
      button->addChild(ui::glyph({.out = &m_arrow, .glyph = "chevron-right", .glyphSize = Tokens::sizeSymbolInline * s,
                                  .color = colorSpecFromRole(ColorRole::Label1)}));
      button->setAccessible({.role = AccessibleRole::Button, .name = std::move(name)});
    }
    addChild(std::move(button));
    auto said = label(&m_name, ColorRole::Label1, FontWeight::SemiBold);
    said->setEllipsize(TextEllipsize::Middle);
    said->setVisible(false);
    addChild(std::move(said));
    addChild(label(&m_fact, ColorRole::Label2, FontWeight::Normal));
    addChild(label(&m_end, ColorRole::Label1, FontWeight::Medium));
    m_fact->setVisible(false);
    m_end->setVisible(false);
    m_palette = paletteChanged().connect([this] { applyPalette(); });
    applyPalette();
  }

  void Ledge::say(std::string name, std::string fact) {
    if (name == m_said && fact == m_fact->text()) return;
    m_said = std::move(name);
    m_button->setVisible(m_said.empty());
    m_name->setVisible(!m_said.empty());
    m_fact->setVisible(!m_said.empty() && !fact.empty());
    m_name->setText(m_said);
    m_fact->setText(fact);
    markLayoutDirty();
  }

  void Ledge::setTitle(std::string title) {
    m_title->setText(title);
    markLayoutDirty();
  }

  void Ledge::setEnd(std::string text) {
    m_end->setVisible(!text.empty());
    m_end->setText(text);
    markLayoutDirty();
  }

  void Ledge::applyPalette() {
    const bool bright = colorForRole(ColorRole::Label1, this).r < 0.5F;
    const Light& light = bright ? kBright : kDark;
    const auto white = [](float alpha) { return rgba(1.0F, 1.0F, 1.0F, alpha); };
    const Color shadow = colorForRole(ColorRole::Shadow, light.under, this);
    const Color clear = colorForRole(ColorRole::Shadow, 0.0F, this);
    m_top->setStyle(fading(white(light.back), white(light.front)));
    m_front->setStyle(fading(white(light.frontTop), white(light.frontBottom)));
    m_under->setStyle(fading(shadow, clear));
    m_light->setFill(white(light.edge));
  }

  void Ledge::doLayout(Renderer& renderer) {
    const float s = m_scale, w = width();
    const float top = Tokens::componentShelfLedgeTop * s, front = Tokens::componentShelfLedgeFront * s;
    const float under = Tokens::spaceP12 * s, edge = std::max(1.0F, s);
    m_top->setPosition(0.0F, 0.0F);
    m_top->setSize(w, top);
    m_front->setPosition(0.0F, top);
    m_front->setSize(w, front);
    m_light->setPosition(0.0F, top);
    m_light->setSize(w, edge);
    m_under->setPosition(0.0F, top + front);
    m_under->setSize(w, under);

    const auto middle = [&](Label& label) { return top + (front - label.height()) * 0.5F; };
    const auto side = [&](float x, float partW) { return Style::rtl() ? w - x - partW : x; };
    const float left = Tokens::spaceP16 * s;
    float right = w - left;
    if (m_end->visible()) {
      m_end->measure(renderer);
      right -= m_end->width();
      m_end->setPosition(side(right, m_end->width()), middle(*m_end));
      right -= Tokens::spaceP12 * s;
    }
    if (m_button->visible()) {
      const float x = left - Tokens::spaceP4 * s; // its text starts where the covers do
      (void)m_button->measure(renderer, {});
      m_button->layout(renderer);
      m_button->setPosition(side(x, m_button->width()), top + (front - m_button->height()) * 0.5F);
    }
    if (m_name->visible()) {
      float factW = 0.0F;
      if (m_fact->visible()) {
        m_fact->measure(renderer);
        factW = m_fact->width() + Tokens::spaceP8 * s;
      }
      m_name->setMaxWidth(std::max(1.0F, right - left - factW));
      m_name->measure(renderer);
      m_name->setPosition(side(left, m_name->width()), middle(*m_name));
      const float factX = left + m_name->width() + Tokens::spaceP8 * s;
      m_fact->setPosition(side(factX, m_fact->width()), middle(*m_fact));
    }
    Node::doLayout(renderer);
  }
}
