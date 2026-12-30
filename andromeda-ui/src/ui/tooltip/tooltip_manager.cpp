#include "ui/tooltip/tooltip_manager.h"

#include "core/deferred_call.h"
#include "core/log.h"
#include "core/ui_phase.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "render/scene/node.h"
#include "ui/builders.h"
#include "ui/controls/context_menu_popup.h"
#include "ui/palette.h"
#include "ui/popup_chrome.h"
#include "ui/style.h"
#include "platform/display.h"
#include "platform/popup.h"
#include "tokens/tooltip.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>
#include <utility>

namespace {

  constexpr Logger kLog("tooltip");

  constexpr float kMaxContentWidth = 280.0F;
  constexpr int kMaxTextLines = 3;
  constexpr float kTableMinPeerColumnWidth = 80.0F;
  TOKENS_LIVE(kHeight, Tokens::componentTooltipHeight);
  TOKENS_LIVE(kPadH, Tokens::componentTooltipPaddingX);
  TOKENS_LIVE(kPadV, Style::spaceXs);
  TOKENS_LIVE(kLineHeight, Tokens::typeFootnote.line);
  TOKENS_LIVE(kOffset, Tokens::componentTooltipOffset);
  TOKENS_LIVE(kPreview, Tokens::componentTooltipPreview);
  TOKENS_LIVE(kTableColumnGap, Style::spaceMd);
  constexpr float kBorder = Style::borderWidth;
  // Tabular figures keep the value column still while a rate or percent ticks.
  constexpr std::string_view kValueFeatures = "tnum";

  std::chrono::milliseconds showDelay() { return std::chrono::milliseconds(Tokens::componentTooltipDelayMs); }

  bool isInsideSubtree(const Node* node, const Node* root) {
    for (const Node* cur = node; cur != nullptr; cur = cur->parent()) {
      if (cur == root) {
        return true;
      }
    }
    return false;
  }

  TextFont valueFont() { return {.weight = FontWeight::Normal, .family = {}, .features = std::string(kValueFeatures)}; }

  std::unique_ptr<Label> makeTooltipTextLabel(std::string_view text, float fontSize, float maxWidth) {
    return ui::label({
        .text = std::string(text),
        .fontSize = fontSize,
        .color = colorSpecFromRole(ColorRole::Label1),
        .maxWidth = maxWidth,
        .maxLines = kMaxTextLines,
    });
  }

  struct PreviewLayout {
    float imageW = 0.0F;
    float imageH = 0.0F;
    std::unique_ptr<Label> title;
    std::unique_ptr<Label> detail;
    float w = 0.0F;
    float h = 0.0F;
  };

  // Image on top (long edge kPreview), then the title and the detail line; the widest part sets the width.
  PreviewLayout layoutPreview(Renderer& renderer, const TooltipPreview& preview, float scale) {
    PreviewLayout l;
    const float maxW = kMaxContentWidth * scale;
    const float fontSize = Style::fontSizeCaption * scale;
    if (preview.image.valid() && preview.image.width > 0 && preview.image.height > 0) {
      const float k = kPreview * scale / static_cast<float>(std::max(preview.image.width, preview.image.height));
      l.imageW = std::round(static_cast<float>(preview.image.width) * k);
      l.imageH = std::round(static_cast<float>(preview.image.height) * k);
      l.w = l.imageW;
      l.h = l.imageH + kPadV * scale;
    }
    const auto line = [&](const std::string& text, ColorRole role) {
      auto label = ui::label({
          .text = text,
          .fontSize = fontSize,
          .color = colorSpecFromRole(role),
          .maxWidth = maxW,
          .maxLines = 1,
          .ellipsize = TextEllipsize::Middle,
      });
      label->measure(renderer);
      l.w = std::max(l.w, label->width());
      l.h += label->height();
      return label;
    };
    l.title = line(preview.title, ColorRole::Label1);
    if (!preview.detail.empty()) {
      l.detail = line(preview.detail, ColorRole::Label2);
    }
    return l;
  }

  struct TableColumnWidths {
    float key = 0.0F;
    float value = 0.0F;
  };

  TableColumnWidths fitTableColumns(float naturalKeyW, float naturalValueW) {
    const float availableW = std::max(0.0F, kMaxContentWidth - kTableColumnGap);
    if (availableW <= 0.0F) {
      return {};
    }

    const float halfW = availableW * 0.5F;
    const float peerReserveW = std::min(kTableMinPeerColumnWidth, halfW);
    const float columnMaxW = std::max(0.0F, availableW - peerReserveW);

    TableColumnWidths widths{
        .key = std::min(naturalKeyW, halfW),
        .value = std::min(naturalValueW, halfW),
    };

    float remainingW = std::max(0.0F, availableW - widths.key - widths.value);
    if (remainingW <= 0.0F) {
      return widths;
    }

    float keyNeed = std::max(0.0F, std::min(naturalKeyW, columnMaxW) - widths.key);
    float valueNeed = std::max(0.0F, std::min(naturalValueW, columnMaxW) - widths.value);
    const float totalNeed = keyNeed + valueNeed;
    if (totalNeed <= 0.0F) {
      return widths;
    }

    const float keyDelta = std::min(keyNeed, remainingW * (keyNeed / totalNeed));
    widths.key += keyDelta;
    remainingW -= keyDelta;
    keyNeed -= keyDelta;

    const float valueDelta = std::min(valueNeed, remainingW);
    widths.value += valueDelta;
    remainingW -= valueDelta;

    if (remainingW > 0.0F && keyNeed > 0.0F) {
      widths.key += std::min(keyNeed, remainingW);
    }

    return widths;
  }

  PopupSurfaceConfig buildTooltipAnchorConfig(const InputArea* area, float originX, float originY) {
    const Node* anchorNode = area->tooltipAnchorNode();
    const Node* boundsNode = anchorNode != nullptr ? anchorNode : area;
    float absX = 0.0F;
    float absY = 0.0F;
    Node::absolutePosition(boundsNode, absX, absY);
    absX -= originX;
    absY -= originY;

    TooltipAnchorInsets inset{};
    if (area->hasTooltipAnchorInsets()) {
      inset = area->tooltipAnchorInsets();
    }
    const float iconX = absX + inset.left;
    const float iconY = absY + inset.top;
    const float iconW = std::max(1.0F, boundsNode->width() - inset.left - inset.right);
    const float iconH = std::max(1.0F, boundsNode->height() - inset.top - inset.bottom);

    const auto gap = static_cast<std::int32_t>(std::lround(kOffset));

    float anchorX = absX;
    float anchorY = absY;
    float anchorW = boundsNode->width();
    float anchorH = boundsNode->height();
    PopupAnchor anchor = PopupAnchor::Bottom;
    PopupGravity gravity = PopupGravity::Bottom;
    std::int32_t offsetX = 0;
    auto offsetY = gap;
    std::uint32_t constraintAdjustment =
        PopupConstraint::FlipY | PopupConstraint::SlideX;

    switch (area->tooltipPlacement()) {
    case TooltipPlacement::Above:
      anchorX = iconX;
      anchorY = iconY;
      anchorW = iconW;
      anchorH = 1.0F;
      anchor = PopupAnchor::Top;
      gravity = PopupGravity::Top;
      offsetY = -gap;
      constraintAdjustment = PopupConstraint::SlideX;
      break;
    case TooltipPlacement::Below:
      anchorX = iconX;
      anchorY = iconY + iconH;
      anchorW = iconW;
      anchorH = 1.0F;
      anchor = PopupAnchor::Bottom;
      gravity = PopupGravity::Bottom;
      offsetY = gap;
      constraintAdjustment = PopupConstraint::SlideX;
      break;
    case TooltipPlacement::Left:
      anchorX = iconX;
      anchorY = iconY;
      anchorW = 1.0F;
      anchorH = iconH;
      anchor = PopupAnchor::Left;
      gravity = PopupGravity::Left;
      offsetX = -gap;
      offsetY = 0;
      constraintAdjustment = PopupConstraint::SlideY;
      break;
    case TooltipPlacement::Right:
      anchorX = iconX + iconW;
      anchorY = iconY;
      anchorW = 1.0F;
      anchorH = iconH;
      anchor = PopupAnchor::Right;
      gravity = PopupGravity::Right;
      offsetX = gap;
      offsetY = 0;
      constraintAdjustment = PopupConstraint::SlideY;
      break;
    case TooltipPlacement::Default:
      anchorX = iconX;
      anchorY = iconY + iconH;
      anchorW = iconW;
      anchorH = 1.0F;
      break;
    }

    PopupSurfaceConfig config{};
    config.anchorX = static_cast<std::int32_t>(std::round(anchorX));
    config.anchorY = static_cast<std::int32_t>(std::round(anchorY));
    config.anchorWidth = std::max(1, static_cast<std::int32_t>(std::round(anchorW)));
    config.anchorHeight = std::max(1, static_cast<std::int32_t>(std::round(anchorH)));
    config.anchor = anchor;
    config.gravity = gravity;
    config.constraintAdjustment = constraintAdjustment;
    config.offsetX = offsetX;
    config.offsetY = offsetY;
    return config;
  }

} // namespace

TooltipManager& TooltipManager::instance() {
  static TooltipManager inst;
  return inst;
}

void TooltipManager::initialize(Display& display, std::function<float()> uiScale, RenderContext* renderContext) {
  m_display = &display;
  m_uiScale = std::move(uiScale);
  m_renderContext = renderContext;
}

void TooltipManager::forceDestroy() {
  m_alive = std::make_shared<int>(0);
  m_showTimer.stop();
  m_refreshTimer.stop();
  m_pendingArea = nullptr;
  m_pendingContent = {};
  m_pendingParent = nullptr;
  m_pendingOutput = OutputId::None;
  m_reshowQueued = false;
  m_retargetQueued = false;
  m_destroyScheduled = false;
  m_showAfterDestroy = false;
  if (m_surface != nullptr) {
    m_surface->setDismissedCallback(nullptr);
    m_surface->setSceneRoot(nullptr);
  }
  destroyPopup();
}

void TooltipManager::shutdown() {
  forceDestroy();
  m_suppressedBarTooltipPanels.clear();
  m_display = nullptr;
  m_uiScale = nullptr;
  m_renderContext = nullptr;
}

void TooltipManager::onHoverChange(InputArea* area, Surface* parent, OutputId output, float originX, float originY) {
  if (area != nullptr && area->hasTooltip() && parent != nullptr && output != OutputId::None) {
    m_originX = originX;
    m_originY = originY;
    m_pendingContent = area->tooltipContent();
    m_pendingParent = parent;
    m_pendingOutput = output;
    handleHoverChange(area);
    return;
  }

  m_hoverForgotten = InputDispatcher::inHoverForget();
  dismissPopup();
}

void TooltipManager::onBarHoverChange(InputArea* area, Surface* parent, OutputId output) {
  if (!m_suppressedBarTooltipPanels.empty()) {
    dismissPopup();
    return;
  }
  onHoverChange(area, parent, output);
}

void TooltipManager::onContentMoved(const Node* root, bool rearm) {
  if (root == nullptr || m_pendingArea == nullptr || !isInsideSubtree(m_pendingArea, root)) {
    return;
  }
  m_refreshTimer.stop();
  m_reshowQueued = false;
  m_retargetQueued = false;
  m_showAfterDestroy = false;

  if (!rearm || !m_pendingArea->hovered()) {
    dismissPopup();
    return;
  }

  switch (m_state) {
  case State::Showing: {
    InputArea* area = m_pendingArea;
    dismissPopup();
    m_pendingArea = area;
    m_state = State::Pending;
    m_showTimer.start(showDelay(), [this] { showPopup(); });
    break;
  }
  case State::Pending:
    m_showTimer.stop();
    m_showTimer.start(showDelay(), [this] { showPopup(); });
    break;
  case State::FadingOut:
  case State::Idle:
    break;
  }
}

void TooltipManager::suppressBarTooltipsForPanel(std::string_view panelId) {
  if (panelId.empty() || !m_suppressedBarTooltipPanels.emplace(panelId).second) {
    return;
  }
  dismissPopup();
}

void TooltipManager::restoreBarTooltipsForPanel(std::string_view panelId) {
  m_suppressedBarTooltipPanels.erase(std::string(panelId));
}

void TooltipManager::handleHoverChange(InputArea* area) {
  const bool fromScroll = InputDispatcher::inScrollHover();
  if ((std::exchange(m_hoverForgotten, false) || fromScroll) && m_pendingArea == nullptr) {
    // The last hover was forgotten by a scene rebuild or content moved under a still pointer:
    // a hover on the new target must not revive the fading tooltip.
    m_state = State::Pending;
  }
  const bool sameArea = area == m_pendingArea;
  m_pendingArea = area;
  area->setTooltipChangedCallback([this](InputArea* changedArea, bool rebound) { refreshFromArea(changedArea, rebound); });

  if (fromScroll) {
    if (m_state == State::Showing) {
      dismissPopup();
      m_pendingArea = area;
    } else {
      m_refreshTimer.stop();
      m_reshowQueued = false;
      m_retargetQueued = false;
      m_showAfterDestroy = false;
    }
    m_state = State::Pending;
    m_showTimer.stop();
    m_showTimer.start(showDelay(), [this] { showPopup(); });
    return;
  }

  switch (m_state) {
  case State::Idle:
    m_state = State::Pending;
    m_showTimer.start(showDelay(), [this] { showPopup(); });
    break;
  case State::Pending:
    m_showTimer.stop();
    m_showTimer.start(showDelay(), [this] { showPopup(); });
    break;
  case State::Showing:
    if (sameArea) {
      refreshFromArea(area);
      break;
    }
    if (canRetargetPopup()) {
      scheduleRetargetPopup();
    } else {
      scheduleReshow();
    }
    break;
  case State::FadingOut:
    if (canRetargetPopup()) {
      scheduleRetargetPopup();
    } else {
      scheduleReshow();
    }
    break;
  }
}

bool TooltipManager::canRetargetPopup() const {
  return m_surface != nullptr
      && m_activeParent == m_pendingParent
      && m_activeOutput == m_pendingOutput;
}

void TooltipManager::scheduleRetargetPopup() {
  if (m_retargetQueued) {
    return;
  }
  m_retargetQueued = true;
  DeferredCall::callLaterIfAlive(m_alive, [this] {
    m_retargetQueued = false;
    if (m_pendingArea == nullptr || m_state == State::Pending) {
      return;
    }
    // The fade ended and its destroy is queued behind this call: reviving now would leave the destroy to remove it.
    if (m_destroyScheduled) {
      m_showAfterDestroy = true;
      return;
    }
    if (m_surface == nullptr) {
      showPopup();
      return;
    }
    const bool reversingFade = m_state == State::FadingOut;
    if (reversingFade) {
      m_state = State::Showing;
    }
    refreshPopupContent();
    if (reversingFade && m_state == State::Showing) {
      driveFade(true);
    }
    scheduleProviderRefresh();
  });
}

void TooltipManager::scheduleReshow() {
  if (m_reshowQueued) {
    return;
  }
  m_reshowQueued = true;
  // Hover changes are delivered during pointer-event dispatch, so rebuilding now would
  // re-enter the Wayland event loop while a pointer event is still on the stack.
  // Defer to the next main-loop tick. m_pendingArea is cleared when the hover target
  // is lost or destroyed, so a non-null value here is a live area.
  DeferredCall::callLaterIfAlive(m_alive, [this] {
    m_reshowQueued = false;
    if (m_pendingArea == nullptr || m_state == State::Pending) {
      return;
    }
    if (m_surface == nullptr && m_state == State::Idle) {
      showPopup();
      return;
    }
    // Layer-shell allows only one popup per surface; let the compositor finish
    // tearing down the old popup before zwlr_layer_surface_v1_get_popup runs again.
    m_showAfterDestroy = true;
    scheduleDestroyPopup();
  });
}

void TooltipManager::syncAnchor(InputArea* area) {
  if (m_state != State::Showing || m_surface == nullptr || m_pendingArea != area) {
    return;
  }

  auto anchorConfig = buildTooltipAnchorConfig(area, m_originX, m_originY);
  anchorConfig.width = m_surface->width();
  anchorConfig.height = m_surface->height();
  m_surface->repositionAnchor(anchorConfig);
}

void TooltipManager::showPopup() {
  // A held area is being clicked or dragged, and an open menu takes the pointer: the tooltip waits for the next hover.
  if (m_display == nullptr
      || ContextMenuPopup::anyOpen()
      || m_renderContext == nullptr
      || m_pendingParent == nullptr
      || m_pendingOutput == OutputId::None
      || m_pendingArea == nullptr
      || m_pendingArea->pressed()) {
    m_state = State::Idle;
    return;
  }

  if (!m_pendingArea->hovered()) {
    dismissPopup();
    return;
  }

  if (m_surface != nullptr) {
    m_showAfterDestroy = true;
    scheduleDestroyPopup();
    return;
  }

  m_pendingContent = m_pendingArea->tooltipContent();
  ScaledRenderer measureRenderer(*m_renderContext, pendingOutputScale());
  const auto [contentW, contentH] = measureContent(measureRenderer, m_pendingContent);
  if (contentW == 0 || contentH == 0) {
    m_state = State::Idle;
    return;
  }

  auto config = buildTooltipAnchorConfig(m_pendingArea, m_originX, m_originY);
  config.width = contentW;
  config.height = contentH;
  config.grab = false;

  m_surface = m_display->createPopup();
  m_surface->setOwner();
  m_surface->setRenderContext(m_renderContext);
  m_surface->setDismissedCallback([this] { handlePopupDismissed(); });

  const bool initialized =
      m_surface->initialize(PopupParent{.surface = m_pendingParent, .output = m_pendingOutput}, config);
  if (!initialized) {
    kLog.warn("failed to create tooltip popup");
    m_surface.reset();
    m_state = State::Idle;
    return;
  }

  const auto [scaledContentW, scaledContentH] = measureContent(m_surface->renderTarget().renderer(), m_pendingContent);
  if (scaledContentW == 0 || scaledContentH == 0) {
    destroyPopup();
    return;
  }
  if (scaledContentW != contentW || scaledContentH != contentH) {
    m_surface->resize(scaledContentW, scaledContentH);
  }

  m_surface->setInputRegion({});
  m_surface->setAnimationManager(&m_animations);
  m_surface->setConfigureCallback([this](std::uint32_t, std::uint32_t) { m_surface->requestLayout(); });
  m_surface->setPrepareFrameCallback([this](bool u, bool l) { prepareFrame(u, l); });
  m_surface->setScaleChangedCallback([this](float) {
    // Genuine compositor scale change for this popup: remeasure/resize/rebuild.
    if (m_state == State::Showing && m_pendingArea != nullptr) {
      m_builtArea = nullptr; // same content, new scale: rebuild
      refreshPopupContent();
    }
  });

  m_paletteConn = paletteChanged().connect([this] {
    if (m_surface != nullptr) {
      m_surface->requestRedraw();
    }
  });

  m_state = State::Showing;
  m_activeParent = m_pendingParent;
  m_activeOutput = m_pendingOutput;
  scheduleProviderRefresh();
  m_surface->requestUpdate();
}

void TooltipManager::dismissPopup() {
  m_refreshTimer.stop();
  m_reshowQueued = false;
  m_retargetQueued = false;
  m_showAfterDestroy = false;
  // The hover target is gone (pointer left, area lost its tooltip, or the area was
  // destroyed). Clear it so a deferred reshow does not dereference a stale area.
  m_pendingArea = nullptr;
  switch (m_state) {
  case State::Pending:
    m_showTimer.stop();
    m_state = State::Idle;
    break;
  case State::Showing:
    if (m_sceneRoot == nullptr || m_surface == nullptr) {
      scheduleDestroyPopup();
      return;
    }
    m_state = State::FadingOut;
    driveFade(false);
    break;
  case State::FadingOut:
  case State::Idle:
    break;
  }
}

void TooltipManager::handlePopupDismissed() {
  // The compositor has already taken the popup down. Until the queued destroy runs, treat it as a finished fade-out
  // (FadingOut with no fade running and a destroy queued), so nothing refreshes or retargets the dismissed surface.
  m_refreshTimer.stop();
  m_animations.cancelAll();
  m_fadeAnimId = 0;
  if (m_state == State::Showing) {
    m_state = State::FadingOut;
  }
  scheduleDestroyPopup();
}

void TooltipManager::scheduleDestroyPopup() {
  if (m_destroyScheduled) {
    return;
  }
  if (m_state == State::Idle && m_surface == nullptr) {
    return;
  }
  m_destroyScheduled = true;
  DeferredCall::callLaterIfAlive(m_alive, [this] {
    m_destroyScheduled = false;
    destroyPopup();
    if (!m_showAfterDestroy || m_pendingArea == nullptr) {
      m_showAfterDestroy = false;
      return;
    }
    m_showAfterDestroy = false;
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      if (m_pendingArea != nullptr && m_state != State::Pending) {
        showPopup();
      }
    });
  });
}

void TooltipManager::destroyPopup() {
  m_refreshTimer.stop();
  m_animations.cancelAll();
  m_fadeAnimId = 0;
  m_paletteConn = {};
  m_cardGlass.reset();
  m_card = nullptr;
  m_sceneRoot.reset();
  if (m_surface != nullptr) {
    m_surface->setDismissedCallback(nullptr);
    m_surface->setSceneRoot(nullptr);
  }
  m_surface.reset();
  m_activeParent = nullptr;
  m_activeOutput = OutputId::None;
  m_builtArea = nullptr;
  m_state = m_showTimer.active() ? State::Pending : State::Idle;
}

void TooltipManager::refreshFromArea(InputArea* area, bool rebound) {
  if (area == nullptr || area != m_pendingArea || !area->hovered()) {
    return;
  }

  if (!area->hasTooltip()) {
    dismissPopup();
    return;
  }

  auto content = area->tooltipContent();
  if (rebound) {
    if (content != m_pendingContent) {
      dismissPopup();
      m_pendingContent = std::move(content);
      m_pendingArea = area;
      m_state = State::Pending;
      m_showTimer.start(showDelay(), [this] { showPopup(); });
    }
    return;
  }
  m_pendingContent = std::move(content);
  switch (m_state) {
  case State::Pending:
    break;
  case State::Showing:
    refreshPopupContent();
    scheduleProviderRefresh();
    break;
  case State::Idle: {
    ScaledRenderer measureRenderer(*m_renderContext, pendingOutputScale());
    if (measureContent(measureRenderer, m_pendingContent).w > 0) {
      showPopup();
    }
    break;
  }
  case State::FadingOut:
    if (m_fadeAnimId != 0) {
      scheduleRetargetPopup();
    } else {
      // Fade finished (or the compositor dismissed the popup); show again once the teardown completes. The teardown
      // is normally queued already; scheduling is a no-op then.
      m_showAfterDestroy = true;
      scheduleDestroyPopup();
    }
    break;
  }
}

void TooltipManager::refreshPopupContent() {
  if (m_surface == nullptr || m_renderContext == nullptr || m_pendingArea == nullptr) {
    return;
  }
  if (m_sceneRoot != nullptr && m_builtArea == m_pendingArea && m_builtContent == m_pendingContent) {
    return;
  }

  const auto [contentW, contentH] = measureContent(m_surface->renderTarget().renderer(), m_pendingContent);
  if (contentW == 0 || contentH == 0) {
    // The area is still hovered but its provider has nothing to show right now; keep tracking
    // it so a later refreshFromArea() can bring the tooltip back.
    InputArea* area = m_pendingArea;
    dismissPopup();
    m_pendingArea = area;
    return;
  }

  auto anchorConfig = buildTooltipAnchorConfig(m_pendingArea, m_originX, m_originY);
  anchorConfig.width = contentW;
  anchorConfig.height = contentH;
  // Leave the new size and position pending on the surface. Committing them now, while the
  // previous tooltip's buffer is still attached, makes the compositor stretch that stale buffer
  // to the new geometry (visible as a corrupted, scaled-up tooltip when moving between widgets).
  // The rebuilt scene is published with the matching buffer on the next redraw.
  m_surface->resize(contentW, contentH, false);
  m_surface->repositionAnchor(anchorConfig, false);

  m_renderContext->makeCurrent(m_surface->renderTarget());
  const bool firstFrame = m_sceneRoot == nullptr;
  const float opacity = firstFrame ? 0.0F : m_sceneRoot->opacity();
  {
    UiPhaseScope layoutPhase(UiPhase::Layout);
    buildScene(m_pendingContent, static_cast<float>(contentW), static_cast<float>(contentH), opacity);
  }
  if (firstFrame) {
    driveFade(true);
  } else {
    m_surface->requestRedraw();
  }
}

void TooltipManager::scheduleProviderRefresh() {
  m_refreshTimer.stop();
  if (m_state != State::Showing || m_pendingArea == nullptr) {
    return;
  }

  const auto interval = m_pendingArea->tooltipRefreshInterval();
  if (interval.count() <= 0) {
    return;
  }

  InputArea* area = m_pendingArea;
  m_refreshTimer.start(interval, [this, area] { refreshFromArea(area); });
}

float TooltipManager::pendingOutputScale() const {
  if (m_display != nullptr) {
    if (const auto output = m_display->outputInfo(m_pendingOutput); output.has_value()) {
      return output->scale;
    }
  }
  return 1.0F;
}

TooltipManager::Size TooltipManager::measureContent(Renderer& renderer, const TooltipContent& content) {
  if (m_renderContext == nullptr) {
    return {};
  }

  const float scale = m_uiScale ? std::max(0.1F, m_uiScale()) : 1.0F;
  const float maxContentWidth = kMaxContentWidth * scale;
  const float fontSize = Style::fontSizeCaption * scale;
  const float padH = kPadH * scale;
  const float padV = kPadV * scale;
  const float tableColumnGap = kTableColumnGap * scale;

  if (const auto* text = std::get_if<std::string>(&content)) {
    auto label = makeTooltipTextLabel(*text, fontSize, maxContentWidth);
    label->measure(renderer);
    auto w = static_cast<std::uint32_t>(std::ceil(label->width() + padH * 2.0F));
    auto h = static_cast<std::uint32_t>(std::ceil(std::max(kHeight * scale, label->height() + padV * 2.0F)));
    return {std::max(w, 1U), std::max(h, 1U)};
  }

  if (const auto* preview = std::get_if<TooltipPreview>(&content)) {
    const PreviewLayout l = layoutPreview(renderer, *preview, scale);
    auto w = static_cast<std::uint32_t>(std::ceil(l.w + padH * 2.0F));
    auto h = static_cast<std::uint32_t>(std::ceil(l.h + padV * 2.0F));
    return {std::max(w, 1U), std::max(h, 1U)};
  }

  if (const auto* rows = std::get_if<std::vector<TooltipRow>>(&content)) {
    if (rows->empty()) {
      return {};
    }
    float maxKeyW = 0.0F;
    float maxValW = 0.0F;
    for (const auto& row : *rows) {
      maxKeyW = std::max(maxKeyW, renderer.measureText(row.key, fontSize).width);
      maxValW = std::max(maxValW, renderer.measureText(row.value, fontSize, valueFont()).width);
    }
    const TableColumnWidths columns = fitTableColumns(maxKeyW, maxValW);
    float contentW = columns.key + tableColumnGap + columns.value;
    float contentH = static_cast<float>(rows->size()) * kLineHeight * scale;
    auto w = static_cast<std::uint32_t>(std::ceil(contentW + padH * 2.0F));
    auto h = static_cast<std::uint32_t>(std::ceil(contentH + padV * 2.0F));
    return {std::max(w, 1U), std::max(h, 1U)};
  }

  return {};
}

void TooltipManager::buildScene(const TooltipContent& content, float w, float h, float opacity) {
  m_builtContent = content;
  m_builtArea = m_pendingArea;
  uiAssertNotRendering("TooltipManager::buildScene");
  if (m_renderContext == nullptr || m_surface == nullptr) {
    return;
  }
  Renderer& renderer = m_surface->renderTarget().renderer();

  m_sceneRoot = ui::node({});
  // Shell tooltips take the one island glass; app tooltips keep the tooltip material.
  const bool shellLayer = m_activeParent == nullptr || m_activeParent->isShellLayer();
  m_sceneRoot->setSize(w, h);
  m_sceneRoot->setHitTestVisible(false);
  m_surface->setSceneRoot(m_sceneRoot.get());

  const float scale = m_uiScale ? std::max(0.1F, m_uiScale()) : 1.0F;
  const float radius = Style::scaledRadius(Tokens::componentTooltipRadius, scale);
  m_sceneRoot->addChild(
      ui::box({
          .out = &m_card,
          .radius = radius,
          .width = w,
          .height = h,
          .configure =
              [shellLayer](Box& box) {
                box.setGlassFill(shellLayer ? glass::Kind::Shape : glass::Kind::Tooltip);
                box.setBorder(colorSpecFromRole(ColorRole::Stroke), kBorder);
              },
      })
  );
  m_sceneRoot->setOpacity(opacity);
  m_cardGlass.build(
      *m_surface,
      popup_chrome::CardShape{
          .rect = {0.0F, 0.0F, std::round(w), std::round(h)}, .radius = radius, .shellLayer = shellLayer,
          .role = glass::Role::Tip
      },
      *m_card, *m_sceneRoot, 0.0F, 0.0F, 1.0F, opacity
  );

  const float maxContentWidth = kMaxContentWidth * scale;
  const float fontSize = Style::fontSizeCaption * scale;
  const float padH = kPadH * scale;
  const float padV = kPadV * scale;
  const float tableColumnGap = kTableColumnGap * scale;

  if (const auto* text = std::get_if<std::string>(&content)) {
    auto label = makeTooltipTextLabel(*text, fontSize, maxContentWidth);
    label->measure(renderer);
    label->setPosition(padH, std::round((h - label->height()) * 0.5F));
    m_sceneRoot->addChild(std::move(label));
    return;
  }

  if (const auto* preview = std::get_if<TooltipPreview>(&content)) {
    PreviewLayout l = layoutPreview(renderer, *preview, scale);
    float y = padV;
    if (l.imageH > 0.0F) {
      auto image = ui::image({.radius = std::max(0.0F, radius - padV)});
      image->setExternalTexture(renderer, preview->image);
      image->setSize(l.imageW, l.imageH);
      image->setPosition(std::round((w - l.imageW) * 0.5F), y);
      m_sceneRoot->addChild(std::move(image));
      y += l.imageH + padV;
    }
    for (auto* label : {&l.title, &l.detail}) {
      if (*label != nullptr) {
        (*label)->setPosition(padH, y);
        y += (*label)->height();
        m_sceneRoot->addChild(std::move(*label));
      }
    }
    return;
  }

  if (const auto* rows = std::get_if<std::vector<TooltipRow>>(&content)) {
    const float containerW = w - padH * 2.0F;

    float maxKeyW = 0.0F;
    float maxValW = 0.0F;
    for (const auto& row : *rows) {
      auto km = renderer.measureText(row.key, fontSize);
      const auto vm = renderer.measureText(row.value, fontSize, valueFont());
      maxKeyW = std::max(maxKeyW, km.width);
      maxValW = std::max(maxValW, vm.width);
    }
    const TableColumnWidths columns = fitTableColumns(maxKeyW, maxValW);

    auto container = ui::column({
        .width = containerW,
        .height = h - padV * 2.0F,
        .configure = [padH, padV](Flex& flex) { flex.setPosition(padH, padV); },
    });

    for (const auto& row : *rows) {
      auto keyLabel = ui::label({
          .text = row.key,
          .fontSize = fontSize,
          .color = colorSpecFromRole(ColorRole::Label2),
          .maxLines = 1,
      });
      const auto km = renderer.measureText(row.key, fontSize);
      if (km.width > columns.key + 0.5F) {
        keyLabel->setMaxWidth(columns.key);
      }
      keyLabel->measure(renderer);

      auto valLabel = ui::label({
          .text = row.value,
          .fontSize = fontSize,
          .fontFeatures = std::string(kValueFeatures),
          .color = colorSpecFromRole(ColorRole::Label1),
          .maxLines = 1,
          .textAlign = TextAlign::End,
          .ellipsize = row.valueEllipsize,
      });
      const auto vm = renderer.measureText(row.value, fontSize, valueFont());
      if (vm.width > columns.value + 0.5F) {
        valLabel->setMaxWidth(columns.value);
      }
      valLabel->measure(renderer);

      container->addChild(
          ui::row(
              {
                  .align = FlexAlign::Center,
                  .justify = FlexJustify::SpaceBetween,
                  .gap = tableColumnGap,
                  .widthPolicy = FlexSizePolicy::Fill,
                  .height = kLineHeight * scale,
              },
              std::move(keyLabel), std::move(valLabel)
          )
      );
    }

    container->layout(renderer);
    m_sceneRoot->addChild(std::move(container));
  }
}

void TooltipManager::prepareFrame(bool /*needsUpdate*/, bool /*needsLayout*/) {
  if (m_renderContext == nullptr || m_surface == nullptr) {
    return;
  }

  const auto width = m_surface->width();
  const auto height = m_surface->height();
  if (width == 0 || height == 0) {
    return;
  }

  m_renderContext->makeCurrent(m_surface->renderTarget());

  const auto w = static_cast<float>(width);
  const auto h = static_cast<float>(height);

  if (m_sceneRoot == nullptr && m_state == State::Showing && m_pendingArea != nullptr) {
    UiPhaseScope layoutPhase(UiPhase::Layout);
    buildScene(m_pendingContent, w, h);

    driveFade(true);
  }
}

void TooltipManager::driveFade(bool shown) {
  if (m_sceneRoot == nullptr || m_surface == nullptr) {
    return;
  }
  m_fadeAnimId = m_animations.drive(
      m_fadeAnimId, m_sceneRoot->opacity(), shown ? 1.0F : 0.0F,
      Style::spring(shown ? Tokens::springFade : Tokens::springFadeOut),
      [this](float opacity) { applyOpacity(opacity); },
      [this, shown] {
        m_fadeAnimId = 0;
        if (!shown) {
          scheduleDestroyPopup();
        }
      },
      this, 0.0F, Unit::Progress
  );
  m_surface->requestRedraw();
}

void TooltipManager::applyOpacity(float opacity) {
  if (m_sceneRoot == nullptr || m_card == nullptr || m_surface == nullptr) {
    return;
  }
  m_sceneRoot->setOpacity(opacity);
  m_sceneRoot->markPaintDirty();
  m_cardGlass.apply(1.0F, opacity);
}
