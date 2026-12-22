#include "ui/controls/context_menu_popup.h"

#include "core/deferred_call.h"
#include "core/input/key_symbols.h"
#include "core/input/keybind_matcher.h"
#include "core/log.h"
#include "core/ui_phase.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/node.h"
#include "ui/controls/scroll_view.h"
#include "ui/palette.h"
#include "ui/popup_chrome.h"
#include "ui/style.h"
#include "ui/tooltip/tooltip_manager.h"
#include "platform/display.h"
#include "platform/input_events.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace {

  constexpr Logger kLog("context-menu-popup");

} // namespace

std::vector<ContextMenuPopup*> ContextMenuPopup::s_openMenus;

ContextMenuPopup::ContextMenuPopup(Display& display, RenderContext& renderContext)
    : m_display(display), m_renderContext(renderContext) {}

ContextMenuPopup::~ContextMenuPopup() {
  if (m_alive != nullptr) {
    *m_alive = false;
  }
  closeMenu(Exit::Cut);
}

ContextMenuPopupPlacement ContextMenuPopup::edgePlacement(std::string_view edge, std::int32_t gap) noexcept {
  using popup_chrome::HorizontalAttachment;
  using popup_chrome::VerticalAttachment;
  if (edge == "bottom") {
    return {
        .anchor = PopupAnchor::Top,
        .gravity = PopupGravity::Top,
        .offsetY = -gap,
        .chromeAttachment = {.horizontal = HorizontalAttachment::Center, .vertical = VerticalAttachment::Bottom},
    };
  }
  if (edge == "left") {
    return {
        .anchor = PopupAnchor::Right,
        .gravity = PopupGravity::Right,
        .offsetX = gap,
        .chromeAttachment = {.horizontal = HorizontalAttachment::Left, .vertical = VerticalAttachment::Center},
    };
  }
  if (edge == "right") {
    return {
        .anchor = PopupAnchor::Left,
        .gravity = PopupGravity::Left,
        .offsetX = -gap,
        .chromeAttachment = {.horizontal = HorizontalAttachment::Right, .vertical = VerticalAttachment::Center},
    };
  }
  return {
      .anchor = PopupAnchor::Bottom,
      .gravity = PopupGravity::Bottom,
      .offsetY = gap,
      .chromeAttachment = {.horizontal = HorizontalAttachment::Center, .vertical = VerticalAttachment::Top},
  };
}

PopupAnchorRect
ContextMenuPopup::acrossBar(PopupAnchorRect item, std::string_view edge, std::int32_t thickness) noexcept {
  const bool vertical = edge == "left" || edge == "right";
  std::int32_t& start = vertical ? item.x : item.y;
  std::int32_t& extent = vertical ? item.width : item.height;
  const std::int32_t across = std::max(extent, thickness);
  start -= (across - extent) / 2;
  extent = across;
  return item;
}

void ContextMenuPopup::open(ContextMenuPopupRequest request) {
  const auto alive = m_alive;
  if (!request.grow) {
    popup_return::endOver(request.parent.surface);
  }
  closeMenu(request.grow ? Exit::Return : Exit::Cut);
  if (!*alive || isOpen()) {
    return; // The dismissal callback destroyed this owner or opened a replacement.
  }
  m_openEpoch.advance();
  const auto epoch = m_openEpoch.ticket();

  const ContextMenuPopupPlacement defaultPlacement{
      .anchor = PopupAnchor::Bottom,
      .gravity = PopupGravity::Bottom,
      .offsetX = 0,
      .offsetY = static_cast<std::int32_t>(Style::spaceXs),
      .chromeAttachment = popup_chrome::Attachment{
          .horizontal = popup_chrome::HorizontalAttachment::Center, .vertical = popup_chrome::VerticalAttachment::Top
      },
  };
  const ContextMenuPopupPlacement resolvedPlacement = request.placement.value_or(defaultPlacement);
  m_attachment = resolvedPlacement.chromeAttachment;
  m_contentScale = std::max(0.1F, request.contentScale);
  m_sizing = {
      .width = request.menuWidth,
      .minWidth = request.minMenuWidth,
      .maxWidth = request.maxMenuWidth,
      .maxVisible = request.maxVisible,
  };
  // Text measures at the scale it draws at: the parent's. An app window does not know its output, so the
  // output's scale is only the fallback.
  if (request.parent.surface != nullptr) {
    m_sizing.textScale = request.parent.surface->effectiveBufferScale();
  } else if (const auto out = m_display.outputInfo(request.parent.output); out.has_value()) {
    m_sizing.textScale = out->scale;
  }
  measureCard(request.entries);
  m_place = {.parent = m_parentMenu != nullptr ? m_parentMenu->m_place.parent : request.parent};
  m_output = request.parent.output;
  m_shellLayer = m_parentMenu != nullptr ? m_parentMenu->m_shellLayer
                                         : request.parent.surface == nullptr || request.parent.surface->isShellLayer();
  m_tone = m_shellLayer ? glassTone(glass::Kind::Shape) : PaletteTone::Scheme;
  m_scrollState = {};
  m_scrollView = nullptr;
  m_menu = nullptr;
  m_highlightedIndex = request.initialHighlight;

  m_popupConfig = {
      .anchorX = request.anchor.x,
      .anchorY = request.anchor.y,
      .anchorWidth = std::max(1, request.anchor.width),
      .anchorHeight = std::max(1, request.anchor.height),
      .width = m_chrome.surfaceWidth,
      .height = m_chrome.surfaceHeight,
      .anchor = resolvedPlacement.anchor,
      .gravity = resolvedPlacement.gravity,
      .constraintAdjustment = resolvedPlacement.constraintAdjustment,
      .offsetX = resolvedPlacement.offsetX,
      .offsetY = resolvedPlacement.offsetY,
      .serial = request.inputSerial.value_or(m_display.lastInputSerial()),
      .grab = true,
  };
  popup_chrome::applyToConfig(m_popupConfig, m_chrome, m_attachment);

  m_surface = m_display.createPopup();
  m_surface->setRenderContext(&m_renderContext);
  m_surface->setAnimationManager(&m_animations);
  if (request.onFirstPresent) {
    m_surface->callOnNextPresent(std::move(request.onFirstPresent));
  }

  m_scale = request.grow ? 0.92F : 1.0F;
  m_opacity = request.grow ? 0.0F : 1.0F;
  if (request.grow) {
    // Reduced motion: the scale jumps (spatial) and only the fade runs.
    m_scaleAnim = m_animations.animateSpatial(
        m_scale, 1.0F, Style::spring(Tokens::springOpen),
        [this](float v) {
          m_scale = v;
          applyTransform();
        },
        [this] { m_scaleAnim = 0; }
    );
    m_opacityAnim = m_animations.animateSpring(
        m_opacity, 1.0F, Style::spring(Tokens::springFade),
        [this](float v) {
          m_opacity = v;
          applyTransform();
        },
        [this] { m_opacityAnim = 0; }
    );
  }

  auto* self = this;

  m_surface->setConfigureCallback([self](std::uint32_t /*w*/, std::uint32_t /*h*/) {
    self->m_surface->requestLayout();
  });
  // A glass style change rebuilds the card, so its material follows the new style.
  m_glassConn = Style::glassChanged().connect([self] {
    if (self->m_surface != nullptr) {
      self->m_surface->requestLayout();
    }
  });

  m_entries = std::move(request.entries);
  m_surface->setPrepareFrameCallback([self](bool /*needsUpdate*/, bool needsLayout) {
    if (self->m_surface == nullptr) {
      return;
    }
    const auto& chrome = self->m_chrome;
    const float contentScale = self->m_contentScale;

    const auto width = self->m_surface->width();
    const auto height = self->m_surface->height();
    if (width == 0 || height == 0) {
      return;
    }

    self->m_renderContext.makeCurrent(self->m_surface->renderTarget());

    const bool needsSceneBuild = self->m_sceneRoot == nullptr
        || static_cast<std::uint32_t>(std::round(self->m_sceneRoot->width())) != width
        || static_cast<std::uint32_t>(std::round(self->m_sceneRoot->height())) != height;
    if (!needsSceneBuild && !needsLayout) {
      return;
    }

    UiPhaseScope layoutPhase(UiPhase::Layout);

    if (self->m_menu != nullptr) {
      self->m_highlightedIndex = self->m_menu->highlightedIndex();
    }

    const auto fw = static_cast<float>(width);
    const auto fh = static_cast<float>(height);

    self->m_sceneRoot = std::make_unique<Node>();
    self->m_sceneRoot->setPaletteTone(self->m_tone);
    self->m_sceneRoot->setAnimationManager(&self->m_animations);
    self->m_sceneRoot->setSize(fw, fh);
    self->m_sceneRoot->setTransformOrigin(self->m_originX, self->m_originY);
    self->m_sceneRoot->setScale(self->m_scale);
    self->m_sceneRoot->setOpacity(self->m_opacity);
    popup_chrome::addShadow(
        *self->m_sceneRoot, self->m_surface.get(), chrome, self->m_shadowConfig, Style::scaledMenuRadius(contentScale)
    );
    Box* card = popup_chrome::addCardBackground(*self->m_sceneRoot, chrome, contentScale, self->m_shellLayer);
    if (self->m_surface != nullptr) {
      self->m_cardGlass.build(
          *self->m_surface, popup_chrome::menuCardShape(chrome, contentScale, self->m_shellLayer), *card,
          *self->m_sceneRoot, self->m_originX, self->m_originY, self->m_scale, self->m_opacity
      );
    }

    auto scrollView = std::make_unique<ScrollView>();
    scrollView->setAnimationManager(&self->m_animations);
    scrollView->setPosition(chrome.contentX(), chrome.contentY());
    scrollView->setSize(chrome.contentWidth, chrome.contentHeight);
    scrollView->setContentScale(contentScale);
    scrollView->setViewportPaddingH(0.0F);
    scrollView->setViewportPaddingV(0.0F);
    scrollView->clearFill();
    scrollView->clearBorder();
    scrollView->setRadius(0.0F);
    scrollView->bindState(&self->m_scrollState);
    scrollView->setScrollbarVisible(true);
    scrollView->setScrollbarInsetV(Style::scaledMenuRadius(contentScale));

    auto ctrl = std::make_unique<ContextMenuControl>();
    ContextMenuControl* menuPtr = ctrl.get();
    ctrl->setContentScale(contentScale);
    ctrl->setMenuWidth(chrome.contentWidth);
    // Lay out every entry; ScrollView clips to maxVisible viewport height.
    ctrl->setMaxVisible(self->m_entries.size());
    ctrl->setEntries(self->m_entries);
    ctrl->setHighlightedIndex(self->m_highlightedIndex);
    self->m_highlightedIndex = ctrl->highlightedIndex();
    ctrl->setRedrawCallback([self] {
      if (self->m_surface)
        self->m_surface->requestRedraw();
    });
    ctrl->setOnActivate([self](const ContextMenuControlEntry& e) { self->deferActivation(e); });
    ctrl->setOnSubmenuOpen([self](const ContextMenuControlEntry& /*entry*/, float /*rowCenterY*/) {
      if (self->m_menu != nullptr) {
        self->openSubmenu(self->m_menu->highlightedIndex());
      }
    });
    scrollView->content()->addChild(std::move(ctrl));
    ScrollView* scrollPtr = scrollView.get();
    scrollView->layout(self->m_surface->renderTarget().renderer());

    self->m_scrollView = scrollPtr;
    self->m_menu = menuPtr;
    self->ensureHighlightedVisible();

    self->m_sceneRoot->addChild(std::move(scrollView));
    self->m_inputDispatcher.setSceneRoot(self->m_sceneRoot.get());
    self->m_inputDispatcher.setCursorShapeCallback([self](std::uint32_t serial, CursorShape shape) {
      self->m_display.setCursorShape(serial, std::to_underlying(shape));
    });
    self->m_surface->setSceneRoot(self->m_sceneRoot.get());
    // The Grow springs started before the surface was configured: make sure the frame loop ticks them.
    if (self->m_animations.hasActive()) {
      self->m_surface->requestFrameTick();
    }
  });

  m_surface->setDismissedCallback([self] { self->deferClose(true); });

  // The grabbing popup needs keyboard focus before it maps, or ESC cannot reach it.
  if (request.parent.surface != nullptr) {
    m_keyboardParent = request.parent.surface;
    m_keyboardParent->setPopupKeyboardFocus(true);
  }

  const bool initialized = m_surface->initialize(request.parent, m_popupConfig);
  // Wayland initialization pumps events and can close or replace the popup.
  if (!*alive || !m_openEpoch.current(epoch)) {
    return;
  }
  if (!initialized) {
    kLog.warn("failed to create context menu popup");
    restoreParentKeyboardInteractivity();
    m_surface.reset();
    return;
  }

  popup_chrome::setContentInputRegion(*m_surface, m_chrome);
  m_pointerParentSurface =
      request.pointerParentSurface != nullptr ? request.pointerParentSurface : request.parent.surface;
  s_openMenus.push_back(this);
  TooltipManager::instance().onHoverChange(nullptr, nullptr, OutputId::None);
}

void ContextMenuPopup::measureCard(const std::vector<ContextMenuControlEntry>& entries) {
  // maxVisible caps the popup viewport; all entries remain reachable via scroll.
  const std::size_t maxVisible = m_sizing.maxVisible > 0 ? m_sizing.maxVisible : std::max<std::size_t>(1, entries.size());
  const float menuHeight = ContextMenuControl::preferredHeight(entries, maxVisible, m_contentScale);
  float menuWidth = m_sizing.width;
  if (menuWidth <= 0.0F) {
    ScaledRenderer measureRenderer(m_renderContext, m_sizing.textScale);
    menuWidth = ContextMenuControl::preferredWidth(measureRenderer, entries, m_contentScale);
    // Rulebook 9.9: a menu is 160 to 320 wide, from its longest item; longer labels ellipsize.
    const float maxWidth = m_sizing.maxWidth > 0.0F ? m_sizing.maxWidth : Tokens::componentMenuMaxWidth * m_contentScale;
    const float minWidth = m_sizing.minWidth > 0.0F ? m_sizing.minWidth : Tokens::componentMenuMinWidth * m_contentScale;
    menuWidth = std::max(std::min(menuWidth, maxWidth), minWidth);
  }
  m_chrome = popup_chrome::computeGeometry(menuWidth, menuHeight, m_shadowConfig, Style::popupShadowsEnabled());
  m_contentX = m_chrome.contentX();
  m_contentY = m_chrome.contentY();
  m_contentWidth = m_chrome.contentWidth;
  // The anchor corner of the card: Grow starts there and Return goes back to it.
  m_originX = m_contentX
      + (m_attachment.horizontal == popup_chrome::HorizontalAttachment::Left        ? 0.0F
             : m_attachment.horizontal == popup_chrome::HorizontalAttachment::Right ? m_contentWidth
                                                                                    : m_contentWidth * 0.5F);
  m_originY = m_contentY
      + (m_attachment.vertical == popup_chrome::VerticalAttachment::Top          ? 0.0F
             : m_attachment.vertical == popup_chrome::VerticalAttachment::Bottom ? m_chrome.contentHeight
                                                                                 : m_chrome.contentHeight * 0.5F);
}

void ContextMenuPopup::updateEntries(std::vector<ContextMenuControlEntry> entries) {
  if (!isOpen() || m_closing || m_dismissRequested) {
    return;
  }
  const auto follow = [&](std::size_t index) {
    if (index >= m_entries.size()) {
      return ContextMenuControl::kNoHighlight;
    }
    const auto it = std::ranges::find_if(entries, [id = m_entries[index].id](const ContextMenuControlEntry& e) {
      return !e.separator && e.id == id;
    });
    return it != entries.end() ? static_cast<std::size_t>(it - entries.begin()) : ContextMenuControl::kNoHighlight;
  };
  const std::size_t highlighted = follow(m_menu != nullptr ? m_menu->highlightedIndex() : m_highlightedIndex);
  if (const std::size_t hovered = follow(m_hoveredRow); hovered != m_hoveredRow) {
    m_submenuTimer.stop();
    m_hoveredRow = hovered;
  }
  if (m_childIndex < m_entries.size()) {
    const std::size_t row = follow(m_childIndex);
    if (row < entries.size() && entries[row].enabled && (entries[row].hasSubmenu || !entries[row].children.empty())) {
      m_childIndex = row;
    } else {
      closeSubmenu();
    }
  }

  m_entries = std::move(entries);
  m_highlightedIndex = highlighted;
  const auto before = m_chrome;
  measureCard(m_entries);
  if (m_menu != nullptr) {
    m_menu->setEntries(m_entries);
    m_menu->setMaxVisible(m_entries.size());
    m_menu->setMenuWidth(m_contentWidth);
    ScaledRenderer renderer(m_renderContext, m_sizing.textScale);
    m_menu->layout(renderer);
    m_menu->setHighlightedIndex(highlighted);
  }
  if (m_chrome.surfaceWidth != before.surfaceWidth || m_chrome.surfaceHeight != before.surfaceHeight) {
    m_popupConfig.width = m_chrome.surfaceWidth;
    m_popupConfig.height = m_chrome.surfaceHeight;
    popup_chrome::setContentInputRegion(*m_surface, m_chrome);
    (void)m_surface->resize(m_chrome.surfaceWidth, m_chrome.surfaceHeight, false);
  }
  m_surface->requestLayout();

  if (m_child != nullptr && m_child->isOpen() && m_menu != nullptr) {
    const PopupAnchorRect anchor = submenuAnchor(m_childIndex);
    PopupSurfaceConfig& config = m_child->m_popupConfig;
    if (anchor.x != config.anchorX || anchor.y != config.anchorY || anchor.width != config.anchorWidth) {
      config.anchorX = anchor.x;
      config.anchorY = anchor.y;
      config.anchorWidth = anchor.width;
      config.anchorHeight = anchor.height;
      (void)m_child->m_surface->repositionAnchor(config);
    }
  }
}

void ContextMenuPopup::updateSubmenu(std::int32_t parentId, std::vector<ContextMenuControlEntry> entries) {
  if (m_child == nullptr || !m_child->isOpen() || m_childIndex >= m_entries.size()) {
    return;
  }
  if (m_entries[m_childIndex].id == parentId) {
    m_child->updateEntries(std::move(entries));
  } else {
    m_child->updateSubmenu(parentId, std::move(entries));
  }
}

void ContextMenuPopup::relayoutOpen() {
  for (ContextMenuPopup* menu : s_openMenus) {
    if (menu->m_surface != nullptr) {
      menu->m_surface->requestLayout();
    }
  }
}

void ContextMenuPopup::close() { closeMenu(Exit::Return); }

void ContextMenuPopup::closeMenu(Exit exit) {
  // An item already picked still runs when the owner closes the menu first; a dismissal cancels it.
  auto pending = std::exchange(m_pendingActivation, std::nullopt);
  const bool keep = pending.has_value() && m_closing && !m_dismissRequested && !m_compositorDismissed
      && pending->accepted() && pending->onActivate;
  const std::weak_ptr<bool> alive = m_alive;
  const LatestRequest::Ticket epoch{m_openEpoch.ticket().id + 1};
  closeChain(exit);
  if (!keep || alive.expired()) {
    return;
  }
  DeferredCall::callLater([this, alive, epoch, pending = std::move(*pending)] {
    const auto token = alive.lock();
    if (token != nullptr && *token && m_openEpoch.current(epoch)) {
      pending.onActivate(pending.entry);
    }
  });
}

void ContextMenuPopup::closeChain(Exit exit) {
  updatePlace();
  std::unique_ptr<Popup> surface = std::move(m_surface);
  std::unique_ptr<Node> scene = std::move(m_sceneRoot);
  const bool wasOpen = surface != nullptr;
  if (wasOpen) {
    m_openEpoch.advance();
  }
  const popup_return::Motion motion{
      .originX = m_originX,
      .originY = m_originY,
      .scale = m_scale,
      .opacity = m_opacity,
      .scaleVelocity = m_animations.velocity(m_scaleAnim),
      .opacityVelocity = m_animations.velocity(m_opacityAnim),
  };
  m_closing = false;
  m_dismissRequested = false;
  m_compositorDismissed = false;
  m_animations.cancelAll();
  m_scaleAnim = m_opacityAnim = 0;
  std::erase(s_openMenus, this);
  m_menu = nullptr;
  m_scrollView = nullptr;
  m_glassConn.disconnect();
  m_cardGlass.reset();
  m_pointerParentSurface = nullptr;
  m_pointerInside = false;
  m_submenuTimer.stop();
  m_hoveredRow = ContextMenuControl::kNoHighlight;
  m_aim.reset();
  if (wasOpen && scene != nullptr && exit == Exit::Return) {
    popup_return::play(
        m_display, m_renderContext, *surface, *scene, m_place, motion,
        popup_chrome::menuCardShape(m_chrome, m_contentScale, m_shellLayer)
    );
  }
  scene.reset();
  // xdg_popup: the topmost popup goes first.
  closeSubmenu(exit);
  restoreParentKeyboardInteractivity();
  surface.reset();
  if (wasOpen && m_onDismissed) {
    m_onDismissed();
  }
}

void ContextMenuPopup::updatePlace() {
  if (m_surface == nullptr) {
    return;
  }
  m_place.x = m_surface->configuredX();
  m_place.y = m_surface->configuredY();
  if (m_parentMenu != nullptr) {
    m_parentMenu->updatePlace();
    m_place.x += m_parentMenu->m_place.x;
    m_place.y += m_parentMenu->m_place.y;
  }
}

bool ContextMenuPopup::isOpen() const noexcept { return m_surface != nullptr; }

void ContextMenuPopup::applyTransform() {
  if (m_sceneRoot != nullptr) {
    m_sceneRoot->setScale(m_scale);
    m_sceneRoot->setOpacity(m_opacity);
    m_cardGlass.apply(m_scale, m_opacity);
  }
  if (m_surface != nullptr) {
    m_surface->requestRedraw();
  }
}

ContextMenuPopup* ContextMenuPopup::rootMenu() noexcept {
  auto* root = this;
  while (root->m_parentMenu != nullptr && root->m_parentMenu->isOpen()) {
    root = root->m_parentMenu;
  }
  return root;
}

void ContextMenuPopup::deferActivation(ContextMenuControlEntry entry) {
  auto* root = rootMenu();
  if (!isOpen() || m_closing || m_dismissRequested || root->m_closing || root->m_dismissRequested) {
    return;
  }
  const std::weak_ptr<bool> alive = root->m_alive;
  const auto epoch = root->m_openEpoch.ticket();
  const std::weak_ptr<bool> sourceAlive = m_alive;
  const auto sourceEpoch = m_openEpoch.ticket();
  auto onActivate = root->m_onActivate;

  for (auto* menu = root; menu != nullptr && menu->isOpen(); menu = menu->m_child.get()) {
    menu->m_closing = true;
    menu->m_submenuTimer.stop();
  }
  root->m_pendingActivation = PendingActivation{
      .source = this,
      .sourceAlive = sourceAlive,
      .sourceEpoch = sourceEpoch,
      .onActivate = std::move(onActivate),
      .entry = std::move(entry),
  };
  // Out of the input dispatch of the scene that closes. The pick never waits for the way out.
  DeferredCall::callLater([root, alive, epoch] {
    const auto token = alive.lock();
    if (token == nullptr || !*token || !root->m_openEpoch.current(epoch) || root->m_dismissRequested) {
      return;
    }
    const auto pending = std::exchange(root->m_pendingActivation, std::nullopt);
    const bool accepted = pending.has_value() && pending->accepted();
    // Run only after closing the grabbed chain. The action may open another popup.
    const LatestRequest::Ticket justClosed{epoch.id + 1};
    root->closeChain(Exit::Return);
    if (*token && root->m_openEpoch.current(justClosed) && accepted && pending->onActivate) {
      pending->onActivate(pending->entry);
    }
  });
}

bool ContextMenuPopup::PendingActivation::accepted() const {
  const auto alive = sourceAlive.lock();
  return alive != nullptr && *alive && source->m_openEpoch.current(sourceEpoch);
}

void ContextMenuPopup::deferClose(bool compositorDismissal) {
  // A compositor dismissal of a submenu during an activation cancels the whole chain.
  auto* target = m_closing ? rootMenu() : this;
  // popup_done takes effect immediately, even if the close is already queued
  // behind keyboard navigation. Escape keeps its original queue ordering.
  target->m_compositorDismissed |= compositorDismissal;
  if (target->m_dismissRequested) {
    return;
  }
  target->m_dismissRequested = true;
  const std::weak_ptr<bool> alive = target->m_alive;
  const auto epoch = target->m_openEpoch.ticket();
  DeferredCall::callLater([target, alive, epoch] {
    const auto token = alive.lock();
    if (token != nullptr && *token && target->m_openEpoch.current(epoch)) {
      target->close();
    }
  });
}

void ContextMenuPopup::setOnActivate(std::function<void(const ContextMenuControlEntry&)> callback) {
  m_onActivate = std::move(callback);
}

void ContextMenuPopup::setOnDismissed(std::function<void()> callback) { m_onDismissed = std::move(callback); }

void ContextMenuPopup::setOnNavigate(std::function<void(int)> callback) { m_onNavigate = std::move(callback); }

void ContextMenuPopup::setShadowConfig(const ShadowStyle& shadow) {
  if (m_shadowConfig == shadow) {
    return;
  }
  m_shadowConfig = shadow;
  if (isOpen()) {
    close();
  }
}

bool ContextMenuPopup::onPointerEvent(const PointerEvent& event) {
  if (!isOpen()) {
    return false;
  }
  if (m_closing || m_dismissRequested) {
    return true;
  }
  if (m_child != nullptr && m_child->isOpen() && m_child->onPointerEvent(event)) {
    return true;
  }

  const bool captured = m_inputDispatcher.pointerCaptured();
  const bool onPopup = (event.surface != nullptr && event.surface == m_surface.get());
  auto localX = static_cast<float>(event.sx);
  auto localY = static_cast<float>(event.sy);
  // While a press holds the pointer capture (e.g. a scrollbar thumb drag), events sliding onto the
  // parent surface are translated into popup-local coordinates so the drag keeps tracking instead
  // of being cut off at the popup edge.
  bool mapped = onPopup;
  if (!onPopup
      && captured
      && m_surface != nullptr
      && event.surface != nullptr
      && event.surface == m_pointerParentSurface) {
    localX -= static_cast<float>(m_surface->configuredX());
    localY -= static_cast<float>(m_surface->configuredY());
    mapped = true;
  }

  switch (event.type) {
  case PointerEvent::Type::Enter:
    if (onPopup) {
      m_pointerInside = true;
      m_inputDispatcher.pointerEnter(localX, localY, event.serial);
    } else if (mapped) {
      // Parent-surface enter during a captured drag: swallow it so the parent's hover
      // states don't react while the drag owns the pointer.
      return true;
    }
    break;
  case PointerEvent::Type::Leave:
    if (onPopup) {
      m_pointerInside = false;
      m_submenuTimer.stop();
      m_hoveredRow = ContextMenuControl::kNoHighlight;
      // A captured drag survives leaving the surface; the deferred leave is delivered on release.
      if (!captured) {
        m_inputDispatcher.pointerLeave();
      }
    }
    break;
  case PointerEvent::Type::Motion:
    if (mapped || m_pointerInside) {
      if (onPopup) {
        m_pointerInside = true;
      }
      m_inputDispatcher.pointerMotion(localX, localY, 0);
      if (onPopup) {
        trackSubmenuHover(localX, localY);
      }
      return true;
    }
    break;
  case PointerEvent::Type::Button:
    if (mapped || m_pointerInside) {
      if (onPopup) {
        m_pointerInside = true;
      }
      const bool pressed = event.pressed;
      m_inputDispatcher.pointerButton(localX, localY, event.button, pressed, event.serial, event.time, event.touch);
      if (!pressed && captured && !onPopup) {
        m_pointerInside = false;
        m_inputDispatcher.pointerLeave();
      }
      return true;
    }
    break;
  case PointerEvent::Type::Axis:
    if (onPopup || m_pointerInside) {
      if (onPopup) {
        m_pointerInside = true;
      }
      const bool consumed = m_inputDispatcher.pointerAxis(
          localX, localY, event.axis, event.axisSource, event.axisValue, event.axisDiscrete, event.axisValue120,
          event.axisLines
      );
      if (m_surface != nullptr && m_sceneRoot != nullptr) {
        if (m_sceneRoot->layoutDirty()) {
          m_surface->requestLayout();
        } else if (m_sceneRoot->paintDirty() || consumed) {
          m_surface->requestRedraw();
        }
      }
      return consumed || onPopup;
    }
    break;
  }

  if (m_surface != nullptr && m_sceneRoot != nullptr && m_surface->isRunning()) {
    m_surface->requestRedraw();
  }

  return onPopup;
}

void ContextMenuPopup::onKeyboardEvent(const KeyboardEvent& event) {
  if (!isOpen() || !event.pressed || event.preedit || m_closing || m_dismissRequested) {
    return;
  }

  const std::uint32_t sym = event.sym;
  const std::uint32_t modifiers = event.modifiers;

  if (KeybindMatcher::matches(KeybindAction::Cancel, sym, modifiers)) {
    deferClose();
    return;
  }

  if (m_menu == nullptr) {
    return;
  }

  const bool left = KeybindMatcher::matches(KeybindAction::Left, sym, modifiers);
  if (left && m_parentMenu != nullptr) {
    deferClose();
    return;
  }
  if (KeybindMatcher::matches(KeybindAction::Right, sym, modifiers) && canOpenSubmenu(m_menu->highlightedIndex())) {
    openSubmenu(m_menu->highlightedIndex(), true);
    return;
  }
  if (m_onNavigate && (left || KeybindMatcher::matches(KeybindAction::Right, sym, modifiers))) {
    const std::weak_ptr<bool> alive = m_alive;
    const auto epoch = m_openEpoch.ticket();
    DeferredCall::callLater([this, alive, epoch, onNavigate = m_onNavigate, delta = left ? -1 : 1] {
      const auto token = alive.lock();
      if (token != nullptr && *token && m_openEpoch.current(epoch) && !m_compositorDismissed) {
        onNavigate(delta);
      }
    });
    return;
  }

  if (KeybindMatcher::matches(KeybindAction::Down, sym, modifiers)) {
    if (m_menu->moveHighlight(1)) {
      m_highlightedIndex = m_menu->highlightedIndex();
      ensureHighlightedVisible();
      requestVisualUpdate();
      m_submenuTimer.stop();
      closeSubmenu();
    }
  } else if (KeybindMatcher::matches(KeybindAction::Up, sym, modifiers)) {
    if (m_menu->moveHighlight(-1)) {
      m_highlightedIndex = m_menu->highlightedIndex();
      ensureHighlightedVisible();
      requestVisualUpdate();
      m_submenuTimer.stop();
      closeSubmenu();
    }
  } else if (KeybindMatcher::matches(KeybindAction::Validate, sym, modifiers)) {
    (void)m_menu->activateHighlighted();
  } else if (KeySymbol::isHome(sym)) {
    m_menu->setHighlightedIndex(0);
    m_highlightedIndex = m_menu->highlightedIndex();
    ensureHighlightedVisible();
    requestVisualUpdate();
  } else if (KeySymbol::isEnd(sym) && m_menu->entryCount() > 0) {
    m_menu->setHighlightedIndex(m_menu->entryCount() - 1);
    m_highlightedIndex = m_menu->highlightedIndex();
    ensureHighlightedVisible();
    requestVisualUpdate();
  }
}

void ContextMenuPopup::ensureHighlightedVisible() {
  if (m_menu == nullptr || m_scrollView == nullptr || !m_scrollView->scrollable()) {
    return;
  }
  const std::size_t index = m_menu->highlightedIndex();
  const float rowTop = m_menu->rowTop(index);
  const float rowBottom = m_menu->rowBottom(index);
  const float viewportH = m_scrollView->contentViewportHeight();
  const float offset = m_scrollView->scrollOffset();
  if (rowTop < offset) {
    m_scrollView->setScrollOffset(rowTop);
  } else if (rowBottom > offset + viewportH) {
    m_scrollView->setScrollOffset(rowBottom - viewportH);
  }
}

void ContextMenuPopup::requestVisualUpdate() {
  if (m_surface == nullptr || m_sceneRoot == nullptr) {
    return;
  }
  if (m_sceneRoot->layoutDirty()) {
    m_surface->requestLayout();
  } else {
    m_surface->requestRedraw();
  }
}

void ContextMenuPopup::restoreParentKeyboardInteractivity() {
  Surface* parent = std::exchange(m_keyboardParent, nullptr);
  // The parent surface can be destroyed while the menu is open (bar rebuild,
  // output removal). Its proxies are then freed, so only touch it while still registered.
  if (parent == nullptr || !m_display.isLive(parent)) {
    return;
  }
  parent->setPopupKeyboardFocus(false);
}

void ContextMenuPopup::setSubmenuLoader(SubmenuLoader load, std::function<void(std::int32_t)> closed) {
  m_loadSubmenu = std::move(load);
  m_submenuClosed = std::move(closed);
}

bool ContextMenuPopup::canOpenSubmenu(std::size_t index) const {
  return index < m_entries.size() && m_entries[index].enabled
      && (!m_entries[index].children.empty() || (m_entries[index].hasSubmenu && m_loadSubmenu));
}

void ContextMenuPopup::openSubmenu(std::size_t index, bool fromKeyboard) {
  if (m_menu == nullptr || m_surface == nullptr || m_closing || m_dismissRequested ||
      rootMenu()->m_dismissRequested || !canOpenSubmenu(index) || m_childIndex == index) {
    return;
  }
  m_submenuTimer.stop();
  closeSubmenu();
  m_childIndex = index;
  if (!m_loadSubmenu) {
    showSubmenu(index, fromKeyboard, m_entries[index].children);
    return;
  }
  const auto ticket = m_childRequest.begin();
  const std::weak_ptr<bool> alive = m_alive;
  m_loadSubmenu(m_entries[index].id, [this, alive, ticket, fromKeyboard](std::vector<ContextMenuControlEntry> rows) {
    const auto token = alive.lock();
    if (token == nullptr || !*token || !m_childRequest.current(ticket)) {
      return;
    }
    if (m_dismissRequested || rootMenu()->m_dismissRequested) {
      return;
    }
    if (rows.empty() || m_closing) {
      closeSubmenu();
      return;
    }
    showSubmenu(m_childIndex, fromKeyboard, rows);
  });
}

PopupAnchorRect ContextMenuPopup::submenuAnchor(std::size_t index) const {
  const float offset = m_scrollView != nullptr ? m_scrollView->scrollOffset() : 0.0F;
  const float top = m_contentY + m_menu->rowTop(index) - offset;
  const float bottom = m_contentY + m_menu->rowBottom(index) - offset;
  return {
      .x = static_cast<std::int32_t>(m_contentX),
      .y = static_cast<std::int32_t>(top),
      .width = static_cast<std::int32_t>(m_contentWidth),
      .height = std::max(1, static_cast<std::int32_t>(bottom - top)),
  };
}

void ContextMenuPopup::showSubmenu(
    std::size_t index, bool fromKeyboard, const std::vector<ContextMenuControlEntry>& children
) {
  m_child = std::make_unique<ContextMenuPopup>(m_display, m_renderContext);
  m_child->m_parentMenu = this;
  m_child->setShadowConfig(m_shadowConfig);
  m_child->setSubmenuLoader(m_loadSubmenu, m_submenuClosed);
  const std::weak_ptr<bool> alive = m_alive;
  // A submenu closed on its own (Left, dismiss) lets the same row open it again on the next hover.
  m_child->setOnDismissed([this, alive] {
    const auto token = alive.lock();
    if (token != nullptr && *token) {
      m_hoveredRow = ContextMenuControl::kNoHighlight;
      closeSubmenu();
    }
  });
  const auto first = std::ranges::find_if(children, [](const ContextMenuControlEntry& e) { return !e.separator && e.enabled; });
  m_child->open({
      .entries = children,
      .contentScale = m_contentScale,
      .initialHighlight = fromKeyboard && first != children.end() ? static_cast<std::size_t>(first - children.begin())
                                                                   : static_cast<std::size_t>(-1),
      .anchor = submenuAnchor(index),
      .parent = {.surface = m_surface.get(), .output = m_output},
      // The submenu's first row lines up with this row: its top edge sits one menu padding above the row.
      .placement = ContextMenuPopupPlacement{
          .anchor = PopupAnchor::TopRight,
          .gravity = PopupGravity::BottomRight,
          .offsetX = 0,
          .offsetY = -static_cast<std::int32_t>(Style::spaceXs * m_contentScale),
          .chromeAttachment = {.horizontal = popup_chrome::HorizontalAttachment::Left,
                               .vertical = popup_chrome::VerticalAttachment::Top},
      },
  });
}

void ContextMenuPopup::closeSubmenu(Exit exit) {
  m_childRequest.cancel();
  const auto previous = std::exchange(m_childIndex, static_cast<std::size_t>(-1));
  if (m_child != nullptr && m_child->isOpen()) {
    m_child->closeMenu(exit);
  }
  if (m_submenuClosed && previous < m_entries.size()) {
    m_submenuClosed(m_entries[previous].id);
  }
}

void ContextMenuPopup::trackSubmenuHover(float x, float y) {
  if (m_menu == nullptr || m_closing || m_dismissRequested) {
    return;
  }
  const float offset = m_scrollView != nullptr ? m_scrollView->scrollOffset() : 0.0F;
  const std::size_t row = m_menu->rowAt(y - m_contentY + offset);
  if (row == ContextMenuControl::kNoHighlight) {
    return; // between rows: the last one stays current
  }
  const auto rest = std::chrono::milliseconds(Tokens::componentMenuSubmenuDelayMs);
  if (row != m_childIndex && headsForSubmenu(x, y)) {
    // The rows on the way stay quiet; a rest on one of them takes it after all.
    m_hoveredRow = ContextMenuControl::kNoHighlight;
    m_menu->setHighlightedIndex(m_childIndex);
    m_submenuTimer.start(rest, [this, row] { restOnRow(row); });
    return;
  }
  m_aim = AimTip{x, y};
  if (row == m_hoveredRow) {
    return;
  }
  m_hoveredRow = row;
  m_submenuTimer.stop();
  if (row == m_childIndex) {
    return;
  }
  m_menu->setHighlightedIndex(row);
  if (canOpenSubmenu(row)) {
    m_submenuTimer.start(rest, [this, row] { restOnRow(row); });
  }
  closeSubmenu();
}

void ContextMenuPopup::restOnRow(std::size_t index) {
  if (m_menu == nullptr || m_closing || m_dismissRequested) {
    return;
  }
  m_hoveredRow = index;
  m_menu->setHighlightedIndex(index);
  if (canOpenSubmenu(index)) {
    openSubmenu(index);
  } else {
    closeSubmenu();
  }
}

bool ContextMenuPopup::headsForSubmenu(float x, float y) const {
  if (!m_aim.has_value() || m_child == nullptr || !m_child->isOpen()) {
    return false;
  }
  // The card of the submenu in this menu's surface, and its edge toward this menu.
  const float left = static_cast<float>(m_child->m_surface->configuredX()) + m_child->m_contentX;
  const float top = static_cast<float>(m_child->m_surface->configuredY()) + m_child->m_contentY;
  const float bottom = top + m_child->m_chrome.contentHeight;
  const bool right = left + m_child->m_contentWidth * 0.5F > m_contentX + m_contentWidth * 0.5F;
  const float edge = right ? left : left + m_child->m_contentWidth;
  const float direction = right ? 1.0F : -1.0F;
  const float reach = (edge - m_aim->x) * direction;
  const float done = (x - m_aim->x) * direction;
  if (reach <= 0.0F || done <= 0.0F) {
    return false;
  }
  const float t = std::min(done / reach, 1.0F);
  const float slack = Tokens::motionSlop * m_contentScale;
  return y >= m_aim->y + (top - m_aim->y) * t - slack && y <= m_aim->y + (bottom - m_aim->y) * t + slack;
}

bool ContextMenuPopup::dispatchKeyboardEvent(const KeyboardEvent& event) {
  ContextMenuPopup* menu = s_openMenus.empty() ? nullptr : s_openMenus.back();
  if (menu == nullptr || !menu->isOpen() || menu->m_closing) {
    return false;
  }
  menu->onKeyboardEvent(event);
  return true;
}

Surface* ContextMenuPopup::surface() const noexcept { return m_surface.get(); }

bool ContextMenuPopup::ownsSurface(const Surface* surface) const noexcept {
  return surface != nullptr && isOpen() &&
         (surface == m_surface.get() || (m_child != nullptr && m_child->ownsSurface(surface)));
}

std::uint32_t ContextMenuPopup::width() const noexcept { return m_surface != nullptr ? m_surface->width() : 0; }

std::uint32_t ContextMenuPopup::height() const noexcept { return m_surface != nullptr ? m_surface->height() : 0; }
