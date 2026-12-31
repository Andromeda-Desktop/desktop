#include "core/input/cursor_shape.h"
#include "shell/tooltip/taskbar_preview.h"

#include "compositors/compositor_platform.h"
#include "compositors/shell_wayland_connection.h"
#include "compositors/toplevel_thumbnail_capture.h"
#include "config/config_service.h"
#include "config/shadow_settings.h"
#include "core/deferred_call.h"
#include "core/ui_phase.h"
#include "i18n/i18n.h"
#include "render/animation/motion_service.h"
#include "render/core/texture_manager.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/context_menu_popup.h"
#include "ui/controls/image.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/bounded_cache.h"
#include "wayland/drag_and_drop.h"
#include "wayland/glass_surface.h"
#include "wayland/popup_surface.h"
#include "xdg-shell-client-protocol.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>

namespace {
  // Board desktop-layouts.html section 2 (radius set B): popover p 8; cards 200 wide with p 4 (the lens, r 8), 8 apart,
  // a 24 header 8 above a 124 high snapshot at r 4.
  constexpr int kPad = 8;
  constexpr int kGap = 8;
  constexpr int kCardPad = 4;
  constexpr int kHeader = 24;
  constexpr int kHeaderGap = 8;
  // 3 or more windows shrink the cards to 160 (board 2 refined).
  constexpr int kThumbW = 192;
  constexpr int kThumbH = 124;
  constexpr int kSmallThumbW = 152;
  constexpr int kSmallThumbH = 96;
  constexpr int kIcon = 16;
  constexpr int kThumbRound = 4;
  constexpr int kLensRound = 8;
  constexpr int kMaxCards = 6;
  // Group card: members 2 apart inside a 2 px inset, tiles r 2, member icons 4 apart; a separator 4 from each side.
  constexpr int kGroupInset = 2;
  constexpr int kTileRound = 2;
  constexpr int kGroupIconGap = 4;
  constexpr int kSepMargin = 4;
  constexpr int kSepExtra = 2 * kSepMargin + 1 + kGap;
  constexpr auto kRefresh = std::chrono::milliseconds(1000);
  // Longest a switch keeps the previous button's cards while the new snapshots arrive.
  constexpr auto kSwapWait = std::chrono::milliseconds(120);
  // How long the pointer rests on a card before its windows peek, so a sweep across the cards shows none of them.
  constexpr auto kPeekDelay = std::chrono::milliseconds(300);

  struct SnapshotKey {
    std::string window; // toplevel identifier
    int width = 0;      // buffer pixels
    int height = 0;
    bool operator==(const SnapshotKey&) const = default;
  };
  struct SnapshotKeyHash {
    std::size_t operator()(const SnapshotKey& key) const noexcept {
      return std::hash<std::string>{}(key.window) * 31U ^ static_cast<std::size_t>(key.width) * 31U
          ^ static_cast<std::size_t>(key.height);
    }
  };
  struct CachedSnapshot {
    ext_foreign_toplevel_handle_v1* handle = nullptr;
    std::shared_ptr<const ScreencopyImage> image;
  };

  SnapshotKey snapshotKey(const std::string& window, bool small, float scale) {
    return {
        .window = window,
        .width = static_cast<int>(std::lround((small ? kSmallThumbW : kThumbW) * scale)),
        .height = static_cast<int>(std::lround((small ? kSmallThumbH : kThumbH) * scale)),
    };
  }

  // The last snapshot of each window, one for all previews, so a revisited button shows its windows at once.
  BoundedCache<SnapshotKey, CachedSnapshot, SnapshotKeyHash>& snapshotCache() {
    static BoundedCache<SnapshotKey, CachedSnapshot, SnapshotKeyHash> cache{
        "taskbar.previews", {.bytes = 16U * 1024U * 1024U},
        [](const CachedSnapshot& snapshot) { return snapshot.image->rgba.size(); }
    };
    return cache;
  }
} // namespace

TaskbarPreview::TaskbarPreview(CompositorPlatform& platform, ConfigService& config, RenderContext& renderContext)
    : m_platform(platform), m_config(config), m_renderContext(renderContext),
      m_capture(std::make_unique<ToplevelThumbnailCapture>(platform.wayland())),
      m_unusedCacheConn(m_renderContext.unusedCacheRelease().connect([] { snapshotCache().clear(); })),
      m_idleCacheConn(m_renderContext.idleCacheExpiry().connect([](std::chrono::steady_clock::time_point cutoff) {
        snapshotCache().evictUnusedBefore(cutoff, 0);
      })) {}

TaskbarPreview::~TaskbarPreview() {
  *m_alive = false;
  closeNow();
}

void TaskbarPreview::defer(std::function<void()> fn) {
  DeferredCall::callLater([alive = std::weak_ptr<bool>(m_alive), fn = std::move(fn)] {
    if (const auto token = alive.lock(); token != nullptr && *token) {
      fn();
    }
  });
}

int TaskbarPreview::cardW() const { return m_thumbW + 2 * kCardPad; }

int TaskbarPreview::cardH() const { return kCardPad + kHeader + kHeaderGap + m_thumbH + kCardPad; }

float TaskbarPreview::slotX(std::size_t slot) const {
  const float s = m_request.contentScale;
  const float extra = hasGroup() && slot >= 1 ? kSepExtra * s : 0.0F;
  return std::round(m_chrome.contentX() + kPad * s + static_cast<float>(slot) * (cardW() + kGap) * s + extra);
}

const ToplevelInfo& TaskbarPreview::slotWindow(std::size_t slot) const {
  if (!hasGroup()) {
    return m_cards[slot].window;
  }
  if (slot > 0) {
    return m_cards[m_group.size() + slot - 1].window;
  }
  // Focus lands on this app's member; the others come up with it (compositor View::raiseToTop).
  const auto own = std::ranges::find_if(m_group, [&](const GroupMember& member) {
    return !m_request.windows.empty() && member.window.appId == m_request.windows.front().appId;
  });
  return own != m_group.end() ? own->window : m_group.front().window;
}

void TaskbarPreview::activateSlot(std::size_t slot) {
  if (slot < m_shown.size()) {
    m_platform.activateToplevelInfo(m_shown[slot]);
  }
  defer([this] { close(); });
}

void TaskbarPreview::open(Request request) {
  if (request.parent == nullptr || request.windows.empty()) {
    closeNow();
    return;
  }
  // Another bar or output: a new surface. The same bar: the shown (or closing) surface moves.
  const bool reuse = m_surface != nullptr && request.parent == m_request.parent && request.output == m_request.output;
  if (!reuse) {
    closeNow();
  }
  // A peek in place stays: the same popover reopens when a peeked window only changed its title.
  std::vector<Card> previous = std::move(m_cards);
  m_request = std::move(request);
  m_cards.clear();
  m_group.clear();
  for (auto& member : m_platform.snapGroupFor(m_request.windows)) {
    auto [icon, name] = m_request.describeApp ? m_request.describeApp(member.window.appId)
                                              : std::pair<ResolvedIcon, std::string>{{}, member.window.appId};
    m_group.push_back({.window = std::move(member.window), .zone = member.zone, .icon = std::move(icon), .name = std::move(name)});
  }
  for (const GroupMember& member : m_group) {
    m_cards.push_back({.window = member.window});
  }
  for (const ToplevelInfo& window : m_request.windows) {
    if (m_cards.size() == m_group.size() + kMaxCards) {
      break;
    }
    m_cards.push_back({.window = window});
  }
  m_hasHover = false;
  m_lens.hide();
  const PopupSurfaceConfig config = surfaceConfig();
  snapshotCache().eraseIf([this](const SnapshotKey&, const CachedSnapshot& cached) {
    return !handleLive(cached.handle);
  });
  const bool small = m_thumbW == kSmallThumbW;
  for (Card& card : m_cards) {
    const auto kept = std::ranges::find_if(previous, [&](const Card& old) {
      return old.window.extHandle != nullptr && old.window.extHandle == card.window.extHandle;
    });
    if (kept != previous.end()) {
      card.snapshot = kept->snapshot;
      continue;
    }
    // The other card size at this scale serves too: the window had it the last time.
    for (const bool smallCard : {small, !small}) {
      const CachedSnapshot* cached =
          snapshotCache().find(snapshotKey(card.window.identifier, smallCard, m_request.contentScale));
      if (cached != nullptr && cached->handle == card.window.extHandle) {
        card.snapshot = cached->image;
        break;
      }
    }
  }
  if (reuse) {
    m_swapPending = true;
    m_swapTimer.start(kSwapWait, [this] { finishSwap(); });
  } else {
    // Set the initial transform before configure can build the scene.
    m_scale = 0.92F;
    m_opacity = 0.0F;
    m_surface = std::make_unique<PopupSurface>(m_platform.wayland());
    m_surface->setOwner();
    m_surface->setRenderContext(&m_renderContext);
    m_surface->setAnimationManager(&m_animations);
    m_surface->setConfigureCallback([this](std::uint32_t, std::uint32_t) { m_surface->requestLayout(); });
    m_surface->setPrepareFrameCallback([this](bool, bool needsLayout) {
      if (m_surface == nullptr || m_surface->width() == 0 || m_surface->height() == 0) {
        return;
      }
      m_renderContext.makeCurrent(m_surface->renderTarget());
      // A rebuild replaces the card areas and cancels a press on them, so it waits for the release.
      if (canBuild() && (m_sceneRoot == nullptr || ((needsLayout || m_dirty) && !m_buttonHeld))) {
        build();
      }
    });
    m_surface->setDismissedCallback([this] {
      defer([this] {
        closeNow();
        if (m_onClosed) {
          m_onClosed();
        }
      });
    });
    // It waits for the compositor, and what comes in meanwhile can take the bar away and this preview with it.
    const auto alive = m_alive;
    const bool shown = m_surface->initialize(m_request.parent, m_request.output, config);
    if (!*alive) {
      return;
    }
    if (!shown) {
      m_surface.reset();
      return;
    }
    popup_chrome::setContentInputRegion(*m_surface, m_chrome);
    if (DragAndDrop* dnd = m_platform.wayland().dragAndDrop(); dnd != nullptr) {
      dnd->setTarget(
          m_surface->wlSurface(),
          {
              .motion = [](float, float) -> std::uint32_t { return DropNone; },
              .over = [this](const DragPoint* at) { dragOver(at); },
          }
      );
    }
  }
  m_refresh.stop();
  m_capture->cancelInFlight();
  m_nextCapture = 0;
  // Shown first: captureNext() skips a closing preview, and a reopen during the Return fade is still closing.
  driveShown(true);
  captureNext();
  finishSwapWhenReady();
}

bool TaskbarPreview::canBuild() const { return !m_swapPending && !m_surface->repositionPending(); }

void TaskbarPreview::finishSwapWhenReady() {
  if (m_swapPending && std::ranges::all_of(m_cards, [this](const Card& card) {
        return card.snapshot != nullptr || !capturable(card.window);
      })) {
    finishSwap();
  }
}

void TaskbarPreview::finishSwap() {
  if (!m_swapPending || m_surface == nullptr) {
    return;
  }
  m_swapPending = false;
  m_swapTimer.stop();
  m_surface->retarget(surfaceConfig());
  popup_chrome::setContentInputRegion(*m_surface, m_chrome);
  requestRebuild();
}

PopupSurfaceConfig TaskbarPreview::surfaceConfig() {
  const auto n = static_cast<int>(slotCount());
  const bool small = n >= 3;
  m_thumbW = small ? kSmallThumbW : kThumbW;
  m_thumbH = small ? kSmallThumbH : kThumbH;
  const float s = m_request.contentScale;
  const int sep = hasGroup() && n > 1 ? kSepExtra : 0;
  const float width = std::round(static_cast<float>(2 * kPad + n * cardW() + (n - 1) * kGap + sep) * s);
  const float height = std::round(static_cast<float>(2 * kPad + cardH()) * s);
  m_chrome = popup_chrome::computeGeometry(width, height, shadowSettings(m_config.config()), Style::popupShadowsEnabled());

  const auto place = ContextMenuPopup::edgePlacement(
      m_request.barPosition, static_cast<std::int32_t>(std::lround(Tokens::spaceChromeGap * s))
  );
  PopupSurfaceConfig config{
      .anchorX = m_request.anchor.x,
      .anchorY = m_request.anchor.y,
      .anchorWidth = std::max(1, m_request.anchor.width),
      .anchorHeight = std::max(1, m_request.anchor.height),
      .width = m_chrome.surfaceWidth,
      .height = m_chrome.surfaceHeight,
      .anchor = place.anchor,
      .gravity = place.gravity,
      .constraintAdjustment = place.constraintAdjustment,
      .offsetX = place.offsetX,
      .offsetY = place.offsetY,
      .serial = m_platform.lastInputSerial(),
      .grab = false,
  };
  popup_chrome::applyToConfig(config, m_chrome);
  return config;
}

void TaskbarPreview::releaseInput() {
  if (m_surface == nullptr) {
    return;
  }
  endPeek();
  m_pointerInside = false;
  m_surface->setInputRegion({});
}

void TaskbarPreview::close() {
  if (m_surface == nullptr || m_closing) {
    return;
  }
  m_closing = true;
  m_swapPending = false;
  m_swapTimer.stop();
  m_dragHold.end();
  m_dragInside = false;
  endPeek();
  m_refresh.stop();
  m_capture->cancelInFlight();
  m_pointerInside = false;
  m_request.key.clear();
  // During the return fade this surface is visual only, also when a popup is on top of it.
  m_surface->setInputRegion({});
  driveShown(false);
  if (m_onClosed) {
    m_onClosed();
  }
}

void TaskbarPreview::dropClosedWindows() {
  if (!isOpen()) {
    return;
  }
  Request rest = m_request;
  if (std::erase_if(rest.windows, [this](const ToplevelInfo& window) {
        return window.extHandle != nullptr && !handleLive(window.extHandle);
      }) == 0) {
    return;
  }
  if (rest.windows.empty()) {
    close();
    return;
  }
  open(std::move(rest));
}

void TaskbarPreview::closeNow() {
  m_animations.cancelAll();
  m_scaleAnim = m_opacityAnim = 0;
  m_closing = false;
  m_swapPending = false;
  m_swapTimer.stop();
  m_dragHold.end();
  m_dragInside = false;
  endPeek();
  m_refresh.stop();
  m_capture->cancelInFlight();
  m_input.setSceneRoot(nullptr);
  m_lens = LensTrack{};
  m_closeButtons.clear();
  m_cardGlass.reset();
  m_buttonHeld = false;
  // The scene first: its images unload textures through the surface's renderer.
  m_sceneRoot.reset();
  if (DragAndDrop* dnd = m_surface != nullptr ? m_platform.wayland().dragAndDrop() : nullptr; dnd != nullptr) {
    dnd->clearTarget(m_surface->wlSurface());
  }
  m_surface.reset();
  m_cards.clear();
  m_group.clear();
  m_pointerInside = false;
  m_hasHover = false;
  m_request.key.clear();
}

// Grow: scale 0.92 -> 1 on open, opacity on fade. Return: scale -> 0.96 on close, opacity on fade_out. Reduced motion
// keeps the scale at 1 (spatial springs jump) and only fades.
void TaskbarPreview::driveShown(bool shown) {
  m_closing = !shown;
  m_scaleAnim = m_animations.drive(
      m_scaleAnim, m_scale, shown ? 1.0F : 0.96F, Style::spring(shown ? Tokens::springOpen : Tokens::springClose),
      [this](float v) {
        m_scale = v;
        applyTransform();
      },
      [this] { m_scaleAnim = 0; }, nullptr, 0.0F, Unit::Scale, true
  );
  m_opacityAnim = m_animations.drive(
      m_opacityAnim, m_opacity, shown ? 1.0F : 0.0F, Style::spring(shown ? Tokens::springFade : Tokens::springFadeOut),
      [this](float v) {
        m_opacity = v;
        applyTransform();
      },
      [this] {
        m_opacityAnim = 0;
        // Never from inside the surface's own frame tick.
        if (m_closing) {
          defer([this] {
            if (m_closing) {
              closeNow();
            }
          });
        }
      }
  );
  applyTransform();
}

void TaskbarPreview::applyTransform() {
  if (m_sceneRoot != nullptr) {
    m_sceneRoot->setScale(m_scale);
    m_sceneRoot->setOpacity(m_opacity);
  }
  if (m_surface != nullptr) {
    m_cardGlass.apply(m_scale, m_opacity);
    m_surface->requestRedraw();
  }
}

void TaskbarPreview::moveLens(std::size_t slot) {
  const float s = m_request.contentScale;
  const float left = slotX(slot);
  m_lens.moveTo(
      left, left + cardW() * s, m_chrome.contentY() + kPad * s, cardH() * s,
      Style::scaledRadius(static_cast<float>(kLensRound), s), true
  );
}

// The lens and the close button of the hovered card change in place: a rebuild would upload every snapshot again.
void TaskbarPreview::applyHover() {
  if (!m_hasHover) {
    m_lens.fadeOut();
  }
  for (const auto& [slot, button] : m_closeButtons) {
    const bool shown = m_hasHover && m_hovered == slot;
    button->setOpacity(shown ? 1.0F : 0.0F);
    button->setHitTestVisible(shown);
  }
  if (m_surface != nullptr) {
    m_surface->requestRedraw();
  }
}

bool TaskbarPreview::handleLive(const ext_foreign_toplevel_handle_v1* handle) const {
  bool live = false;
  m_platform.wayland().visitExtToplevelHandles([&](ext_foreign_toplevel_handle_v1* h) { live |= h == handle; });
  return handle != nullptr && live;
}

// A minimized window has no fresh frame; its card keeps the icon.
bool TaskbarPreview::capturable(const ToplevelInfo& window) const {
  return handleLive(window.extHandle) && !(window.minimizeState.has_value() && window.minimizeState->minimized);
}

void TaskbarPreview::schedulePeek(std::size_t slot) {
  if (m_peeking) {
    peek(slot);
    return;
  }
  m_peekTimer.start(kPeekDelay, [this, slot] {
    if (isOpen() && m_pointerInside && m_hasHover && m_hovered == slot) {
      peek(slot);
    }
  });
}

void TaskbarPreview::peek(std::size_t slot) {
  m_peekTimer.stop();
  // The group card shows every member; any other card its own window.
  std::vector<const ToplevelInfo*> windows;
  if (hasGroup() && slot == 0) {
    for (const GroupMember& member : m_group) {
      windows.push_back(&member.window);
    }
  } else if (const std::size_t index = m_group.size() + slot - (hasGroup() ? 1 : 0); index < m_cards.size()) {
    windows.push_back(&m_cards[index].window);
  }
  ShellWaylandConnection& wayland = m_platform.wayland();
  // A peek in place ends first, so only this card's windows stay.
  wayland.endPeek();
  for (const ToplevelInfo* window : windows) {
    // Only an exact compositor window id names one window; an app id and title may name several.
    if (window->exactIdentity && !window->identifier.empty()) {
      m_peeking = wayland.peekWindow(window->identifier) || m_peeking;
    }
  }
}

void TaskbarPreview::endPeek() {
  m_peekTimer.stop();
  if (std::exchange(m_peeking, false)) {
    m_platform.wayland().endPeek();
  }
}

void TaskbarPreview::captureNext() {
  if (!isOpen() || m_capture->busy()) {
    return;
  }
  while (m_nextCapture < m_cards.size()) {
    const ToplevelInfo& window = m_cards[m_nextCapture].window;
    const std::size_t index = m_nextCapture++;
    if (!capturable(window)) {
      continue;
    }
    const bool small = m_thumbW == kSmallThumbW;
    const float s = m_request.contentScale;
    const SnapshotKey key = snapshotKey(window.identifier, small, s);
    m_capture->capture(
        window.extHandle, key.width, key.height,
        [this, index, key, other = snapshotKey(window.identifier, !small, s)](
            std::optional<ScreencopyImage> image, const std::string& error
        ) {
          if (isOpen() && error.empty() && image.has_value() && index < m_cards.size()) {
            Card& card = m_cards[index];
            card.snapshot = std::make_shared<ScreencopyImage>(std::move(*image));
            // One picture per window and scale: the older one of the other size goes.
            snapshotCache().erase(other);
            snapshotCache().put(key, {.handle = card.window.extHandle, .image = card.snapshot});
            requestRebuild();
            finishSwapWhenReady();
          }
          captureNext();
        }
    );
    return;
  }
  // Nothing more will land for a card that failed to capture.
  finishSwap();
  // Every card has a snapshot: refresh them while the popover stays open. A snap group that formed or broke up since
  // the popover opened (it stays open over the same button) rebuilds the cards.
  m_refresh.start(kRefresh, [this] {
    const auto members = m_platform.snapGroupFor(m_request.windows);
    const bool same = members.size() == m_group.size()
        && std::ranges::equal(members, m_group, [](const auto& now, const GroupMember& shown) {
             return now.window.identifier == shown.window.identifier;
           });
    if (!same) {
      Request again = m_request;
      defer([this, again = std::move(again)]() mutable {
        if (isOpen()) {
          open(std::move(again));
        }
      });
      return;
    }
    m_nextCapture = 0;
    captureNext();
  });
}

void TaskbarPreview::requestRebuild() {
  m_dirty = true;
  if (m_surface != nullptr) {
    m_surface->requestLayout();
  }
}

void TaskbarPreview::build() {
  UiPhaseScope layoutPhase(UiPhase::Layout);
  m_dirty = false;
  m_closeButtons.clear();
  Renderer& renderer = m_surface->renderTarget().renderer();
  const float s = m_request.contentScale;
  m_sceneRoot = ui::node({});
  m_glassConn = bindIslandTone(m_sceneRoot);
  m_sceneRoot->setSize(static_cast<float>(m_surface->width()), static_cast<float>(m_surface->height()));
  // Grow and Return pivot on the card edge that faces the bar.
  {
    const std::string& bar = m_request.barPosition;
    const float left = m_chrome.contentX();
    const float top = m_chrome.contentY();
    const float w = m_chrome.contentWidth;
    const float h = m_chrome.contentHeight;
    m_originX = bar == "left" ? left : bar == "right" ? left + w : left + w * 0.5F;
    m_originY = bar == "top" ? top : (bar == "left" || bar == "right") ? top + h * 0.5F : top + h;
    m_sceneRoot->setTransformOrigin(m_originX, m_originY);
  }
  m_sceneRoot->setScale(m_scale);
  m_sceneRoot->setOpacity(m_opacity);
  popup_chrome::addShadow(
      *m_sceneRoot, m_surface.get(), m_chrome, shadowSettings(m_config.config()), Style::scaledMenuRadius(s)
  );
  Box* card = popup_chrome::addCardBackground(*m_sceneRoot, m_chrome, s, true);
  m_cardGlass.build(
      *m_surface, popup_chrome::menuCardShape(m_chrome, s, true), *card, *m_sceneRoot, m_originX, m_originY, m_scale,
      m_opacity
  );

  m_lens.setFlat(colorSpecFromRole(ColorRole::Lens));
  m_lens.attach(*m_sceneRoot, &m_animations, false, s);
  if (m_hasHover) {
    moveLens(m_hovered);
  }
  const float originY = m_chrome.contentY() + kPad * s;
  const float headerY = originY + kCardPad * s;
  const float thumbY = headerY + (kHeader + kHeaderGap) * s;
  const auto addIcon = [&](const ResolvedIcon& resolved, float x) {
    if (resolved.path.empty()) {
      return false;
    }
    auto icon = ui::image({.fit = ImageFit::Contain, .width = kIcon * s, .height = kIcon * s, .participatesInLayout = false});
    if (icon->load(renderer, resolved.path, {.targetSize = static_cast<int>(std::lround(kIcon * s)), .mipmap = true})
        == ImageLoad::Failed) {
      return false;
    }
    icon->setPosition(x, std::round(headerY + (kHeader - kIcon) * 0.5F * s));
    icon->setHitTestVisible(false);
    m_sceneRoot->addChild(std::move(icon));
    return true;
  };
  const auto addTitle = [&](const std::string& text, float x, float maxRight) {
    auto title = ui::label({
        .text = text,
        .fontSize = Style::fontSizeCaption * s,
        .fontWeight = FontWeight::Medium,
        .color = colorSpecFromRole(ColorRole::Label1),
        .maxWidth = std::max(1.0F, maxRight - x),
        .maxLines = 1,
        .ellipsize = TextEllipsize::End,
        .participatesInLayout = false,
    });
    title->measure(renderer);
    title->setPosition(x, std::round(headerY + (kHeader * s - title->height()) * 0.5F));
    m_sceneRoot->addChild(std::move(title));
  };
  // A snapshot covering a box of `w` x `h` under a 0.5 px edge hairline (board .th); Fill 2 until the first capture lands.
  const auto addSnapshot = [&](const Card& card, float x, float y, float w, float h, float radius, bool edged = true) {
    auto thumbBox = ui::box({
        .fill = colorSpecFromRole(ColorRole::Fill2),
        .radius = radius,
        .width = w,
        .height = h,
        .participatesInLayout = false,
    });
    thumbBox->setPosition(x, y);
    // Decoration: a hit on it must fall through to the card's InputArea below.
    thumbBox->setHitTestVisible(false);
    if (card.snapshot != nullptr && card.snapshot->width > 0 && !card.snapshot->rgba.empty()) {
      auto image = ui::image({
          .fit = ImageFit::Cover,
          .radius = radius,
          .width = w,
          .height = h,
          .participatesInLayout = false,
      });
      if (image->setSourceRaw(
              renderer, card.snapshot->rgba.data(), card.snapshot->rgba.size(), card.snapshot->width,
              card.snapshot->height, card.snapshot->width * 4, PixmapFormat::RGBA, true
          )) {
        thumbBox->addChild(std::move(image));
      }
    }
    m_sceneRoot->addChild(std::move(thumbBox));
    if (!edged) {
      return;
    }
    // tokens.css --edge has no palette role: white 75 % light, 12 % dark.
    auto edge = ui::box({
        .border = ColorSpec{.fixed = rgba(1.0F, 1.0F, 1.0F, isLightPalette() ? 0.749F : 0.122F)},
        .borderWidth = 0.5F * s,
        .radius = radius,
        .width = w,
        .height = h,
        .participatesInLayout = false,
    });
    edge->setPosition(x, y);
    edge->setHitTestVisible(false);
    m_sceneRoot->addChild(std::move(edge));
  };
  m_shown.clear();
  const auto addArea = [&](std::size_t slot) {
    m_shown.push_back(slotWindow(slot));
    InputArea* area = nullptr;
    m_sceneRoot->addChild(
        ui::inputArea({.out = &area, .x = slotX(slot), .y = originY, .width = cardW() * s, .height = cardH() * s})
    );
    area->setOnEnter([this, slot](const InputArea::PointerData&) {
      if (!m_hasHover || m_hovered != slot) {
        moveLens(slot);
        m_hasHover = true;
        m_hovered = slot;
        applyHover();
        if (!m_dragInside) {
          schedulePeek(slot);
        }
      }
    });
    area->setOnClick([this, slot](const InputArea::PointerData&) { activateSlot(slot); });
  };

  if (hasGroup()) {
    // Group card: member icons and names over a mini of the real layout, one tile per member at its zone.
    const float x = slotX(0);
    addArea(0);
    float titleX = x + kCardPad * s;
    std::string names;
    for (const GroupMember& member : m_group) {
      if (addIcon(member.icon, titleX)) {
        titleX += (kIcon + kGroupIconGap) * s;
      }
      names += (names.empty() ? "" : " + ") + member.name;
    }
    addTitle(names, titleX + kGroupIconGap * s, x + (cardW() - kCardPad) * s);
    const float boxX = x + kCardPad * s;
    m_sceneRoot->addChild([&] {
      // The default wallpaper's night blue to teal, as the desktop layout gallery draws it (board .glay).
      const Color night = rgbHex(0x0D1630);
      const Color teal = rgbHex(0x14455A);
      auto board = std::make_unique<RectNode>();
      board->setParticipatesInLayout(false);
      board->setPosition(boxX, thumbY);
      board->setHitTestVisible(false);
      board->setFrameSize(m_thumbW * s, m_thumbH * s);
      board->setStyle(RoundedRectStyle{
          .fill = night,
          .border = clearColor(),
          .fillMode = FillMode::LinearGradient,
          .gradientDirection = GradientDirection::Horizontal,
          .gradientStops = {GradientStop{0.0F, night}, GradientStop{0.55F, teal}, GradientStop{1.0F, night}},
          .radius = kThumbRound * s,
          .softness = 1.0F,
          .borderWidth = 0.0F,
      });
      return board;
    }());
    const float innerW = (m_thumbW - 2 * kGroupInset) * s;
    const float innerH = (m_thumbH - 2 * kGroupInset) * s;
    const float half = kGroupInset * 0.5F * s;
    for (std::size_t i = 0; i < m_group.size(); ++i) {
      const auto& zone = m_group[i].zone;
      const float tx = std::round(boxX + kGroupInset * s + zone[0] * innerW + (zone[0] > 0.0F ? half : 0.0F));
      const float ty = std::round(thumbY + kGroupInset * s + zone[1] * innerH + (zone[1] > 0.0F ? half : 0.0F));
      const float right = std::round(boxX + kGroupInset * s + (zone[0] + zone[2]) * innerW - (zone[0] + zone[2] < 1.0F ? half : 0.0F));
      const float bottom = std::round(thumbY + kGroupInset * s + (zone[1] + zone[3]) * innerH - (zone[1] + zone[3] < 1.0F ? half : 0.0F));
      addSnapshot(m_cards[i], tx, ty, std::max(1.0F, right - tx), std::max(1.0F, bottom - ty), kTileRound * s, false);
    }
    if (slotCount() > 1) {
      m_sceneRoot->addChild([&] {
        auto line = ui::box({
            .fill = colorSpecFromRole(ColorRole::Separator),
            .width = std::max(1.0F, std::round(s)),
            .height = cardH() * s,
            .participatesInLayout = false,
        });
        line->setPosition(std::round(x + (cardW() + kGap + kSepMargin) * s), originY);
        line->setHitTestVisible(false);
        return line;
      }());
    }
  }

  for (std::size_t slot = hasGroup() ? 1 : 0; slot < slotCount(); ++slot) {
    const Card& card = m_cards[m_group.size() + slot - (hasGroup() ? 1 : 0)];
    const float x = slotX(slot);
    addArea(slot);

    // Header: icon 16, title (footnote 500, label_1), close 24 at the trailing edge on hover.
    float titleX = x + kCardPad * s;
    if (addIcon(m_request.icon, titleX)) {
      titleX += (kIcon + Style::spaceSm) * s;
    }
    const float closeX = x + (cardW() - kCardPad - kHeader) * s;
    addTitle(card.window.title.empty() ? card.window.appId : card.window.title, titleX, closeX - Style::spaceXs * s);
    addSnapshot(card, x + kCardPad * s, thumbY, m_thumbW * s, m_thumbH * s, kThumbRound * s);

    // Close: label_2 glyph; fill_2 on hover is replaced by danger with a white glyph (board 2).
    const Button::ButtonPalette closePalette{
        .normal = {.bg = clearColorSpec(), .border = clearColorSpec(), .label = colorSpecFromRole(ColorRole::Label2)},
        .hover = {.bg = colorSpecFromRole(ColorRole::Danger), .border = clearColorSpec(), .label = colorSpecFromRole(ColorRole::OnAccent)},
        .pressed = {.bg = colorSpecFromRole(ColorRole::Danger), .border = clearColorSpec(), .label = colorSpecFromRole(ColorRole::OnAccent)},
        .disabled = {.bg = clearColorSpec(), .border = clearColorSpec(), .label = colorSpecFromRole(ColorRole::Label3)},
    };
    Button* closeButton = nullptr;
    m_sceneRoot->addChild(ui::button({
        .out = &closeButton,
        .glyph = "close",
        .name = i18n::tr("window-menu.close"),
        .glyphSize = Style::fontSizeCaption * s,
        .controlHeight = kHeader * s,
        .variant = ButtonVariant::Ghost,
        .customPalette = closePalette,
        .padding = 0.0F,
        .radius = kHeader * 0.5F * s,
        .width = kHeader * s,
        .height = kHeader * s,
        .participatesInLayout = false,
        .onClick = [this, window = card.window] {
          endPeek();
          m_platform.closeToplevelInfo(window); // Its card goes once the window is gone: it may ask to save first.
        },
    }));
    closeButton->setPosition(closeX, headerY);
    m_closeButtons.emplace_back(slot, closeButton);
  }
  applyHover();

  for (const auto& child : m_sceneRoot->children()) {
    child->layout(renderer);
  }
  m_input.setSceneRoot(m_sceneRoot.get());
  m_input.setCursorShapeCallback([this](std::uint32_t serial, CursorShape shape) {
    m_platform.setCursorShape(serial, std::to_underlying(shape));
  });
  m_surface->setSceneRoot(m_sceneRoot.get());
  // New cards under a resting pointer: the one it stands on is hovered without another movement.
  if (m_pointerInside && !m_hasHover) {
    m_input.pointerMotion(m_pointerX, m_pointerY, m_platform.lastInputSerial());
  }
}

void TaskbarPreview::pointerLeft() {
  if (!m_pointerInside) {
    return;
  }
  m_pointerInside = false;
  m_buttonHeld = false;
  endPeek();
  m_input.pointerLeave();
  if (m_hasHover) {
    m_hasHover = false;
    applyHover();
  }
  if (m_onPointerLeave) {
    m_onPointerLeave();
  }
}

void TaskbarPreview::dragOver(const DragPoint* at) {
  if (at == nullptr) {
    m_dragHold.end();
    m_dragInside = false;
    pointerLeft();
    return;
  }
  if (!isOpen()) {
    return;
  }
  m_pointerInside = true;
  m_dragInside = true;
  m_input.pointerMotion(at->x, at->y, 0);
  if (m_hasHover && m_hovered < m_shown.size()) {
    m_dragHold.over(std::format("{} {}", m_hovered, m_shown[m_hovered].identifier), shell::kHoldRaise, [this] {
      if (isOpen() && m_hasHover) {
        activateSlot(m_hovered);
      }
    });
  }
}

bool TaskbarPreview::onPointerEvent(const PointerEvent& event) {
  if (!isOpen()) {
    return false;
  }
  const bool onPopup = event.surface != nullptr && event.surface == m_surface.get();
  switch (event.type) {
  case PointerEvent::Type::Enter:
  case PointerEvent::Type::Motion:
    if (onPopup) {
      m_pointerInside = true;
      m_pointerX = static_cast<float>(event.sx);
      m_pointerY = static_cast<float>(event.sy);
      m_input.pointerMotion(static_cast<float>(event.sx), static_cast<float>(event.sy), event.serial);
      return true;
    }
    if (event.surface != nullptr) {
      pointerLeft();
    }
    return false;
  case PointerEvent::Type::Leave:
    if (onPopup) {
      pointerLeft();
    }
    return false;
  case PointerEvent::Type::Button:
    if (!onPopup) {
      return false;
    }
    m_input.pointerMotion(static_cast<float>(event.sx), static_cast<float>(event.sy), event.serial);
    m_input.pointerButton(
        static_cast<float>(event.sx), static_cast<float>(event.sy), event.button, event.pressed, event.serial,
        event.time, event.touch
    );
    m_buttonHeld = event.pressed;
    if (!m_buttonHeld && m_dirty) {
      requestRebuild();
    }
    return true;
  case PointerEvent::Type::Axis:
    return onPopup;
  }
  return false;
}
