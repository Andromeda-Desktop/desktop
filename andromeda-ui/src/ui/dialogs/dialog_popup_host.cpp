#include "ui/dialogs/dialog_popup_host.h"

#include "design_tokens.h"

#include "ui/ui_settings.h"
#include "core/deferred_call.h"
#include "core/input/keybind_matcher.h"
#include "core/ui_phase.h"
#include "render/render_context.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "ui/builders.h"
#include "ui/controls/select_dropdown_popup.h"
#include "ui/popup_chrome.h"
#include "ui/popup_parent.h"
#include "ui/style.h"
#include "platform/display.h"
#include "platform/input_events.h"
#include "tokens/dialog.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

namespace {

  constexpr std::uint32_t kPopupConstraintAdjust = PopupConstraint::SlideX
      | PopupConstraint::SlideY
      | PopupConstraint::FlipX
      | PopupConstraint::FlipY;

  // Every live DialogPopupHost, used to resolve parent/child popup relationships
  // across instances that don't own each other (e.g. the editor sheet popup and
  // the app-global glyph/color/file pickers parented to it).
  std::vector<DialogPopupHost*>& activeDialogHosts() {
    static std::vector<DialogPopupHost*> hosts;
    return hosts;
  }

} // namespace

DialogPopupHost::DialogPopupHost() { activeDialogHosts().push_back(this); }

DialogPopupHost::~DialogPopupHost() {
  auto& hosts = activeDialogHosts();
  std::erase(hosts, this);
  // Subclass destructors are responsible for calling destroyPopup() before
  // their own members go away — by the time we reach this destructor the
  // subclass vtable has already been replaced and any virtual hook would
  // dispatch to the base no-op, not the subclass override.
  assert(m_surface == nullptr && "subclass must call destroyPopup() in its destructor");
}

void DialogPopupHost::closeChildPopups() {
  const Surface* const self = surface();
  if (self == nullptr) {
    return;
  }
  // Snapshot: cancelling a child mutates the registry (and may recurse into
  // grandchildren) while we iterate.
  const std::vector<DialogPopupHost*> hosts = activeDialogHosts();
  for (DialogPopupHost* host : hosts) {
    if (host != this && host->isOpen() && host->m_parentSurface == self) {
      host->cancel();
    }
  }
}

void DialogPopupHost::followParent() {
  if (m_parentSurface == nullptr) {
    return;
  }
  m_parentEnding = m_parentSurface->ending().connect([this, parent = m_parentSurface] {
    cancel();
    popup_return::endOver(parent); // the cancel's own way out is a popup of the same parent
  });
}

void DialogPopupHost::initializeBase(Display& display, const UiSettings& settings, RenderContext& renderContext) {
  m_display = &display;
  m_uiSettings = &settings;
  m_renderContext = &renderContext;
  m_popupHosts = nullptr;
}

void DialogPopupHost::initializeBase(
    Display& display, const UiSettings& settings, RenderContext& renderContext, LayerPopupHostRegistry& popupHosts
) {
  m_display = &display;
  m_uiSettings = &settings;
  m_renderContext = &renderContext;
  m_popupHosts = &popupHosts;
}

bool DialogPopupHost::openPopup(std::uint32_t width, std::uint32_t height) {
  if (m_display == nullptr || m_renderContext == nullptr || m_popupHosts == nullptr) {
    return false;
  }

  destroyPopup();

  const auto parentContext = resolveParentContext();
  if (!parentContext.has_value()) {
    return false;
  }
  m_parentSurface = parentContext->surface;
  m_parentOutput = parentContext->output;

  // A dialog is never larger than the room there is for it; what it holds scrolls.
  std::uint32_t roomWidth = parentContext->roomWidth;
  std::uint32_t roomHeight = parentContext->roomHeight;
  if (const auto output = m_display->outputInfo(parentContext->output); output.has_value()) {
    if (roomWidth == 0) {
      roomWidth = static_cast<std::uint32_t>(std::max(0, output->logicalWidth));
    }
    if (roomHeight == 0) {
      roomHeight = static_cast<std::uint32_t>(std::max(0, output->logicalHeight));
    }
  }
  if (roomWidth > 0) {
    width = std::min(width, roomWidth);
  }
  if (roomHeight > 0) {
    height = std::min(height, roomHeight);
  }

  auto surface = m_display->createPopup();
  surface->setOwner();
  surface->setRenderContext(m_renderContext);
  surface->setAnimationManager(&m_animations);
  surface->setConfigureCallback([this](std::uint32_t /*w*/, std::uint32_t /*h*/) { requestLayout(); });
  surface->setPrepareFrameCallback([this](bool needsUpdate, bool needsLayout) {
    prepareFrame(needsUpdate, needsLayout);
  });
  // Defer: the compositor can send popup_done synchronously inside the init roundtrip below (e.g. a
  // grab serial it rejects). Running cancel() there would destroy this popup mid-initialization.
  surface->setDismissedCallback([this] { deferWhileAlive([this] { cancel(); }); });

  m_chrome = popup_chrome::computeGeometry(
      static_cast<float>(width), static_cast<float>(height), shadowStyle(), Style::popupShadowsEnabled()
  );
  PopupSurfaceConfig popupConfig = defaultPopupConfig(*parentContext, width, height);
  popup_chrome::applyToConfig(popupConfig, m_chrome);

  m_surface = std::move(surface);
  m_popupHosts->beginAttachedPopup(m_parentSurface);
  m_attachedToHost = true;
  m_phase = PopupPhase::Opening;
  const bool initialized = m_surface->initialize(
      PopupParent{.surface = parentContext->surface, .output = parentContext->output}, popupConfig
  );
  const bool closedWhileOpening = m_phase == PopupPhase::OpeningClosed;
  m_phase = PopupPhase::Open;
  if (!initialized || closedWhileOpening) {
    destroyPopup();
    return false;
  }
  if (m_surface == nullptr) {
    m_phase = PopupPhase::Closed;
    return false;
  }
  popup_chrome::setContentInputRegion(*m_surface, m_chrome);
  followParent();
  return true;
}

bool DialogPopupHost::openPopupAsChild(PopupSurfaceConfig config, const PopupParent& parent) {
  if (m_display == nullptr || m_renderContext == nullptr || parent.surface == nullptr) {
    return false;
  }

  destroyPopup();
  m_parentSurface = parent.surface;
  m_parentOutput = parent.output;

  auto surface = m_display->createPopup();
  surface->setOwner();
  surface->setRenderContext(m_renderContext);
  surface->setAnimationManager(&m_animations);
  surface->setConfigureCallback([this](std::uint32_t /*w*/, std::uint32_t /*h*/) { requestLayout(); });
  surface->setPrepareFrameCallback([this](bool needsUpdate, bool needsLayout) {
    prepareFrame(needsUpdate, needsLayout);
  });
  // Defer: the compositor can send popup_done synchronously inside the init roundtrip below (e.g. a
  // grab serial it rejects). Running cancel() there would destroy this popup mid-initialization.
  surface->setDismissedCallback([this] { deferWhileAlive([this] { cancel(); }); });

  m_chrome = popup_chrome::computeGeometry(
      static_cast<float>(config.width), static_cast<float>(config.height), shadowStyle(),
      Style::popupShadowsEnabled()
  );
  popup_chrome::applyToConfig(config, m_chrome);

  m_surface = std::move(surface);
  m_phase = PopupPhase::Opening;
  const bool initialized = m_surface->initialize(parent, config);
  const bool closedWhileOpening = m_phase == PopupPhase::OpeningClosed;
  m_phase = PopupPhase::Open;
  if (!initialized || closedWhileOpening) {
    destroyPopup();
    return false;
  }
  if (m_surface == nullptr) {
    m_phase = PopupPhase::Closed;
    return false;
  }
  popup_chrome::setContentInputRegion(*m_surface, m_chrome);
  followParent();
  return true;
}

void DialogPopupHost::attachSelectDropdown(Node& contentParent) {
  if (m_display == nullptr || m_renderContext == nullptr || m_surface == nullptr) {
    return;
  }
  if (m_selectPopup == nullptr) {
    m_selectPopup = std::make_unique<SelectDropdownPopup>(*m_display, *m_renderContext);
  }
  m_selectPopup->setShadowConfig(shadowStyle());
  m_selectPopup->setParent(m_surface.get(), OutputId::None);
  contentParent.setPopupContext(m_selectPopup.get());
}

void DialogPopupHost::destroyPopup() {
  if (m_phase == PopupPhase::Opening || m_phase == PopupPhase::OpeningClosed) {
    m_phase = PopupPhase::OpeningClosed;
    return;
  }
  // Topmost-first teardown: any picker popup parented to this one must go before
  // this surface is destroyed, or the compositor raises xdg_popup protocol error
  // 2 ("destroyed while it was not the topmost popup").
  closeChildPopups();
  const bool wasOpen = m_sceneRoot != nullptr || m_surface != nullptr;
  if (m_selectPopup != nullptr && m_selectPopup->isSelectDropdownOpen()) {
    m_selectPopup->closeSelectDropdown();
  }
  if (m_sceneRoot != nullptr && m_surface != nullptr) {
    popup_return::play(
        *m_display, *m_renderContext, *m_surface, *m_sceneRoot,
        {.parent = {.surface = m_parentSurface, .output = m_parentOutput},
         .x = m_surface->configuredX(),
         .y = m_surface->configuredY()},
        returnMotion(), returnGlass()
    );
  }
  m_phase = PopupPhase::Closed;
  if (m_attachedToHost && m_popupHosts != nullptr) {
    m_popupHosts->endAttachedPopup(m_parentSurface);
    m_attachedToHost = false;
  }
  m_pointerInside = false;
  m_parentEnding.disconnect();
  m_parentSurface = nullptr;
  m_inputDispatcher.setTextInputContext(nullptr, nullptr);
  m_inputDispatcher.setSceneRoot(nullptr);
  // onSheetClose hook fires before scene tear-down so subclasses can run
  // any sheet-specific cleanup (e.g. FileDialogSheet::onClose()) while their
  // sheet pointer is still wired into the scene.
  if (wasOpen) {
    onSheetClose();
  }
  m_bgNode = nullptr;
  m_panelShadow = nullptr;
  m_contentNode = nullptr;
  m_sceneRoot.reset();
  m_surface.reset();
  m_chrome = {};
  if (auto then = std::exchange(m_acceptThen, {})) {
    DeferredCall::callLater(std::move(then)); // holds its own callback (settle): out of a destructor or a reopen
  }
  if (wasOpen) {
    onClosed();
  }
}

popup_return::Motion DialogPopupHost::returnMotion() const {
  const popup_motion::Rect card = cardRect();
  return {.originX = card.x + card.width * 0.5F, .originY = card.y + card.height * 0.5F};
}

void DialogPopupHost::resizePopup(PopupSurfaceConfig config) {
  if (m_surface == nullptr || m_phase == PopupPhase::Accepted) {
    return;
  }
  m_chrome = popup_chrome::computeGeometry(
      static_cast<float>(config.width), static_cast<float>(config.height), shadowStyle(),
      Style::popupShadowsEnabled()
  );
  popup_chrome::applyToConfig(config, m_chrome);
  m_inputDispatcher.surfaceMoved();
  m_surface->repositionAnchor(config, false);
  // The new size goes out with the first frame drawn for it: on its own it would stretch the frame on screen.
  m_surface->resize(config.width, config.height, false);
  popup_chrome::setContentInputRegion(*m_surface, m_chrome);
  requestLayout();
}

void DialogPopupHost::closeAfterAccept(std::function<void()> then) {
  if (m_surface == nullptr || m_sceneRoot == nullptr || m_phase != PopupPhase::Open) {
    destroyPopup();
    if (then) {
      then();
    }
    return;
  }
  m_acceptThen = std::move(then);
  m_phase = PopupPhase::Accepted;
  // Out of the input dispatch of the sheet that closes.
  deferWhileAlive([this] {
    if (m_phase == PopupPhase::Accepted) {
      destroyPopup();
    }
  });
}

float DialogPopupHost::uiScale() const {
  if (m_uiSettings == nullptr) {
    return 1.0F;
  }
  return std::max(0.1F, m_uiSettings->uiScale());
}

ShadowStyle DialogPopupHost::shadowStyle() const {
  return m_uiSettings != nullptr ? m_uiSettings->shadowStyle() : ShadowStyle{};
}

PopupSurfaceConfig DialogPopupHost::defaultPopupConfig(
    const LayerPopupParentContext& parent, std::uint32_t width, std::uint32_t height
) const {
  const auto [offsetX, offsetY] = parent.centeringOffset(*m_display);
  return PopupSurfaceConfig{
      .anchorX = 0,
      .anchorY = 0,
      .anchorWidth = static_cast<std::int32_t>(parent.width),
      .anchorHeight = static_cast<std::int32_t>(parent.height),
      .width = width,
      .height = height,
      .anchor = PopupAnchor::None,
      .gravity = PopupGravity::None,
      .constraintAdjustment = kPopupConstraintAdjust,
      .offsetX = offsetX,
      .offsetY = offsetY,
      .serial = m_display->lastInputSerial(),
      // Dialogs stay open on outside click / focus loss; Escape and close dismiss.
      .grab = false,
  };
}

bool DialogPopupHost::onPointerEvent(const PointerEvent& event) {
  if (m_selectPopup != nullptr && m_selectPopup->isSelectDropdownOpen()) {
    if (m_selectPopup->onPointerEvent(event)) {
      return true;
    }
    if (event.type == PointerEvent::Type::Button && event.pressed) {
      m_selectPopup->closeSelectDropdown();
      return true;
    }
  }
  if (m_surface == nullptr || m_phase == PopupPhase::Accepted) {
    return false;
  }

  const bool captured = m_inputDispatcher.pointerCaptured();
  float localX = 0.0F;
  float localY = 0.0F;
  const bool mapped = mapPointerEvent(event, localX, localY);
  if (!mapped) {
    if ((event.type == PointerEvent::Type::Leave && event.surface == m_parentSurface)
        || (event.type == PointerEvent::Type::Motion && event.surface == m_parentSurface && m_pointerInside)) {
      m_pointerInside = false;
      if (!captured) {
        m_inputDispatcher.pointerLeave();
      }
      markDirtyTail();
    }
    return false;
  }

  switch (event.type) {
  case PointerEvent::Type::Enter:
    m_pointerInside = true;
    m_inputDispatcher.pointerEnter(localX, localY, event.serial);
    break;
  case PointerEvent::Type::Leave:
    m_pointerInside = false;
    if (!captured) {
      m_inputDispatcher.pointerLeave();
    }
    break;
  case PointerEvent::Type::Motion:
    if (!captured && !m_pointerInside) {
      m_pointerInside = true;
      m_inputDispatcher.pointerEnter(localX, localY, event.serial);
    } else {
      m_inputDispatcher.pointerMotion(localX, localY, event.serial);
    }
    break;
  case PointerEvent::Type::Button:
    if (!captured && !m_pointerInside) {
      m_pointerInside = true;
      m_inputDispatcher.pointerEnter(localX, localY, event.serial);
    } else {
      m_inputDispatcher.pointerMotion(localX, localY, event.serial);
    }
    m_inputDispatcher.pointerButton(localX, localY, event.button, event.pressed, event.serial, event.time, event.touch);
    break;
  case PointerEvent::Type::Axis:
    if (!captured && !m_pointerInside) {
      m_pointerInside = true;
      m_inputDispatcher.pointerEnter(localX, localY, event.serial);
    } else {
      m_inputDispatcher.pointerMotion(localX, localY, event.serial);
    }
    m_inputDispatcher.pointerAxis(
        localX, localY, event.axis, event.axisSource, event.axisValue, event.axisDiscrete, event.axisValue120,
        event.axisLines
    );
    break;
  }

  markDirtyTail();
  return true;
}

void DialogPopupHost::onKeyboardEvent(const KeyboardEvent& event) {
  if (m_selectPopup != nullptr && m_selectPopup->isSelectDropdownOpen()) {
    m_selectPopup->onKeyboardEvent(event);
    return;
  }
  if (m_surface == nullptr || m_phase == PopupPhase::Accepted) {
    return;
  }

  // The content sees Escape first: a sheet with a selection clears it instead of cancelling.
  if (preDispatchKeyboard(event)) {
    markDirtyTail();
    return;
  }

  if (event.pressed && !event.preedit && KeybindMatcher::matches(KeybindAction::Cancel, event.sym, event.modifiers)) {
    cancel();
    return;
  }

  m_inputDispatcher.keyEvent(event.sym, event.utf32, event.modifiers, event.pressed, event.preedit);
  markDirtyTail();
}

void DialogPopupHost::requestLayout() {
  if (m_surface != nullptr) {
    m_surface->requestLayout();
  }
}

void DialogPopupHost::requestRedraw() {
  if (m_surface != nullptr) {
    m_surface->requestRedraw();
  }
}

void DialogPopupHost::requestUpdateOnly() {
  if (m_surface != nullptr) {
    m_surface->requestUpdateOnly();
  }
}


std::uint32_t DialogPopupHost::width() const noexcept { return m_surface != nullptr ? m_surface->width() : 0; }

std::uint32_t DialogPopupHost::height() const noexcept { return m_surface != nullptr ? m_surface->height() : 0; }

Renderer& DialogPopupHost::renderer() const noexcept { return m_surface->renderTarget().renderer(); }

void DialogPopupHost::cancel() {
  if (m_surface == nullptr) {
    return;
  }
  const bool accepted = static_cast<bool>(m_acceptThen); // dismissed after an accept: the pick stands
  const std::weak_ptr<bool> alive = m_alive;
  destroyPopup();
  if (!accepted && !alive.expired()) {
    cancelToFacade();
  }
}

void DialogPopupHost::prepareFrame(bool needsUpdate, bool needsLayout) {
  if (m_surface == nullptr || m_renderContext == nullptr) {
    return;
  }

  const auto width = m_surface->width();
  const auto height = m_surface->height();
  if (width == 0 || height == 0) {
    return;
  }

  m_renderContext->makeCurrent(m_surface->renderTarget());

  const bool needsSceneBuild = m_sceneRoot == nullptr
      || (rebuildsOnResize()
          && (static_cast<std::uint32_t>(std::round(m_sceneRoot->width())) != width
              || static_cast<std::uint32_t>(std::round(m_sceneRoot->height())) != height));
  if (needsSceneBuild) {
    buildScene(width, height);
  }

  if (needsUpdate) {
    UiPhaseScope updatePhase(UiPhase::Update);
    runUpdatePhase();
  }
  if (needsLayout) {
    UiPhaseScope layoutPhase(UiPhase::Layout);
    layoutScene(static_cast<float>(width), static_cast<float>(height));
  }
  if (needsUpdate && m_sceneRoot != nullptr && m_sceneRoot->layoutDirty()) {
    requestLayout();
  }
}

void DialogPopupHost::buildScene(std::uint32_t width, std::uint32_t height) {
  (void)width;
  (void)height;
  m_sceneRoot = ui::node({});
  m_sceneRoot->setAnimationManager(&m_animations);
  buildCard(*m_sceneRoot);

  auto content = ui::node({});
  m_contentNode = content.get();
  m_sceneRoot->addChild(std::move(content));

  m_inputDispatcher.setSceneRoot(m_sceneRoot.get());
  // Popup grabs keyboard focus before the compositor delivers a text_input enter; allow IME activation on
  // keyboard focus alone. Other surfaces keep the strict protocol-enter gate.
  m_inputDispatcher.setTextInputContext(
      m_surface.get(), m_display->textInputService(), /*keyboardFocusActivation=*/true, m_parentSurface
  );
  m_inputDispatcher.setCursorShapeCallback([this](std::uint32_t serial, CursorShape shape) {
    m_display->setCursorShape(serial, std::to_underlying(shape));
  });
  m_surface->setSceneRoot(m_sceneRoot.get());

  populateContent(
      m_contentNode, static_cast<std::uint32_t>(std::round(m_chrome.contentWidth)),
      static_cast<std::uint32_t>(std::round(m_chrome.contentHeight))
  );

  if (auto* focusArea = initialFocusArea(); focusArea != nullptr) {
    m_inputDispatcher.setFocus(focusArea);
  }

  layoutScene(static_cast<float>(width), static_cast<float>(height));
  syncPointerStateFromCurrentPosition();

  deferWhileAlive([this] {
    if (m_surface == nullptr) {
      return;
    }
    if (auto* focusArea = initialFocusArea(); focusArea != nullptr) {
      m_inputDispatcher.setFocus(focusArea);
    }
  });
}

void DialogPopupHost::buildCard(Node& root) {
  m_panelShadow = popup_chrome::addShadow(
      root, nullptr, m_chrome, shadowStyle(), Style::scaledRadius(Tokens::componentDialogRadius)
  );
  auto bg = ui::box({
      .configure = [](Box& box) { box.setDialogStyle(); },
  });
  m_bgNode = static_cast<Box*>(root.addChild(std::move(bg)));
}

popup_motion::Rect DialogPopupHost::cardRect() const {
  return {m_chrome.contentX(), m_chrome.contentY(), m_chrome.contentWidth, m_chrome.contentHeight};
}

void DialogPopupHost::deferWhileAlive(std::function<void()> fn) {
  DeferredCall::callLater([alive = std::weak_ptr<bool>(m_alive), fn = std::move(fn)] {
    if (!alive.expired()) {
      fn();
    }
  });
}

void DialogPopupHost::syncSceneGeometryFromSurface() {
  if (m_sceneRoot == nullptr || m_surface == nullptr) {
    return;
  }
  const std::uint32_t surfaceWidth = m_surface->width();
  const std::uint32_t surfaceHeight = m_surface->height();
  if (surfaceWidth == 0 || surfaceHeight == 0) {
    return;
  }

  const auto surfW = static_cast<float>(surfaceWidth);
  const auto surfH = static_cast<float>(surfaceHeight);
  if (surfaceWidth != m_chrome.surfaceWidth || surfaceHeight != m_chrome.surfaceHeight) {
    const auto& bleed = m_chrome.bleed;
    m_chrome.contentWidth = std::max(1.0F, surfW - static_cast<float>(bleed.left + bleed.right));
    m_chrome.contentHeight = std::max(1.0F, surfH - static_cast<float>(bleed.up + bleed.down));
    m_chrome.surfaceWidth = surfaceWidth;
    m_chrome.surfaceHeight = surfaceHeight;
    popup_chrome::setContentInputRegion(*m_surface, m_chrome);
  }

  m_sceneRoot->setSize(surfW, surfH);
  const popup_motion::Rect card = cardRect();
  const float panelX = card.x;
  const float panelY = card.y;
  const float panelW = card.width;
  const float panelH = card.height;
  if (m_panelShadow != nullptr && Style::popupShadowsEnabled()) {
    const auto shadow = shadowStyle();
    const auto offset = shadowDirectionOffset(shadow.direction);
    m_panelShadow->setPosition(panelX + static_cast<float>(offset.x), panelY + static_cast<float>(offset.y));
    m_panelShadow->setFrameSize(panelW, panelH);
  }
  if (m_bgNode != nullptr) {
    m_bgNode->setPosition(panelX, panelY);
    m_bgNode->setSize(panelW, panelH);
  }
  const float padding = computePadding(uiScale());
  const float contentWidth = panelW - padding * 2.0F;
  const float contentHeight = panelH - padding * 2.0F;
  if (m_contentNode != nullptr) {
    m_contentNode->setPosition(panelX + padding, panelY + padding);
    m_contentNode->setSize(contentWidth, contentHeight);
  }
}

void DialogPopupHost::layoutScene(float width, float height) {
  (void)width;
  (void)height;
  if (m_sceneRoot == nullptr || m_surface == nullptr) {
    return;
  }

  syncSceneGeometryFromSurface();

  const float padding = computePadding(uiScale());
  float contentWidth = m_chrome.contentWidth - padding * 2.0F;
  float contentHeight = m_chrome.contentHeight - padding * 2.0F;

  layoutSheet(contentWidth, contentHeight);

  syncSceneGeometryFromSurface();
}

bool DialogPopupHost::mapPointerEvent(const PointerEvent& event, float& localX, float& localY) const noexcept {
  if (m_surface == nullptr) {
    return false;
  }

  Surface* eventSurface = resolveEventSurface(event);
  if (eventSurface == nullptr) {
    return false;
  }

  if (m_inputDispatcher.pointerCaptured() && event.type != PointerEvent::Type::Leave) {
    if (ownsSurface(eventSurface)) {
      localX = static_cast<float>(event.sx);
      localY = static_cast<float>(event.sy);
      return true;
    }
    if (eventSurface == m_parentSurface) {
      localX = static_cast<float>(event.sx) - static_cast<float>(m_surface->configuredX());
      localY = static_cast<float>(event.sy) - static_cast<float>(m_surface->configuredY());
      return true;
    }
  }

  if (ownsSurface(eventSurface)) {
    localX = static_cast<float>(event.sx);
    localY = static_cast<float>(event.sy);
    return true;
  }

  if (eventSurface != m_parentSurface) {
    return false;
  }

  localX = static_cast<float>(event.sx) - static_cast<float>(m_surface->configuredX());
  localY = static_cast<float>(event.sy) - static_cast<float>(m_surface->configuredY());

  if (event.type == PointerEvent::Type::Leave) {
    return m_pointerInside || m_inputDispatcher.pointerCaptured();
  }

  const float left = m_chrome.contentX();
  const float top = m_chrome.contentY();
  const float right = m_chrome.contentRight();
  const float bottom = m_chrome.contentBottom();
  if (m_inputDispatcher.pointerCaptured()) {
    return true;
  }
  if (event.type == PointerEvent::Type::Button && m_pointerInside) {
    return true;
  }
  return localX >= left && localY >= top && localX < right && localY < bottom;
}

void DialogPopupHost::syncPointerStateFromCurrentPosition() {
  if (m_display == nullptr || m_surface == nullptr || !m_display->hasPointerPosition()) {
    return;
  }

  PointerEvent synthetic;
  synthetic.type = PointerEvent::Type::Motion;
  synthetic.surface = m_display->pointerSurface();
  synthetic.sx = m_display->lastPointerX();
  synthetic.sy = m_display->lastPointerY();
  synthetic.serial = m_display->lastInputSerial();

  float localX = 0.0F;
  float localY = 0.0F;
  if (!mapPointerEvent(synthetic, localX, localY)) {
    return;
  }

  m_pointerInside = true;
  m_inputDispatcher.pointerEnter(localX, localY, synthetic.serial);
  markDirtyTail();
}

bool DialogPopupHost::ownsSurface(const Surface* surface) const noexcept {
  return m_surface != nullptr && surface != nullptr && surface == m_surface.get();
}

Surface* DialogPopupHost::resolveEventSurface(const PointerEvent& event) const noexcept {
  Surface* eventSurface = event.surface;
  if (eventSurface == nullptr && event.type == PointerEvent::Type::Motion && m_display != nullptr) {
    eventSurface = m_display->pointerSurface();
  }
  return eventSurface;
}

std::optional<LayerPopupParentContext> DialogPopupHost::resolveParentContext() const {
  if (m_display == nullptr || m_popupHosts == nullptr) {
    return std::nullopt;
  }
  return m_popupHosts->resolveForInput(*m_display);
}

void DialogPopupHost::markDirtyTail() {
  if (m_sceneRoot == nullptr) {
    return;
  }
  // An animation input started (a lens travel, a press) needs its first frame even when nothing is dirty yet.
  if (!m_sceneRoot->paintDirty() && !m_sceneRoot->layoutDirty() && !m_animations.hasActive()) {
    return;
  }
  if (m_sceneRoot->layoutDirty()) {
    requestLayout();
  } else {
    requestRedraw();
  }
}
