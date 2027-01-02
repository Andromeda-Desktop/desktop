#include "app/app_popover.h"

#include "render/animation/motion_service.h"
#include "render/scene/node.h"
#include "ui/controls/box.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>

namespace {

  constexpr float kFaceScale = 0.92F; // rulebook 7.4: a face that leaves or arrives in a Morph

  [[nodiscard]] float lerp(float a, float b, float t) { return a + (b - a) * t; }

  // The scale of a face while `shown` of it is there; with reduced motion it only fades.
  [[nodiscard]] float faceScale(float shown) {
    return MotionService::instance().reduced() ? 1.0F : lerp(kFaceScale, 1.0F, shown);
  }

} // namespace

AppPopover::AppPopover(Display& display, RenderContext& renderContext) {
  initializeBase(display, m_settings, renderContext);
}

AppPopover::~AppPopover() { destroyPopup(); }

void AppPopover::open(Request request) {
  if (request.parent == nullptr || !request.content) {
    return;
  }
  m_request = std::move(request);
  m_settings.scale = m_request.scale;
  const PopupSurfaceConfig config = popupConfig();
  if (!openPopupAsChild(config, PopupParent{.surface = m_request.parent, .serial = m_request.serial})) {
    destroyPopup();
  }
}

void AppPopover::buildCard(Node& root) {
  clearMotion();
  const float s = m_request.scale;
  m_panelShadow =
      popup_chrome::addShadow(root, m_surface.get(), m_chrome, shadowStyle(), Style::scaledMenuRadius(s));
  // An app popover is an over-plane surface: the menu's thick glass and hairline (rulebook 5, 9.9 popover).
  m_bgNode = popup_chrome::addCardBackground(root, m_chrome, s, false);
  const popup_chrome::CardShape shape = popup_chrome::menuCardShape(m_chrome, s, false);
  m_glassRect = shape.rect;
  const auto [originX, originY] = fixedPoint(shape.rect);
  root.setTransformOrigin(originX, originY);
  m_openScale = kFaceScale;
  m_openOpacity = 0.0F;
  if (m_surface != nullptr) {
    m_cardGlass.build(*m_surface, shape, *m_bgNode, root, originX, originY, m_openScale, m_openOpacity);
  }
  // Grow from the anchor corner (P10); reduced motion jumps the scale and keeps the fade.
  m_openScaleAnim = m_animations.animateSpatial(
      m_openScale, 1.0F, Style::spring(Tokens::springOpen),
      [this](float v) {
        m_openScale = v;
        applyOpenTransform();
      },
      [this] { m_openScaleAnim = 0; }
  );
  m_openOpacityAnim = m_animations.animateSpring(
      m_openOpacity, 1.0F, Style::spring(Tokens::springFade),
      [this](float v) {
        m_openOpacity = v;
        applyOpenTransform();
      },
      [this] { m_openOpacityAnim = 0; }
  );
  root.setScale(m_openScale);
  root.setOpacity(m_openOpacity);
}

void AppPopover::applyOpenTransform() {
  if (m_sceneRoot == nullptr) {
    return;
  }
  m_sceneRoot->setScale(m_openScale);
  m_sceneRoot->setOpacity(m_openOpacity);
  m_cardGlass.apply(m_openScale, m_openOpacity);
  requestRedraw();
}

popup_motion::Rect AppPopover::cardRect() const {
  const popup_motion::Rect rest = DialogPopupHost::cardRect();
  if (!m_morphing) {
    return rest;
  }
  const Corner corner = fixedCorner();
  const float w = m_cardWidth;
  const float h = m_cardHeight;
  return {corner.right ? rest.x + rest.width - w : rest.x, corner.bottom ? rest.y + rest.height - h : rest.y, w, h};
}

AppPopover::Corner AppPopover::fixedCorner() const {
  // The side the compositor placed the surface on, which a flip may have turned around.
  const auto surfaceCenter = [](std::int32_t at, std::uint32_t size) {
    return static_cast<float>(at) + static_cast<float>(size) * 0.5F;
  };
  const auto anchorCenter = [](std::int32_t at, std::int32_t size) {
    return static_cast<float>(at) + static_cast<float>(std::max(1, size)) * 0.5F;
  };
  if (m_request.side == Side::Beside) {
    const bool right = m_surface != nullptr
        ? surfaceCenter(m_surface->configuredX(), m_surface->width()) > anchorCenter(m_request.anchorX, m_request.anchorWidth)
        : true;
    return {.right = !right, .bottom = true};
  }
  const bool below = m_surface != nullptr
      ? surfaceCenter(m_surface->configuredY(), m_surface->height()) > anchorCenter(m_request.anchorY, m_request.anchorHeight)
      : m_request.side == Side::Below;
  return {.right = true, .bottom = !below};
}

std::pair<float, float> AppPopover::fixedPoint(const popup_motion::Rect& card) const {
  const Corner corner = fixedCorner();
  return {corner.right ? card.x + card.width : card.x, corner.bottom ? card.y + card.height : card.y};
}

void AppPopover::populateContent(Node* contentParent, std::uint32_t /*width*/, std::uint32_t /*height*/) {
  m_parent = contentParent;
  m_parent->setClipChildren(true);
  m_body = contentParent->addChild(m_request.content(m_request.scale));
}

void AppPopover::layoutSheet(float contentWidth, float contentHeight) {
  // Each face keeps its own size while the card morphs between them.
  if (m_body != nullptr) {
    if (auto* follower = dynamic_cast<Follower*>(m_body)) {
      follower->cardAt(m_morphing && m_kept ? std::clamp(morphTravel(), 0.0F, 1.0F) : 1.0F);
    }
    // While it morphs, the surface holds the larger of the two sizes: what stays takes the card's own.
    const float width = m_kept ? m_cardWidth : std::floor(m_request.width);
    const float height = m_kept ? m_cardHeight : std::floor(m_request.height);
    m_body->setSize(m_morphing ? std::max(1.0F, width) : contentWidth, m_morphing ? std::max(1.0F, height) : contentHeight);
    m_body->layout(renderer());
  }
  if (m_outgoing != nullptr) {
    m_outgoing->setSize(m_outgoingWidth, m_outgoingHeight);
    m_outgoing->layout(renderer());
  }
  if (m_parent != nullptr) {
    m_parent->setClipRadii(Radii(Style::scaledMenuRadius(m_request.scale)));
  }
  // The surface may have changed size under the card: the glass and the Grow origin follow the card in surface
  // coordinates.
  const popup_motion::Rect card = cardRect();
  if (card.x != m_glassRect.x || card.y != m_glassRect.y || card.width != m_glassRect.width
      || card.height != m_glassRect.height) {
    m_glassRect = card;
    const auto [originX, originY] = fixedPoint(card);
    if (m_sceneRoot != nullptr) {
      m_sceneRoot->setTransformOrigin(originX, originY);
    }
    m_cardGlass.reshape(card, originX, originY, m_openScale, m_openOpacity);
  }
}

PopupSurfaceConfig AppPopover::popupConfig() const { return popupConfig(m_request.width, m_request.height); }

PopupSurfaceConfig AppPopover::popupConfig(float requestWidth, float requestHeight) const {
  // Flips first, then slides back on screen; one taller than the screen is cut at the bottom, keeping its top.
  constexpr std::uint32_t kOnScreen = PopupConstraint::SlideX | PopupConstraint::SlideY | PopupConstraint::ResizeY;
  const auto width = static_cast<std::uint32_t>(std::max(1.0F, requestWidth));
  const auto height = static_cast<std::uint32_t>(std::max(1.0F, requestHeight));
  if (m_request.side == Side::Beside) {
    return PopupSurfaceConfig{
        .anchorX = m_request.anchorX,
        .anchorY = m_request.anchorY,
        .anchorWidth = std::max(1, m_request.anchorWidth),
        .anchorHeight = std::max(1, m_request.anchorHeight),
        .width = width,
        .height = height,
        .anchor = PopupAnchor::BottomRight,
        .gravity = PopupGravity::TopRight,
        .constraintAdjustment = kOnScreen | PopupConstraint::FlipX,
        .offsetX = static_cast<std::int32_t>(Tokens::spaceP8 * m_request.scale),
        .offsetY = 0,
        .serial = m_request.serial,
        .grab = true,
    };
  }
  if (m_request.side == Side::Above) {
    return PopupSurfaceConfig{
        .anchorX = m_request.anchorX,
        .anchorY = m_request.anchorY,
        .anchorWidth = std::max(1, m_request.anchorWidth),
        .anchorHeight = std::max(1, m_request.anchorHeight),
        .width = width,
        .height = height,
        .anchor = PopupAnchor::TopRight,
        .gravity = PopupGravity::TopLeft,
        .constraintAdjustment = kOnScreen | PopupConstraint::FlipY,
        .offsetX = 0,
        .offsetY = -static_cast<std::int32_t>(Tokens::spaceP8 * m_request.scale),
        .serial = m_request.serial,
        .grab = true,
    };
  }
  // Under the control, its right edges lined up.
  return PopupSurfaceConfig{
      .anchorX = m_request.anchorX,
      .anchorY = m_request.anchorY,
      .anchorWidth = std::max(1, m_request.anchorWidth),
      .anchorHeight = std::max(1, m_request.anchorHeight),
      .width = width,
      .height = height,
      .anchor = PopupAnchor::BottomRight,
      .gravity = PopupGravity::BottomLeft,
      .constraintAdjustment = kOnScreen | PopupConstraint::FlipY,
      .offsetX = 0,
      .offsetY = static_cast<std::int32_t>(Tokens::spaceP8 * m_request.scale),
      .serial = m_request.serial,
      .grab = true,
  };
}

void AppPopover::resize(std::int32_t anchorX, std::int32_t anchorY, std::int32_t anchorWidth, std::int32_t anchorHeight,
                        float width, float height, Content content) {
  if (!isOpen()) {
    return;
  }
  const PopupSurfaceConfig before = popupConfig();
  m_request.anchorX = anchorX;
  m_request.anchorY = anchorY;
  m_request.anchorWidth = anchorWidth;
  m_request.anchorHeight = anchorHeight;
  m_request.width = width;
  m_request.height = height;
  const PopupSurfaceConfig after = popupConfig();
  // A running Morph takes every step, so the surface keeps holding the card it is drawing.
  const bool sized = after.width != before.width || after.height != before.height;
  if ((sized || m_morphing || content == Content::Replaced) && m_sceneRoot != nullptr && m_parent != nullptr) {
    morphTo(static_cast<float>(after.width), static_cast<float>(after.height), content);
    return;
  }
  resizePopup(after);
  if (content == Content::Kept) {
    focusContent();
    requestLayout();
    return;
  }
  refresh();
}

void AppPopover::morphTo(float width, float height, Content content) {
  const popup_motion::Rect card = cardRect();
  m_fromWidth = card.width;
  m_fromHeight = card.height;
  m_cardWidth = card.width;
  m_cardHeight = card.height;
  m_morphing = true;
  m_kept = content == Content::Kept && m_body != nullptr;

  if (m_kept) {
    if (auto* follower = dynamic_cast<Follower*>(m_body)) {
      follower->cardLeaves();
    }
    m_incomingStarted = m_incomingStarted || m_outgoing == nullptr;
  } else if (content == Content::Same) {
    // The same content at another size: the card reveals or clips it as it moves; no face crosses.
    if (m_body != nullptr) {
      m_parent->removeChild(m_body);
    }
    m_body = m_parent->addChild(m_request.content(m_request.scale));
    if (m_incomingAnim == 0) {
      m_incomingStarted = true;
    } else {
      m_body->setTransformOrigin(0.0F, 0.0F);
      m_body->setOpacity(0.0F);
      m_body->setScale(faceScale(0.0F));
    }
  } else {
    crossFaces();
  }
  focusContent(); // while the face still fades in: the next letter is for it

  // The surface holds the larger of both sizes until the card settles, so the card never clips.
  resizePopup(popupConfig(std::max(width, m_cardWidth), std::max(height, m_cardHeight)));

  const bool grows = width * height >= m_cardWidth * m_cardHeight;
  const auto spring = Style::spring(grows ? Tokens::springMorph : Tokens::springCollapse);
  // Retarget, never restart: a second step mid-Morph keeps the card's velocity. Completion comes on a later tick.
  m_widthAnim = m_animations.drive(
      m_widthAnim, m_cardWidth, width, spring,
      [this](float v) {
        m_cardWidth = v;
        onMorphStep();
      },
      [this] {
        m_widthAnim = 0;
        settleMorph();
      },
      nullptr, 0.0F, Unit::Px, true
  );
  m_heightAnim = m_animations.drive(
      m_heightAnim, m_cardHeight, height, spring,
      [this](float v) {
        m_cardHeight = v;
        onMorphStep();
      },
      [this] {
        m_heightAnim = 0;
        settleMorph();
      },
      nullptr, 0.0F, Unit::Px, true
  );
  requestLayout();
}

void AppPopover::crossFaces() {
  // The face on screen leaves and takes no more input; one still fading out from an earlier step goes at once.
  dropOutgoing();
  m_animations.cancel(m_incomingAnim);
  m_incomingAnim = 0;
  m_outgoing = m_body;
  if (m_outgoing != nullptr) {
    m_outgoing->setHitTestVisible(false);
    m_outgoingWidth = m_outgoing->width();
    m_outgoingHeight = m_outgoing->height();
    m_outgoing->setTransformOrigin(0.0F, 0.0F);
    const float start = m_outgoing->opacity();
    m_outgoingAnim = m_animations.animateSpring(
        start, 0.0F, Style::spring(Tokens::springFadeOut),
        [this, start](float v) {
          if (m_outgoing != nullptr) {
            m_outgoing->setOpacity(v);
            m_outgoing->setScale(faceScale(start > 0.0F ? v / start : 0.0F));
          }
        },
        [this] {
          m_outgoingAnim = 0;
          dropOutgoing();
        }
    );
  }
  // A hovered row of the old face would still take a click that hits nothing else.
  m_inputDispatcher.forgetHover(m_inputDispatcher.hoveredArea());
  // The new face takes input once it shows.
  m_body = m_parent->addChild(m_request.content(m_request.scale));
  m_body->setHitTestVisible(false);
  m_body->setTransformOrigin(0.0F, 0.0F);
  m_body->setOpacity(0.0F);
  m_body->setScale(faceScale(0.0F));
  m_incomingStarted = false;
}

void AppPopover::onMorphStep() {
  // The new face comes in once the card has covered half its travel on the axis that moves most (7.4).
  if (!m_incomingStarted && morphTravel() >= 0.5F) {
    startIncoming();
  }
  requestLayout();
}

float AppPopover::morphTravel() const {
  const float dw = std::abs(std::max(1.0F, std::floor(m_request.width)) - m_fromWidth);
  const float dh = std::abs(std::max(1.0F, std::floor(m_request.height)) - m_fromHeight);
  return dw >= dh ? (dw > 0.0F ? std::abs(m_cardWidth - m_fromWidth) / dw : 1.0F)
                  : std::abs(m_cardHeight - m_fromHeight) / dh;
}

void AppPopover::startIncoming() {
  if (m_incomingStarted || m_body == nullptr) {
    return;
  }
  m_incomingStarted = true;
  m_body->setHitTestVisible(true);
  m_inputDispatcher.syncPointerHover();
  m_incomingAnim = m_animations.animateSpring(
      0.0F, 1.0F, Style::spring(Tokens::springFade),
      [this](float v) {
        if (m_body != nullptr) {
          m_body->setOpacity(v);
          m_body->setScale(faceScale(v));
        }
      },
      [this] { m_incomingAnim = 0; }
  );
}

void AppPopover::settleMorph() {
  if (!m_morphing || m_widthAnim != 0 || m_heightAnim != 0) {
    return;
  }
  startIncoming();
  m_morphing = false;
  resizePopup(popupConfig());
}

void AppPopover::dropOutgoing() {
  m_animations.cancel(m_outgoingAnim);
  m_outgoingAnim = 0;
  if (m_outgoing != nullptr && m_parent != nullptr) {
    m_parent->removeChild(m_outgoing);
  }
  m_outgoing = nullptr;
}

void AppPopover::clearMotion() {
  for (AnimationManager::Id* id :
       {&m_widthAnim, &m_heightAnim, &m_outgoingAnim, &m_incomingAnim, &m_openScaleAnim, &m_openOpacityAnim}) {
    m_animations.cancel(*id);
    *id = 0;
  }
  m_morphing = false;
  m_kept = false;
  m_incomingStarted = false;
  m_outgoing = nullptr;
  m_cardGlass.reset();
}

namespace {
  InputArea* focusArea(Node* node) {
    // What is on its way out does not get the keyboard back.
    if (node == nullptr || !node->visible() || node->excludeSubtreeFromTabOrder()) {
      return nullptr;
    }
    if (auto* area = dynamic_cast<InputArea*>(node); area != nullptr && area->tabFocusKey() == AppPopover::kFocusKey) {
      return area;
    }
    for (const auto& child : node->children()) {
      if (InputArea* found = focusArea(child.get())) {
        return found;
      }
    }
    return nullptr;
  }
} // namespace

InputArea* AppPopover::initialFocusArea() {
  auto* handler = dynamic_cast<KeyHandler*>(m_body);
  InputArea* area = handler != nullptr ? handler->popoverFocus() : nullptr;
  return area != nullptr ? area : focusArea(m_body);
}

void AppPopover::refresh() {
  if (!isOpen() || m_parent == nullptr) {
    return;
  }
  if (m_body != nullptr) {
    m_parent->removeChild(m_body);
  }
  m_body = m_parent->addChild(m_request.content(m_request.scale));
  if (m_morphing && !m_incomingStarted) {
    // A rebuild mid-Morph keeps the incoming face hidden until its fade starts.
    m_body->setHitTestVisible(false);
    m_body->setTransformOrigin(0.0F, 0.0F);
    m_body->setOpacity(0.0F);
    m_body->setScale(faceScale(0.0F));
  }
  focusContent();
  requestLayout();
}

void AppPopover::focusContent() {
  if (InputArea* area = initialFocusArea()) {
    m_inputDispatcher.setFocus(area);
  }
}

bool AppPopover::preDispatchKeyboard(const KeyboardEvent& event) {
  if (m_morphing && !m_incomingStarted) {
    return false; // the new face does not show yet: its keys wait, the popover's own (Escape) still act
  }
  auto* handler = dynamic_cast<KeyHandler*>(m_body);
  return handler != nullptr && handler->handlePopoverKey(event);
}

void AppPopover::onSheetClose() {
  clearMotion();
  m_parent = nullptr;
  m_body = nullptr;
}

void AppPopover::onClosed() {
  if (m_closed) {
    m_closed();
  }
}

popup_return::Motion AppPopover::returnMotion() const {
  // The corner the card grew from: m_request is already the next popover's when that one replaces this.
  return {
      .originX = m_sceneRoot->transformOriginX(),
      .originY = m_sceneRoot->transformOriginY(),
      .scale = m_openScale,
      .opacity = m_openOpacity,
      .scaleVelocity = m_animations.velocity(m_openScaleAnim),
      .opacityVelocity = m_animations.velocity(m_openOpacityAnim),
  };
}

std::optional<popup_chrome::CardShape> AppPopover::returnGlass() const {
  popup_chrome::CardShape shape = popup_chrome::menuCardShape(m_chrome, m_settings.scale, false);
  shape.rect = m_glassRect;
  return shape;
}
