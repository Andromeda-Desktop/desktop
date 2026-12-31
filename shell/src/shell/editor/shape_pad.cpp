#include "shell/editor/shape_pad.h"

#include "design_tokens.h"
#include "render/core/renderer.h"
#include "tokens/editor.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace editor {
  namespace {

    const float& kKnob = Tokens::componentEditorKnob;
    // The knob keeps this far from the pad's edge.
    const float& kInset = Tokens::componentEditorKnobInset;
    const float& kDot = Tokens::componentEditorDot;
    // One key press.
    constexpr float kStep = 0.05F;

    Box* addBox(Node& parent) {
      auto box = ui::box({});
      box->setHitTestVisible(false);
      return static_cast<Box*>(parent.addChild(std::move(box)));
    }

    Label* addName(Node& parent) {
      auto label = ui::label({
          .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::Label3), .maxLines = 1
      });
      label->setHitTestVisible(false);
      return static_cast<Label*>(parent.addChild(std::move(label)));
    }

  } // namespace

  ShapePad::ShapePad() {
    m_ground = addBox(*this);
    for (Box*& dot : m_dots) {
      dot = addBox(*this);
    }
    m_top = addName(*this);
    m_bottom = addName(*this);
    m_across = addBox(*this);
    m_down = addBox(*this);
    m_knob = addBox(*this);
    setFocusable(true);
    setTabStop(true);
    setTabFocusKey("editor-shape");
    setCursorShape(CursorShape::Pointer);
    setOnPress([this](const PointerData& data) {
      if (data.button != BTN_LEFT) {
        return;
      }
      if (data.pressed) {
        m_held = true;
        follow(data.localX, data.localY);
      } else if (std::exchange(m_held, false) && m_settled) {
        m_settled();
      }
    });
    setOnMotion([this](const PointerData& data) {
      if (m_held) {
        follow(data.localX, data.localY);
      }
    });
    setOnCancel([this] {
      if (std::exchange(m_held, false) && m_settled) {
        m_settled();
      }
    });
    setOnKeyDown([this](const KeyData& key) {
      switch (key.sym) {
      case XKB_KEY_Left:
        step(-kStep, 0.0F);
        break;
      case XKB_KEY_Right:
        step(kStep, 0.0F);
        break;
      case XKB_KEY_Up:
        step(0.0F, kStep);
        break;
      case XKB_KEY_Down:
        step(0.0F, -kStep);
        break;
      default:
        break;
      }
    });
    setOnFocusVisibleChange([this] { placeKnob(); });
  }

  void ShapePad::setValue(float x, float y) {
    const float nextX = m_hasX ? std::clamp(x, 0.0F, 1.0F) : 0.5F;
    const float nextY = m_hasY ? std::clamp(y, 0.0F, 1.0F) : 0.5F;
    if (m_held || (nextX == m_x && nextY == m_y)) {
      return;
    }
    m_x = nextX;
    m_y = nextY;
    placeKnob();
  }

  void ShapePad::setAxes(bool x, bool y) {
    m_hasX = x;
    m_hasY = y;
  }

  void ShapePad::setNames(const std::string& top, const std::string& bottom) {
    m_top->setText(top);
    m_bottom->setText(bottom);
  }

  void ShapePad::follow(float localX, float localY) {
    const float inset = kInset * m_scale;
    const float x = (localX - inset) / std::max(1.0F, width() - 2.0F * inset);
    const float y = 1.0F - (localY - inset) / std::max(1.0F, height() - 2.0F * inset);
    m_x = m_hasX ? std::clamp(x, 0.0F, 1.0F) : 0.5F;
    m_y = m_hasY ? std::clamp(y, 0.0F, 1.0F) : 0.5F;
    placeKnob();
    if (m_change) {
      m_change(m_x, m_y);
    }
  }

  void ShapePad::step(float dx, float dy) {
    const float x = m_hasX ? std::clamp(m_x + dx, 0.0F, 1.0F) : m_x;
    const float y = m_hasY ? std::clamp(m_y + dy, 0.0F, 1.0F) : m_y;
    if (x == m_x && y == m_y) {
      return;
    }
    m_x = x;
    m_y = y;
    placeKnob();
    if (m_change) {
      m_change(m_x, m_y);
    }
    if (m_settled) {
      m_settled();
    }
  }

  void ShapePad::arrange(Renderer& renderer, float width, float height, float scale) {
    m_scale = scale;
    setSize(width, height);
    m_ground->setSize(width, height);
    m_ground->setRadius(Style::scaledRadius(Tokens::radiusR16, scale));
    m_ground->setFill(colorSpecFromRole(ColorRole::Fill1));
    const float dot = kDot * scale;
    for (std::size_t i = 0; i < m_dots.size(); ++i) {
      const auto column = static_cast<float>(i % kColumns + 1);
      const auto row = static_cast<float>(i / kColumns + 1);
      m_dots[i]->setSize(dot, dot);
      m_dots[i]->setRadius(dot * 0.5F);
      m_dots[i]->setFill(colorSpecFromRole(ColorRole::Fill3));
      m_dots[i]->setPosition(
          column * width / static_cast<float>(kColumns + 1) - dot * 0.5F,
          row * height / static_cast<float>(kRows + 1) - dot * 0.5F
      );
    }
    for (Label* name : {m_top, m_bottom}) {
      name->setFontSize(Tokens::typeCaption.size * scale);
      name->setMaxWidth(width - 2.0F * Tokens::spaceP8 * scale);
      name->measure(renderer);
    }
    const float gap = Tokens::spaceP4 * scale;
    m_top->setPosition(std::round((width - m_top->width()) * 0.5F), gap);
    m_bottom->setPosition(
        std::round((width - m_bottom->width()) * 0.5F), std::round(height - gap - m_bottom->height())
    );
    placeKnob();
  }

  void ShapePad::placeKnob() {
    const float inset = kInset * m_scale;
    const float x = inset + m_x * std::max(0.0F, width() - 2.0F * inset);
    const float y = inset + (1.0F - m_y) * std::max(0.0F, height() - 2.0F * inset);
    const float edge = Tokens::spaceP4 * m_scale;
    const float line = std::max(1.0F, m_scale);
    const float across = std::max(0.0F, width() - 2.0F * edge);
    const float down = std::max(0.0F, height() - 2.0F * edge);
    m_across->setVisible(m_hasY);
    m_across->setSize(across, line);
    m_across->setPosition(edge, y - line * 0.5F);
    m_down->setVisible(m_hasX);
    m_down->setSize(line, down);
    m_down->setPosition(x - line * 0.5F, edge);
    for (Box* cross : {m_across, m_down}) {
      cross->setFill(colorSpecFromRole(ColorRole::Fill3));
    }
    const float knob = kKnob * m_scale;
    m_knob->setSize(knob, knob);
    m_knob->setRadius(knob * 0.5F);
    m_knob->setFill(colorSpecFromRole(ColorRole::Label1));
    const bool ring = focused() && InputDispatcher::focusVisible();
    m_knob->setBorder(
        ring ? colorSpecFromRole(ColorRole::Accent) : clearColorSpec(), ring ? Style::focusRingWidth * m_scale : 0.0F
    );
    m_knob->setPosition(x - knob * 0.5F, y - knob * 0.5F);
    markPaintDirty();
  }

} // namespace editor
