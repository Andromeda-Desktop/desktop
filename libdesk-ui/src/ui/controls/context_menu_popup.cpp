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
#include "platform/display.h"
#include "platform/input_events.h"

#include <algorithm>
#include <chrono>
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

  // maxVisible caps the popup viewport; all entries remain reachable via scroll.
  const std::size_t maxVisible =
      request.maxVisible > 0 ? request.maxVisible : std::max<std::size_t>(1, request.entries.size());
  const float contentScale = std::max(0.1F, request.contentScale);
  const float menuHeight = ContextMenuControl::preferredHeight(request.entries, maxVisible, contentScale);
  float menuWidth = request.menuWidth;
  if (menuWidth <= 0.0F) {
    // Text measures at the scale it draws at: the parent's. An app window does not know its output, so the
    // output's scale is only the fallback.
    float measureScale = 1.0F;
    if (request.parent.surface != nullptr) {
      measureScale = request.parent.surface->effectiveBufferScale();
    } else if (const auto out = m_display.outputInfo(request.parent.output); out.has_value()) {
      measureScale = out->scale;
    }
    ScaledRenderer measureRenderer(m_renderContext, measureScale);
    menuWidth = ContextMenuControl::preferredWidth(measureRenderer, request.entries, contentScale);
    // Rulebook 9.9: a menu is 160 to 320 wide, from its longest item; longer labels ellipsize.
    const float maxWidth =
        request.maxMenuWidth > 0.0F ? request.maxMenuWidth : Tokens::componentMenuMaxWidth * contentScale;
    const float minWidth =
        request.minMenuWidth > 0.0F ? request.minMenuWidth : Tokens::componentMenuMinWidth * contentScale;
    menuWidth = std::max(std::min(menuWidth, maxWidth), minWidth);
  }
  const auto chrome =
      popup_chrome::computeGeometry(menuWidth, menuHeight, m_shadowConfig, Style::popupShadowsEnabled());
  m_place = {.parent = m_parentMenu != nullptr ? m_parentMenu->m_place.parent : request.parent};
  m_chrome = chrome;
  m_contentScale = contentScale;
  m_contentX = chrome.contentX();
  m_contentY = chrome.contentY();
  m_contentWidth = chrome.contentWidth;
  m_contentHeight = chrome.contentHeight;
  m_output = request.parent.output;
  m_shellLayer = m_parentMenu != nullptr ? m_parentMenu->m_shellLayer
                                         : request.parent.surface == nullptr || request.parent.surface->isShellLayer();
  m_tone = m_shellLayer ? glassTone(glass::Kind::Shape) : PaletteTone::Scheme;
  m_scrollState = {};
  m_scrollView = nullptr;
  m_menu = nullptr;
  m_highlightedIndex = request.initialHighlight;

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

  PopupSurfaceConfig popupCfg{
      .anchorX = request.anchor.x,
      .anchorY = request.anchor.y,
      .anchorWidth = std::max(1, request.anchor.width),
      .anchorHeight = std::max(1, request.anchor.height),
      .width = chrome.surfaceWidth,
      .height = chrome.surfaceHeight,
      .anchor = resolvedPlacement.anchor,
      .gravity = resolvedPlacement.gravity,
      .constraintAdjustment = resolvedPlacement.constraintAdjustment,
      .offsetX = resolvedPlacement.offsetX,
      .offsetY = resolvedPlacement.offsetY,
      .serial = request.inputSerial.value_or(m_display.lastInputSerial()),
      .grab = true,
  };
  popup_chrome::applyToConfig(popupCfg, chrome, resolvedPlacement.chromeAttachment);

  m_surface = m_display.createPopup();
  m_surface->setRenderContext(&m_renderContext);
  m_surface->setAnimationManager(&m_animations);
  if (request.onFirstPresent) {
    m_surface->callOnNextPresent(std::move(request.onFirstPresent));
  }

  // The anchor corner of the card: Grow starts there and Return goes back to it.
  const auto& attach = resolvedPlacement.chromeAttachment;
  m_originX = chrome.contentX()
      + (attach.horizontal == popup_chrome::HorizontalAttachment::Left    ? 0.0F
             : attach.horizontal == popup_chrome::HorizontalAttachment::Right ? chrome.contentWidth
                                                                              : chrome.contentWidth * 0.5F);
  m_originY = chrome.contentY()
      + (attach.vertical == popup_chrome::VerticalAttachment::Top      ? 0.0F
             : attach.vertical == popup_chrome::VerticalAttachment::Bottom ? chrome.contentHeight
                                                                           : chrome.contentHeight * 0.5F);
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
        [this] {
          m_scaleAnim = 0;
          // The rows moved under a still pointer while the menu grew.
          if (m_pointerInside && !m_holding) {
            m_inputDispatcher.syncPointerHover();
            followHover();
          }
        }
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
  m_surface->setPrepareFrameCallback([self, chrome, contentScale](bool /*needsUpdate*/, bool needsLayout) {
    if (self->m_surface == nullptr) {
      return;
    }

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

  const bool initialized = m_surface->initialize(request.parent, popupCfg);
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

  popup_chrome::setContentInputRegion(*m_surface, chrome);
  m_pointerParentSurface =
      request.pointerParentSurface != nullptr ? request.pointerParentSurface : request.parent.surface;
  s_openMenus.push_back(this);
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
    menu->m_hoverRest.stop();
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
      m_holding = false;
      m_hoverRest.stop();
      if (m_child != nullptr && m_child->isOpen() && m_menu != nullptr && m_menu->highlightedIndex() != m_childIndex) {
        m_menu->setHighlightedIndex(m_childIndex);
        requestVisualUpdate();
      }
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
      if (onPopup && !captured && holdForSubmenu({localX, localY})) {
        return true;
      }
      m_inputDispatcher.pointerMotion(localX, localY, 0);
      if (onPopup) {
        followHover();
      }
      return true;
    }
    break;
  case PointerEvent::Type::Button:
    if (mapped || m_pointerInside) {
      if (onPopup) {
        m_pointerInside = true;
      }
      releaseHold();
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
      closeSubmenu();
    }
  } else if (KeybindMatcher::matches(KeybindAction::Up, sym, modifiers)) {
    if (m_menu->moveHighlight(-1)) {
      m_highlightedIndex = m_menu->highlightedIndex();
      ensureHighlightedVisible();
      requestVisualUpdate();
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
  closeSubmenu();
  m_childIndex = index;
  if (!m_loadSubmenu) {
    showSubmenu(index, fromKeyboard, m_entries[index].children);
    return;
  }
  const auto ticket = m_childRequest.begin();
  const std::weak_ptr<bool> alive = m_alive;
  m_loadSubmenu(m_entries[index].id, [this, alive, ticket, index, fromKeyboard](std::vector<ContextMenuControlEntry> rows) {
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
    showSubmenu(index, fromKeyboard, rows);
  });
}

bool ContextMenuPopup::holdForSubmenu(menu_aim::Point p) {
  if (m_menu == nullptr || m_child == nullptr || !m_child->isOpen()) {
    return false;
  }
  const float left = static_cast<float>(m_child->m_surface->configuredX()) + m_child->m_contentX;
  const float top = static_cast<float>(m_child->m_surface->configuredY()) + m_child->m_contentY;
  const menu_aim::Target target{
      .left = left, .top = top, .right = left + m_child->m_contentWidth, .bottom = top + m_child->m_contentHeight
  };
  const float nearest = menu_aim::distance(p, target);
  const float rowY = p.y - m_contentY + (m_scrollView != nullptr ? m_scrollView->scrollOffset() : 0.0F);
  if (rowY >= m_menu->rowTop(m_childIndex) && rowY < m_menu->rowBottom(m_childIndex)) {
    m_holding = false;
    m_aimFrom = p;
    m_aimNearest = nearest;
    return false;
  }
  if (!menu_aim::towards(m_aimFrom, p, target, Tokens::componentMenuItemInset * m_contentScale)) {
    m_holding = false;
    return false;
  }
  const bool closer = nearest < m_aimNearest;
  m_aimNearest = std::min(m_aimNearest, nearest);
  if (!closer && !m_holding) {
    return false;
  }
  m_held = p;
  m_holding = true;
  if (closer) {
    m_hoverRestIndex = static_cast<std::size_t>(-1);
    m_hoverRest.start(std::chrono::milliseconds(Tokens::componentMenuSubmenuDelayMs), [this] {
      releaseHold();
      settleHover();
    });
  }
  return true;
}

void ContextMenuPopup::releaseHold() {
  if (std::exchange(m_holding, false)) {
    m_inputDispatcher.pointerMotion(m_held.x, m_held.y, 0);
  }
}

void ContextMenuPopup::followHover() {
  if (m_menu == nullptr) {
    return;
  }
  const std::size_t index = m_menu->highlightedIndex();
  if (index == m_childIndex) {
    m_hoverRest.stop();
    return;
  }
  if (m_hoverRest.active() && m_hoverRestIndex == index) {
    return;
  }
  m_hoverRestIndex = index;
  m_hoverRest.start(std::chrono::milliseconds(Tokens::componentMenuSubmenuDelayMs), [this] { settleHover(); });
}

void ContextMenuPopup::settleHover() {
  if (!isOpen() || m_menu == nullptr || m_closing || m_dismissRequested || m_menu->highlightedIndex() == m_childIndex) {
    return;
  }
  const std::size_t index = m_menu->highlightedIndex();
  if (canOpenSubmenu(index)) {
    openSubmenu(index);
  } else {
    closeSubmenu();
  }
}

void ContextMenuPopup::showSubmenu(
    std::size_t index, bool fromKeyboard, const std::vector<ContextMenuControlEntry>& children
) {
  const float offset = m_scrollView != nullptr ? m_scrollView->scrollOffset() : 0.0F;
  const float top = m_contentY + m_menu->rowTop(index) - offset;
  const float bottom = m_contentY + m_menu->rowBottom(index) - offset;
  m_child = std::make_unique<ContextMenuPopup>(m_display, m_renderContext);
  m_child->m_parentMenu = this;
  m_child->setShadowConfig(m_shadowConfig);
  m_child->setSubmenuLoader(m_loadSubmenu, m_submenuClosed);
  const std::weak_ptr<bool> alive = m_alive;
  // A submenu closed on its own (Left, dismiss) lets the same row open it again on the next hover.
  m_child->setOnDismissed([this, alive] {
    const auto token = alive.lock();
    if (token != nullptr && *token) {
      closeSubmenu();
    }
  });
  // A submenu goes on in its parent's direction, so a chain never folds back over the menus it came from.
  const bool leftward =
      m_parentMenu != nullptr && static_cast<float>(m_surface->configuredX()) < m_parentMenu->m_contentX;
  const auto first = std::ranges::find_if(children, [](const ContextMenuControlEntry& e) { return !e.separator && e.enabled; });
  m_child->open({
      .entries = children,
      .contentScale = m_contentScale,
      .initialHighlight = fromKeyboard && first != children.end() ? static_cast<std::size_t>(first - children.begin())
                                                                   : static_cast<std::size_t>(-1),
      .anchor = {
          .x = static_cast<std::int32_t>(m_contentX),
          .y = static_cast<std::int32_t>(top),
          .width = static_cast<std::int32_t>(m_contentWidth),
          .height = std::max(1, static_cast<std::int32_t>(bottom - top)),
      },
      .parent = {.surface = m_surface.get(), .output = m_output},
      // The submenu's first row lines up with this row: its top edge sits one menu padding above the row. Short of
      // room it slides up and never flips above the row, so a level move from the row always lands on the submenu.
      .placement = ContextMenuPopupPlacement{
          .anchor = leftward ? PopupAnchor::TopLeft : PopupAnchor::TopRight,
          .gravity = leftward ? PopupGravity::BottomLeft : PopupGravity::BottomRight,
          .offsetX = 0,
          .offsetY = -static_cast<std::int32_t>(Style::spaceXs * m_contentScale),
          .chromeAttachment = {.horizontal = leftward ? popup_chrome::HorizontalAttachment::Right
                                                      : popup_chrome::HorizontalAttachment::Left,
                               .vertical = popup_chrome::VerticalAttachment::Top},
          .constraintAdjustment = PopupConstraint::SlideX | PopupConstraint::SlideY | PopupConstraint::FlipX,
      },
  });
}

void ContextMenuPopup::closeSubmenu(Exit exit) {
  m_hoverRest.stop();
  m_holding = false;
  m_childRequest.cancel();
  const auto previous = std::exchange(m_childIndex, static_cast<std::size_t>(-1));
  if (m_child != nullptr && m_child->isOpen()) {
    m_child->closeMenu(exit);
  }
  if (m_submenuClosed && previous < m_entries.size()) {
    m_submenuClosed(m_entries[previous].id);
  }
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
