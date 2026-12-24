#include "shell/desktop/cards/widget_card.h"

#include "core/input/keybind_matcher.h"
#include "core/shared_worker.h"
#include "core/ui_phase.h"
#include "render/animation/animation_manager.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <linux/input-event-codes.h>
#include <utility>

namespace desktop_cards {

  namespace {

    using desktop_widgets::WidgetSize;

    // The tint of the desktop widgets' glass.
    constexpr float kTint = 0.8F;
    constexpr float kButtonFill = 0.18F;
    // What a control's fill gains under the pointer.
    constexpr float kHoverFill = 0.10F;

    struct TextSpec {
      float size = 0.0F;
      float line = 0.0F;
      FontWeight weight = FontWeight::Medium;
      // Letter spacing in em.
      float tracking = 0.0F;
      bool figures = false;
    };

    TextSpec fromToken(const Tokens::Type& token, FontWeight weight, bool figures = false) {
      return {token.size, token.line, weight, token.tracking, figures};
    }

    TextSpec textSpec(CardText style) {
      switch (style) {
      case CardText::Footnote:
        return fromToken(Tokens::typeFootnote, FontWeight::Medium);
      case CardText::Body:
        return fromToken(Tokens::typeBody, FontWeight::Medium);
      case CardText::Caption:
        return fromToken(Tokens::typeCaption, FontWeight::Medium, true);
      case CardText::Hero:
        return {48.0F, 48.0F, FontWeight::Light, -2.0F / 48.0F, true};
      case CardText::Title:
        return fromToken(Tokens::typeTitle3, FontWeight::SemiBold);
      case CardText::Button:
      case CardText::Track:
        return fromToken(Tokens::typeHeadline, FontWeight::SemiBold);
      case CardText::TrackMedium:
        return {17.0F, 20.0F, FontWeight::Medium, -0.2F / 17.0F, false};
      case CardText::TrackLarge:
        return fromToken(Tokens::typeTitle2, FontWeight::SemiBold);
      }
      return fromToken(Tokens::typeBody, FontWeight::Medium);
    }

    Color white(float alpha) { return Color{1.0F, 1.0F, 1.0F, alpha}; }

  } // namespace

  struct WidgetCard::Notice {
    Node* node = nullptr;
    Glyph* symbol = nullptr;
    Label* title = nullptr;
    Label* line = nullptr;
    std::unique_ptr<Button> button;
    Label* buttonText = nullptr;
    std::function<void()> onClick;
  };

  Node* WidgetCard::Button::node() const noexcept { return m_node; }

  void WidgetCard::Button::place(float unit, float x, float y, float width, float height, float radius) {
    m_width = width * unit;
    m_height = height * unit;
    m_radius = Style::scaledRadius(radius, unit);
    m_node->setPosition(std::round(x * unit), std::round(y * unit));
    m_node->setSize(m_width, m_height);
    m_fill->setPosition(0.0F, 0.0F);
    m_fill->setSize(m_width, m_height);
    m_fill->setRadius(m_radius);
    m_area->setPosition(0.0F, 0.0F);
    m_area->setFrameSize(m_width, m_height);
    syncRing();
  }

  void WidgetCard::Button::setName(std::string name) {
    m_area->setAccessible({.role = AccessibleRole::Button, .name = std::move(name), .actionName = "press"});
  }

  void WidgetCard::Button::setEnabled(bool enabled) {
    m_area->setEnabled(enabled);
    m_node->setOpacity(Style::enabledOpacity(enabled));
  }

  void WidgetCard::Button::setVisible(bool visible) {
    m_node->setVisible(visible);
    m_area->setEnabled(visible);
  }

  void WidgetCard::Button::setFill(float alpha) {
    m_alpha = alpha;
    applyFill();
  }

  void WidgetCard::Button::applyFill() {
    m_fill->setFill(white(m_alpha + (m_hoverShown && m_area->hovered() ? kHoverFill : 0.0F)));
  }

  void WidgetCard::Button::syncRing() {
    const float inset = m_ringInset;
    m_ring.sync(
        *m_node, FocusRing::wanted(m_area),
        {inset, inset, m_width - inset * 2.0F, m_height - inset * 2.0F, std::max(0.0F, m_radius - inset)}
    );
  }

  void WidgetCard::Button::setOnClick(std::function<void()> onClick) {
    m_area->setOnClick([onClick](const InputArea::PointerData& data) {
      if (data.button == BTN_LEFT && onClick) {
        onClick();
      }
    });
    m_area->setOnKeyDown([onClick = std::move(onClick)](const InputArea::KeyData& key) {
      if (key.pressed && onClick && KeybindMatcher::matches(KeybindAction::Validate, key.sym, key.modifiers)) {
        onClick();
      }
    });
  }

  WidgetCard::WidgetCard(WidgetSize size) : m_size(size) {
    setBackgroundStyle(colorSpecFromRole(ColorRole::SolidRegular, kTint), Tokens::radiusR24, 0.0F);
  }

  WidgetCard::~WidgetCard() = default;

  float WidgetCard::radiusScale() const noexcept { return m_radiusScale; }

  void WidgetCard::create() {
    auto root = ui::node({});
    m_content = root.get();
    m_ground = root->addChild(ui::node({}));
    m_body = root->addChild(ui::node({}));
    setRoot(std::move(root));
    m_cardButton = makeButton(*m_body, {});
    // The card itself shows no hover, and its ring stays inside the surface.
    m_cardButton->m_hoverShown = false;
    build(*m_body);
  }

  std::unique_ptr<WidgetCard::Button> WidgetCard::makeButton(Node& parent, std::function<void()> onClick) {
    auto button = std::make_unique<Button>();
    auto node = ui::node({});
    button->m_fill = static_cast<Box*>(node->addChild(ui::box({})));
    button->m_fill->setFill(white(0.0F));
    button->m_fill->setHitTestVisible(false);

    auto area = std::make_unique<InputArea>();
    InputArea* raw = area.get();
    Button* self = button.get();
    raw->setOnEnter([self](const InputArea::PointerData&) { self->applyFill(); });
    raw->setOnLeave([self] { self->applyFill(); });
    raw->setOnFocusGain([self] { self->syncRing(); });
    raw->setOnFocusLoss([self] { self->syncRing(); });
    raw->setOnFocusVisibleChange([self] { self->syncRing(); });
    raw->setFocusable(true);
    raw->setCursorShape(CursorShape::Pointer);
    raw->setZIndex(1);
    button->m_area = static_cast<InputArea*>(node->addChild(std::move(area)));
    button->m_node = parent.addChild(std::move(node));
    button->setOnClick(std::move(onClick));
    return button;
  }

  void WidgetCard::setCardAction(std::string name, std::function<void()> onClick) {
    m_cardButton->setOnClick(std::move(onClick));
    m_cardButton->setName(std::move(name));
  }

  Label* WidgetCard::addText(Node& parent) {
    auto label = std::make_unique<Label>();
    return static_cast<Label*>(parent.addChild(std::move(label)));
  }

  void WidgetCard::text(
      Label& label, Renderer& renderer, CardText style, std::string_view value, float x, float y, float maxWidth,
      float ink
  ) {
    label.setVisible(!value.empty());
    if (value.empty()) {
      label.setText({});
      return;
    }
    const TextSpec type = textSpec(style);
    const float scale = m_unit * m_textFit;
    label.setFontSize(type.size * scale);
    label.setFontWeight(type.weight);
    label.setTracking(type.tracking);
    label.setFontFeatures(type.figures ? "tnum" : "");
    label.setLineHeight(type.line * scale);
    label.setColor(white(ink));
    label.setMaxWidth(px(maxWidth));
    label.setMaxLines(1);
    label.setEllipsize(TextEllipsize::End);
    label.setText(value);
    label.measure(renderer);
    // The line stays centred on the mockup's line whatever the text size setting does to its box.
    label.setPosition(std::round(px(x)), std::round(px(y) - (label.height() - px(type.line)) * 0.5F));
  }

  void WidgetCard::textRight(
      Label& label, Renderer& renderer, CardText style, std::string_view value, float right, float y, float maxWidth,
      float ink
  ) {
    text(label, renderer, style, value, right - maxWidth, y, maxWidth, ink);
    if (!value.empty()) {
      label.setPosition(std::round(px(right) - label.width()), label.y());
    }
  }

  void WidgetCard::textCentred(
      Label& label, Renderer& renderer, CardText style, std::string_view value, float centre, float y, float maxWidth,
      float ink
  ) {
    text(label, renderer, style, value, centre - maxWidth * 0.5F, y, maxWidth, ink);
    if (!value.empty()) {
      label.setPosition(std::round(px(centre) - label.width() * 0.5F), label.y());
    }
  }

  void WidgetCard::showNotice(Renderer& renderer, const CardNotice& notice, std::function<void()> onClick) {
    if (notice.title.empty()) {
      if (m_notice != nullptr) {
        m_notice->node->setVisible(false);
        m_notice->button->setVisible(false);
      }
      return;
    }
    if (m_notice == nullptr) {
      m_notice = std::make_unique<Notice>();
      m_notice->node = m_body->addChild(ui::node({}));
      m_notice->symbol = static_cast<Glyph*>(m_notice->node->addChild(std::make_unique<Glyph>()));
      m_notice->title = addText(*m_notice->node);
      m_notice->line = addText(*m_notice->node);
      Notice* self = m_notice.get();
      m_notice->button = makeButton(*m_body, [self] {
        if (self->onClick) {
          self->onClick();
        }
      });
      m_notice->buttonText = addText(*m_notice->button->node());
    }
    Notice& view = *m_notice;
    view.onClick = std::move(onClick);
    view.node->setVisible(true);

    const bool small = m_size == WidgetSize::Small;
    const CardUnits units = cardUnits(m_size);
    // The large card holds the medium notice in its middle.
    const float top = m_size == WidgetSize::Large ? (units.height - 160.0F) * 0.5F : 0.0F;
    const float left = small ? 16.0F : 20.0F;
    const float width = units.width - 2.0F * left;

    view.symbol->setGlyph(notice.symbol);
    view.symbol->setGlyphSize(px(24.0F));
    view.symbol->setColor(white(0.9F));
    view.symbol->measure(renderer);
    view.symbol->setPosition(std::round(px(left)), std::round(px(top + left)));

    if (small) {
      text(*view.title, renderer, CardText::Track, notice.title, left, top + 50.0F, width);
      view.title->setMaxLines(2);
      view.title->measure(renderer);
      view.line->setVisible(false);
    } else {
      text(*view.title, renderer, CardText::Title, notice.title, left, top + 56.0F, width);
      text(*view.line, renderer, CardText::Footnote, notice.line, left, top + 78.0F, width, kInkSecondary);
    }

    view.button->setVisible(!notice.button.empty());
    if (notice.button.empty()) {
      return;
    }
    text(*view.buttonText, renderer, CardText::Button, notice.button, 0.0F, 8.0F, width - 24.0F);
    const float wanted = small ? width : std::min(width, std::max(104.0F, view.buttonText->width() / m_unit + 40.0F));
    view.button->place(m_unit, left, top + 112.0F, wanted, 32.0F, 16.0F);
    view.button->setFill(kButtonFill);
    view.button->setName(notice.button);
    view.buttonText->setPosition(
        std::round((px(wanted) - view.buttonText->width()) * 0.5F), view.buttonText->y()
    );
  }

  void WidgetCard::setGround(Painter painter) {
    m_painter = std::move(painter);
    ++m_request;
    m_painting = false;
    m_raster.reset();
    if (!m_painter) {
      m_rasterShown = false;
      if (m_renderer != nullptr) {
        dropGround(*m_renderer);
      }
      return;
    }
    paintGround();
  }

  void WidgetCard::paintGround() {
    if (!m_shown || !m_painter || m_painting || m_pixelsPerUnit <= 0.0F) {
      return;
    }
    m_painting = true;
    const std::uint64_t request = ++m_request;
    const float pixelsPerUnit = m_pixelsPerUnit;
    SharedWorker::instance().post<std::shared_ptr<const Raster>>(
        m_alive,
        [painter = m_painter, pixelsPerUnit] { return std::make_shared<const Raster>(painter(pixelsPerUnit)); },
        [this, request, pixelsPerUnit](std::shared_ptr<const Raster> raster) {
          // A newer request replaced this one.
          if (request != m_request) {
            return;
          }
          m_painting = false;
          m_raster = std::move(raster);
          m_rasterPixelsPerUnit = pixelsPerUnit;
          m_rasterShown = false;
          // The scale changed while it was painted: this one shows until the sharp one is there.
          if (std::abs(pixelsPerUnit - m_pixelsPerUnit) > 0.001F) {
            paintGround();
          }
          requestLayout();
        }
    );
  }

  void WidgetCard::showRaster(Renderer& renderer) {
    if (!m_shown || m_raster == nullptr || m_raster->empty()) {
      return;
    }
    const CardUnits units = cardUnits(m_size);
    const float inset = px(kGroundInset);
    const auto size = [&](Image& image) {
      image.setPosition(inset, inset);
      image.setSize(px(units.width) - inset * 2.0F, px(units.height) - inset * 2.0F);
      image.setRadius(std::max(0.0F, Style::scaledRadius(Tokens::radiusR24, m_unit) - inset));
    };
    // A ground that arrives while one is fading in waits for it, so a whole ground always lies on the glass.
    if (m_rasterShown || m_fade != 0) {
      for (Image* image : {m_previous, m_image}) {
        if (image != nullptr) {
          size(*image);
        }
      }
      return;
    }
    m_rasterShown = true;

    m_previous = m_image;
    auto image = std::make_unique<Image>();
    m_image = static_cast<Image*>(m_ground->addChild(std::move(image)));
    m_image->setFit(ImageFit::Stretch);
    size(*m_image);
    m_image->setSourceRaw(
        renderer, m_raster->rgba.data(), m_raster->rgba.size(), m_raster->width, m_raster->height,
        m_raster->width * 4, PixmapFormat::RGBA
    );
    // The first ground is there at once; only a change fades.
    if (m_previous == nullptr || m_animations == nullptr) {
      dropPrevious(renderer);
      groundShown(false);
      return;
    }
    groundShown(true);
    m_image->setOpacity(0.0F);
    m_fade = m_animations->animateSpring(
        0.0F, 1.0F, Style::spring(Tokens::springFade),
        [this](float value) {
          const float in = std::clamp(value, 0.0F, 1.0F);
          if (m_image != nullptr) {
            m_image->setOpacity(in);
          }
          // The one before leaves late: the two together stay about as dense as either alone.
          if (m_previous != nullptr) {
            m_previous->setOpacity(1.0F - in * in * in * in);
          }
        },
        [this] {
          m_fade = 0;
          if (m_renderer != nullptr) {
            dropPrevious(*m_renderer);
          }
          if (!m_rasterShown && m_raster != nullptr) {
            requestLayout();
          }
        },
        this
    );
    requestRedraw();
  }

  void WidgetCard::dropPrevious(Renderer& renderer) {
    if (m_previous != nullptr) {
      m_previous->clear(renderer);
      (void)m_ground->removeChild(m_previous);
      m_previous = nullptr;
    }
  }

  void WidgetCard::dropGround(Renderer& renderer) {
    if (m_fade != 0 && m_animations != nullptr) {
      m_animations->cancel(m_fade);
      m_fade = 0;
    }
    for (Image** image : {&m_previous, &m_image}) {
      if (*image != nullptr) {
        (*image)->clear(renderer);
        (void)m_ground->removeChild(*image);
        *image = nullptr;
      }
    }
    m_rasterShown = false;
    requestRedraw();
  }

  void WidgetCard::setShown(bool shown) {
    if (shown == m_shown) {
      return;
    }
    m_shown = shown;
    if (!shown) {
      m_timer.stop();
      // Freed while nobody sees it; the pixels of a finished painting stay for the next showing.
      if (m_renderer != nullptr) {
        dropGround(*m_renderer);
      }
      if (m_painting) {
        ++m_request;
        m_painting = false;
      }
      return;
    }
    requestLayout();
  }

  void WidgetCard::setCardVisible(bool visible) {
    if (Node* root = presentationRoot(); root != nullptr) {
      root->setVisible(visible);
    }
  }

  void WidgetCard::measureUnit(Renderer& renderer) {
    const CardUnits units = cardUnits(m_size);
    m_unit = m_boxWidth > 0.0F ? m_boxWidth / units.width : m_baseScale;
    m_radiusScale = Style::scaledRadius(1.0F);
    m_textFit = std::min(1.0F, 1.15F / std::max(renderer.textScale(), 0.01F));
    // The glass under the card takes the same corner.
    m_bgRadius = Style::scaledRadius(Tokens::radiusR24) * m_unit / std::max(m_baseScale, 0.01F);
    const float pixelsPerUnit = m_unit * renderer.renderScale();
    if (std::abs(pixelsPerUnit - m_pixelsPerUnit) > 0.001F) {
      m_pixelsPerUnit = pixelsPerUnit;
      if (m_raster != nullptr && std::abs(pixelsPerUnit - m_rasterPixelsPerUnit) > 0.001F) {
        m_painting = false;
        paintGround();
      }
    }
  }

  void WidgetCard::refresh(Renderer& renderer) {
    // The ground goes up first: what present() lays out may follow it.
    showRaster(renderer);
    present(renderer);
    if (m_painter && m_raster == nullptr) {
      paintGround();
    }
    schedule();
  }

  void WidgetCard::schedule() {
    m_timer.stop();
    if (!m_shown) {
      return;
    }
    if (const auto next = nextChange(); next.has_value()) {
      m_timer.start(*next, [this] { requestUpdate(); });
    }
  }

  void WidgetCard::layout(Renderer& renderer) {
    UiPhaseScope layoutPhase(UiPhase::Layout);
    m_inLayout = true;
    doLayout(renderer);
    applyBackground();
    m_inLayout = false;
  }

  void WidgetCard::doLayout(Renderer& renderer) {
    m_renderer = &renderer;
    measureUnit(renderer);
    const CardUnits units = cardUnits(m_size);
    const float width = px(units.width);
    const float height = px(units.height);
    m_content->setSize(width, height);
    m_ground->setSize(width, height);
    m_body->setSize(width, height);
    // The card's own focus ring sits inside the surface, which ends at the card's edge.
    m_cardButton->m_ringInset = px(Tokens::spaceP4);
    m_cardButton->place(m_unit, 0.0F, 0.0F, units.width, units.height, Tokens::radiusR24);
    (void)sync();
    refresh(renderer);
  }

  void WidgetCard::doUpdate(Renderer& renderer) {
    m_renderer = &renderer;
    if (sync()) {
      refresh(renderer);
      return;
    }
    showRaster(renderer);
    schedule();
  }

  void WidgetCard::doRebindRenderer(Renderer& renderer) { m_renderer = &renderer; }

} // namespace desktop_cards
