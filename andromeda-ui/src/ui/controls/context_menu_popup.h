#pragma once

#include "core/latest_request.h"
#include "core/signal.h"
#include "core/timer_manager.h"
#include "ui/popup_return.h"
#include "ui/shadow_style.h"
#include "render/animation/animation_manager.h"
#include "render/scene/input_dispatcher.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/menu_aim.h"
#include "ui/controls/scroll_view.h"
#include "ui/popup_chrome.h"
#include "platform/popup.h"
#include "ui/popup_parent.h"
#include "platform/popup_positioner.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

class Node;
class RenderContext;
class Display;
struct KeyboardEvent;
struct PointerEvent;
class ContextMenuPopupTestAccess;

struct ContextMenuPopupPlacement {
  PopupAnchor anchor = PopupAnchor::None;
  PopupGravity gravity = PopupGravity::None;
  std::int32_t offsetX = 0;
  std::int32_t offsetY = 0;
  popup_chrome::Attachment chromeAttachment{
      .horizontal = popup_chrome::HorizontalAttachment::Center,
      .vertical = popup_chrome::VerticalAttachment::Top,
  };
  std::uint32_t constraintAdjustment =
      PopupConstraint::SlideX | PopupConstraint::SlideY | PopupConstraint::FlipX | PopupConstraint::FlipY;
};

struct ContextMenuPopupRequest {
  std::vector<ContextMenuControlEntry> entries;
  // <= 0 sizes the menu to its widest entry, clamped to [minMenuWidth, maxMenuWidth] (0 = the 9.9 token bound).
  float menuWidth = 0.0F;
  float minMenuWidth = 0.0F;
  float maxMenuWidth = 0.0F;
  // Scales row heights, fonts, and insets (select-style dropdowns derive this from their font size).
  float contentScale = 1.0F;
  std::size_t maxVisible = 0;
  // Entry highlighted (and scrolled into view) when the menu opens; out of range = none.
  std::size_t initialHighlight = static_cast<std::size_t>(-1);
  PopupAnchorRect anchor;
  PopupParent parent;
  // Surface whose pointer events are translated into menu coordinates while a press holds the
  // pointer capture (scrollbar thumb drags leaving the popup). Defaults to parent.surface.
  Surface* pointerParentSurface = nullptr;
  // Serial of the input event that requested this popup. When absent, legacy
  // callers retain the previous last-input-serial behavior.
  std::optional<std::uint32_t> inputSerial = std::nullopt;
  std::optional<ContextMenuPopupPlacement> placement = std::nullopt;
  // Grow from the anchor (P10). False when a menu bar switches menus while tracking: they swap at once, as on macOS,
  // so the menu before this one does not return either.
  bool grow = true;
  std::function<void()> onFirstPresent;
};

class ContextMenuPopup {
public:
  ContextMenuPopup(Display& display, RenderContext& renderContext);
  ~ContextMenuPopup();

  [[nodiscard]] static constexpr ContextMenuPopupPlacement pointerPlacement() noexcept {
    return {.anchor = PopupAnchor::BottomRight,
            .gravity = PopupGravity::BottomRight,
            .chromeAttachment = {.horizontal = popup_chrome::HorizontalAttachment::Left,
                                 .vertical = popup_chrome::VerticalAttachment::Top}};
  }

  // A pop-up button's menu hangs from the button's leading edge; short of room it slides, never flips across.
  [[nodiscard]] static constexpr ContextMenuPopupPlacement popupButtonPlacement() noexcept {
    ContextMenuPopupPlacement placement = pointerPlacement();
    placement.constraintAdjustment = PopupConstraint::SlideX | PopupConstraint::SlideY | PopupConstraint::FlipY;
    return placement;
  }

  [[nodiscard]] static constexpr PopupAnchorRect pointerAnchor(std::int32_t x, std::int32_t y) noexcept {
    return {.x = x - 1, .y = y - 1, .width = 1, .height = 1};
  }

  // The menu of an item on a bar or dock at screen edge `edge` ("top", "bottom", "left", "right"): beside the item,
  // away from the edge, centred on it.
  [[nodiscard]] static ContextMenuPopupPlacement edgePlacement(std::string_view edge, std::int32_t gap) noexcept;
  // `item` stretched to its bar's `thickness`, so the gap of edgePlacement counts from the bar and not from the icon.
  [[nodiscard]] static PopupAnchorRect
  acrossBar(PopupAnchorRect item, std::string_view edge, std::int32_t thickness) noexcept;

  void open(ContextMenuPopupRequest request);
  // The menu is closed when this returns: its grab and input are gone, and only a picture of it is on its way out
  // (popup_return).
  void close();
  [[nodiscard]] bool isOpen() const noexcept;

  void setOnActivate(std::function<void(const ContextMenuControlEntry&)> callback);
  void setOnDismissed(std::function<void()> callback);
  // Left (-1) / Right (+1) while open, for menu bars that move to the next menu; runs after the key handler returns.
  void setOnNavigate(std::function<void(int)> callback);
  // The row that a key press picks while the menu is open, for rows that show a shortcut; none: the menu's own keys.
  using RowForKey = std::function<std::optional<std::size_t>(std::uint32_t sym, std::uint32_t modifiers)>;
  void setRowForKey(RowForKey row);
  using SubmenuReady = std::function<void(std::vector<ContextMenuControlEntry>)>;
  using SubmenuLoader = std::function<void(std::int32_t, SubmenuReady)>;
  void setSubmenuLoader(SubmenuLoader load, std::function<void(std::int32_t)> closed);
  // New rows for an open menu, or for the open submenu of row `parentId` at any depth. The highlight and an open
  // submenu follow their row by id; a submenu whose row is gone closes.
  void updateEntries(std::vector<ContextMenuControlEntry> entries);
  void updateSubmenu(std::int32_t parentId, std::vector<ContextMenuControlEntry> entries);
  void setShadowConfig(const ShadowStyle& shadow);

  bool onPointerEvent(const PointerEvent& event);
  void onKeyboardEvent(const KeyboardEvent& event);
  [[nodiscard]] Surface* surface() const noexcept;
  // This menu's surface or an open submenu's, at any depth: pointer events on either belong to this menu.
  [[nodiscard]] bool ownsSurface(const Surface* surface) const noexcept;
  [[nodiscard]] std::uint32_t width() const noexcept;
  [[nodiscard]] std::uint32_t height() const noexcept;

  // Route a keyboard event to the currently-open context menu, if any. A grab
  // popup is modal, so while one is open it swallows keys (returns true).
  static bool dispatchKeyboardEvent(const KeyboardEvent& event);
  // Every open menu lays out again: a new font, theme or graphics context.
  static void relayoutOpen();
  [[nodiscard]] static bool anyOpen() noexcept { return !s_openMenus.empty(); }

private:
  friend class ContextMenuPopupTestAccess;

  Display& m_display;
  RenderContext& m_renderContext;
  std::unique_ptr<Popup> m_surface;
  std::unique_ptr<Node> m_sceneRoot;
  Signal<>::ScopedConnection m_glassConn;
  InputDispatcher m_inputDispatcher;
  ScrollViewState m_scrollState{};
  ScrollView* m_scrollView = nullptr;
  ContextMenuControl* m_menu = nullptr;
  std::size_t m_highlightedIndex = ContextMenuControl::kNoHighlight;
  Surface* m_pointerParentSurface = nullptr;
  bool m_pointerInside = false;
  bool m_closing = false; // an item was picked: input is ignored until the chain closes on the next loop turn
  bool m_dismissRequested = false;
  bool m_compositorDismissed = false;
  RequestEpoch m_openEpoch;

  // The item picked on the root menu, run on the next loop turn, right after the chain closed.
  struct PendingActivation {
    ContextMenuPopup* source = nullptr;
    std::weak_ptr<bool> sourceAlive;
    LatestRequest::Ticket sourceEpoch;
    std::function<void(const ContextMenuControlEntry&)> onActivate;
    ContextMenuControlEntry entry;
    [[nodiscard]] bool accepted() const;
  };
  std::optional<PendingActivation> m_pendingActivation;

  [[nodiscard]] ContextMenuPopup* rootMenu() noexcept;
  // Return: P10. Cut: gone in one frame, for a swap or the end of the owner.
  enum class Exit : std::uint8_t { Return, Cut };
  void closeMenu(Exit exit);
  void closeChain(Exit exit);
  void updatePlace();
  // The card that fits `entries`, and the corner it grows from.
  void measureCard(const std::vector<ContextMenuControlEntry>& entries);
  // The anchor corner of the card: Grow starts there and Return goes back to it.
  void growFrom(popup_chrome::Attachment attachment);
  // m_popupConfig with the card's size and shadow taken in.
  [[nodiscard]] PopupSurfaceConfig placedConfig() const;
  [[nodiscard]] PopupAnchorRect submenuAnchor(std::size_t index) const;

  void restoreParentKeyboardInteractivity();
  // Opens the children of row `index` in a nested grab popup beside the row; closes any other submenu first.
  // A submenu opened from the keyboard highlights its first enabled row, so Enter can pick it.
  [[nodiscard]] bool canOpenSubmenu(std::size_t index) const;
  void showSubmenu(std::size_t index, bool fromKeyboard, const std::vector<ContextMenuControlEntry>& children);
  void openSubmenu(std::size_t index, bool fromKeyboard = false);
  void closeSubmenu(Exit exit = Exit::Return);
  // True while the pointer crosses other rows on its way to the open submenu: those rows do not react yet.
  [[nodiscard]] bool holdForSubmenu(menu_aim::Point p);
  void releaseHold();
  // The submenu follows the highlighted row once the pointer has rested on it.
  void followHover();
  void settleHover();
  void ensureHighlightedVisible();
  void requestVisualUpdate();
  void deferActivation(ContextMenuControlEntry entry);
  void deferClose(bool compositorDismissal = false);
  void applyTransform();

  AnimationManager m_animations;
  AnimationManager::Id m_scaleAnim = 0;
  AnimationManager::Id m_opacityAnim = 0;
  float m_scale = 1.0F;
  float m_opacity = 1.0F;
  float m_originX = 0.0F;
  float m_originY = 0.0F;

  std::function<void(const ContextMenuControlEntry&)> m_onActivate;
  std::function<void()> m_onDismissed;
  std::function<void(int)> m_onNavigate;
  RowForKey m_rowForKey;
  ShadowStyle m_shadowConfig;
  // Deferred popup callbacks must not dereference this after an owner (for
  // example, a plugin panel being unregistered) destroys the popup.
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);

  // The parent that lends keyboard focus to this menu while it is open (Surface::setPopupKeyboardFocus).
  Surface* m_keyboardParent = nullptr;

  std::vector<ContextMenuControlEntry> m_entries;
  // What the chain hangs from (the root menu's parent for every submenu) and this menu's surface relative to it.
  popup_return::Place m_place;
  popup_chrome::Geometry m_chrome;
  popup_chrome::Attachment m_attachment;
  PopupSurfaceConfig m_popupConfig;
  struct Sizing {
    float width = 0.0F;
    float minWidth = 0.0F;
    float maxWidth = 0.0F;
    std::size_t maxVisible = 0;
    float textScale = 1.0F;
  };
  Sizing m_sizing;
  float m_contentScale = 1.0F;
  float m_contentX = 0.0F;
  float m_contentY = 0.0F;
  float m_contentWidth = 0.0F;
  float m_contentHeight = 0.0F;
  OutputId m_output = OutputId::None;
  SubmenuLoader m_loadSubmenu;
  std::function<void(std::int32_t)> m_submenuClosed;
  LatestRequest m_childRequest;
  std::unique_ptr<ContextMenuPopup> m_child;
  std::size_t m_childIndex = static_cast<std::size_t>(-1);
  ContextMenuPopup* m_parentMenu = nullptr;
  Timer m_hoverRest;
  std::size_t m_hoverRestIndex = static_cast<std::size_t>(-1);
  bool m_holding = false;
  menu_aim::Point m_aimFrom;
  menu_aim::Point m_held;
  float m_aimNearest = 0.0F;
  bool m_shellLayer = false;
  popup_chrome::CardGlass m_cardGlass;

  // Open menus, oldest first; the last one receives keys. A stack, not one slot: when an independent menu opened over
  // another closes, keys go back to the one still open below it.
  static std::vector<ContextMenuPopup*> s_openMenus;
};
