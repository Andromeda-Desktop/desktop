#pragma once

#include "render/animation/animation_manager.h"
#include "render/scene/input_dispatcher.h"
#include "ui/dialogs/layer_popup_host.h"
#include "ui/popup_chrome.h"
#include "ui/popup_return.h"
#include "platform/popup.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

class Box;
class InputArea;
class Node;
class RectNode;
class Renderer;
class RenderContext;
class SelectDropdownPopup;
class UiSettings;
class Display;
struct KeyboardEvent;
struct PointerEvent;

// Shared base for the three xdg_popup-backed dialog popups (GlyphPicker,
// ColorPicker, FileDialog). Owns the PopupSurface, the scene scaffolding
// (sceneRoot + bg + content node), the InputDispatcher, the animation
// manager, and all the boilerplate around prepareFrame / pointer event
// dispatch / pointer mapping / popup parent attach. Subclasses provide only
// the sheet construction + sheet-specific layout call + the facade-specific
// cancel/accept routing through a small set of virtual hooks.
//
// Base does NOT inherit any presenter interface; subclasses mix those in.
// Base does NOT know the sheet or result type — each subclass keeps its own
// typed pointer privately and routes results through `accept(T)` calls that
// invoke `closeAfterAccept()` followed by their facade's `complete(T)`.
//
// Lifetime: subclass destructors MUST call `destroyPopup()` first thing.
// The base destructor only asserts the popup is already torn down — it does
// not invoke `onSheetClose()` itself, because at base-destruction time the
// subclass vtable has already been replaced and the typed sheet pointer is
// already gone.
class DialogPopupHost {
public:
  virtual ~DialogPopupHost();

  DialogPopupHost(const DialogPopupHost&) = delete;
  DialogPopupHost& operator=(const DialogPopupHost&) = delete;

  // Pointer/keyboard event dispatch for the popup. Returns true (pointer)
  // when the event was consumed. Subclass presenter overrides should
  // forward verbatim to these.
  [[nodiscard]] bool onPointerEvent(const PointerEvent& event);
  void onKeyboardEvent(const KeyboardEvent& event);

  // Surface invalidation helpers. Forward to the underlying PopupSurface.
  void requestLayout();
  void requestRedraw();
  void requestUpdateOnly();

  [[nodiscard]] bool isOpen() const noexcept { return m_surface != nullptr; }
  [[nodiscard]] bool isInitializing() const noexcept {
    return m_phase == PopupPhase::Opening || m_phase == PopupPhase::OpeningClosed;
  }
  [[nodiscard]] Surface* surface() const noexcept { return m_surface.get(); }
  [[nodiscard]] Surface* parentSurface() const noexcept { return m_parentSurface; }
  [[nodiscard]] std::uint32_t width() const noexcept;
  [[nodiscard]] std::uint32_t height() const noexcept;

protected:
  DialogPopupHost();

  // Runs `fn` on the next loop turn, unless this dialog is destroyed first.
  void deferWhileAlive(std::function<void()> fn);

  // Called once during subclass `initialize` to capture the shared deps.
  void initializeBase(Display& display, const UiSettings& settings, RenderContext& renderContext);
  void initializeBase(
      Display& display, const UiSettings& settings, RenderContext& renderContext,
      LayerPopupHostRegistry& popupHosts
  );

  // Build the PopupSurface, attach to the host, run xdg_popup initialize.
  // Subclass `openXxx()` calls this after constructing any pre-buildScene
  // state it needs (e.g. FileDialog constructs `m_dialog` first so it can
  // query `preferredWidth/Height`). Returns true on success; on failure,
  // automatically calls `destroyPopup()`.
  [[nodiscard]] bool openPopup(std::uint32_t width, std::uint32_t height);

  // Build the popup as a child of parent. Uses the same scene/
  // input/prepareFrame plumbing as openPopup() but bypasses LayerPopupHostRegistry
  // parent resolution.
  [[nodiscard]] bool openPopupAsChild(PopupSurfaceConfig config, const PopupParent& parent);

  // Tear the popup down — endAttachedPopup, invoke `onSheetClose()` hook,
  // reset the scene tree, drop the PopupSurface. Safe to call repeatedly.
  void destroyPopup();

  // Subclass `accept(T)` passes its facade's `settle(T)` as `then`: the request ends at once, the sheet is torn down on
  // the next loop turn, and only then does the caller get the result, so its handler may close the parent surface.
  void closeAfterAccept(std::function<void()> then);
  // New content size and anchor for the open popup, in place (xdg_popup reposition: no new grab).
  void resizePopup(PopupSurfaceConfig config);

  // Tear the popup down and notify the facade via `cancelToFacade()`.
  // Subclasses route their sheet's Cancel button through this. Also fires
  // automatically on Escape and on compositor-initiated dismissal.
  void cancel();

  // Effective UI scale, clamped to a safe minimum.
  [[nodiscard]] float uiScale() const;

  [[nodiscard]] InputDispatcher& inputDispatcher() noexcept { return m_inputDispatcher; }
  [[nodiscard]] AnimationManager& animations() noexcept { return m_animations; }
  [[nodiscard]] Display* display() const noexcept { return m_display; }
  [[nodiscard]] ShadowStyle shadowStyle() const;
  [[nodiscard]] RenderContext* renderContext() const noexcept { return m_renderContext; }
  // Stable Renderer view for this popup's own surface. Valid only while open.
  [[nodiscard]] Renderer& renderer() const noexcept;

  // Construct the standard PopupSurfaceConfig with the shared constraint
  // flags, anchor/gravity NONE, grab=false (dialogs dismiss via Escape /
  // close only — not outside click), and the parent context's centering
  // offset. Subclasses use this when wiring the surface in
  // `openPopup`-equivalent code if they need a custom config.
  [[nodiscard]] PopupSurfaceConfig
  defaultPopupConfig(const LayerPopupParentContext& parent, std::uint32_t width, std::uint32_t height) const;

  /// Snap `m_sceneRoot` / `m_contentNode` to `m_surface` dimensions. `layoutScene` calls this before and after
  /// `layoutSheet`; subclasses that resize inside `layoutSheet` must call it once after `resize()` before
  /// laying out sheet nodes so measurements use the updated inner size.
  void syncSceneGeometryFromSurface();

  // A Select in the sheet opens its dropdown as a child popup of this one; input goes to an open dropdown first.
  void attachSelectDropdown(Node& contentParent);

  // ── Hooks ────────────────────────────────────────────────────────
  //
  // Pure virtual:
  //   populateContent  : add the sheet to `contentParent`. Wire the sheet's
  //                      onCancel/onApply callbacks here. For the FileDialog
  //                      pattern (sheet constructed earlier in openXxx),
  //                      this is where create()/onOpen()/releaseRoot()
  //                      happen.
  //   layoutSheet      : run the sheet's layout pass at the given content
  //                      width/height (already after padding). Glyph/Color:
  //                      `m_sheet->setSize(w,h); m_sheet->layout(*ctx);`.
  //                      File: `m_dialog->layout(*ctx, w, h);`.
  //   cancelToFacade   : invoke `XxxDialog::cancelIfPending()` (or the
  //                      facade-specific equivalent).
  //   initialFocusArea : InputArea to focus after buildScene; nullptr if
  //                      the sheet does not request initial focus.
  //
  // Optional (defaulted):
  //   computePadding   : padding around the content node, in logical px.
  //                      Default is `uiScale * 12.0F`. FileDialog overrides
  //                      to derive from `m_dialog->hasDecoration()` and
  //                      `m_dialog->contentScale()`.
  //   runUpdatePhase   : hook for the prepareFrame Update phase. Default
  //                      no-op. FileDialog overrides to run
  //                      `m_dialog->update(*ctx)` inside a UiPhaseScope
  //                      (the base wraps the call in the phase scope).
  //   preDispatchKeyboard : called before InputDispatcher dispatch.
  //                      Returns true to short-circuit. FileDialog
  //                      overrides to forward to
  //                      `m_dialog->handleGlobalKey(...)`.
  //   onSheetClose     : called inside `destroyPopup()` after the parent
  //                      attach has been ended and before the scene tree is
  //                      reset. Default no-op. FileDialog overrides to
  //                      `m_dialog->onClose()` and reset its `unique_ptr`.
  virtual void populateContent(Node* contentParent, std::uint32_t width, std::uint32_t height) = 0;
  virtual void layoutSheet(float contentWidth, float contentHeight) = 0;
  virtual void cancelToFacade() = 0;
  [[nodiscard]] virtual InputArea* initialFocusArea() = 0;

  [[nodiscard]] virtual float computePadding(float scale) const { return scale * 12.0F; }
  // Which edge of the visible card the positioner lines up; the shadow margin is taken off that side.
  [[nodiscard]] virtual popup_chrome::Attachment chromeAttachment() const {
    return {.horizontal = popup_chrome::HorizontalAttachment::Center, .vertical = popup_chrome::VerticalAttachment::Center};
  }
  virtual void runUpdatePhase() {}
  [[nodiscard]] virtual bool preDispatchKeyboard(const KeyboardEvent& /*event*/) { return false; }
  virtual void onSheetClose() {}
  // Runs last in `destroyPopup()`: the popup is gone, and another one may open.
  virtual void onClosed() {}
  // The way out (popup_return): where the popup is on its way in, and the compositor glass behind its card. Default: a
  // sheet at rest that shrinks to its centre, without glass.
  [[nodiscard]] virtual popup_return::Motion returnMotion() const;
  [[nodiscard]] virtual std::optional<popup_chrome::CardShape> returnGlass() const { return std::nullopt; }
  // The card under the content: sets m_bgNode (and m_panelShadow). Default: the dialog sheet (rulebook 9.10).
  virtual void buildCard(Node& root);
  // The card's surface-local rect; a popover mid-Morph returns its animated rect. Default: the content rect.
  [[nodiscard]] virtual popup_motion::Rect cardRect() const;
  // A dialog builds its content for the surface size; a popover lays its content out again and keeps it.
  [[nodiscard]] virtual bool rebuildsOnResize() const { return true; }

  // Owned shared state. Subclasses don't manipulate these directly outside
  // of the `populateContent` / `layoutSheet` hooks where appropriate.
  Display* m_display = nullptr;
  const UiSettings* m_uiSettings = nullptr;
  RenderContext* m_renderContext = nullptr;
  LayerPopupHostRegistry* m_popupHosts = nullptr;

  std::unique_ptr<Popup> m_surface;
  popup_chrome::Geometry m_chrome;
  AnimationManager m_animations;
  std::unique_ptr<Node> m_sceneRoot;
  Box* m_bgNode = nullptr;
  RectNode* m_panelShadow = nullptr;
  Node* m_contentNode = nullptr;
  InputDispatcher m_inputDispatcher;
  bool m_attachedToHost = false;
  Surface* m_parentSurface = nullptr;
  OutputId m_parentOutput = OutputId::None;
  bool m_pointerInside = false;
  // Opening: inside the surface initialize roundtrip, where a close is only noted (OpeningClosed) and runs after it.
  // Accepted: the sheet takes no input until it closes on the next loop turn.
  enum class PopupPhase : std::uint8_t { Closed, Opening, OpeningClosed, Open, Accepted };
  PopupPhase m_phase = PopupPhase::Closed;
  std::function<void()> m_acceptThen; // runs once the popup is gone, whatever closes it
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  std::unique_ptr<SelectDropdownPopup> m_selectPopup;

private:
  // Tear down any popup parented to this one (e.g. a glyph/color/file picker
  // opened from inside this popup) before this surface is destroyed. xdg-shell
  // requires popups be destroyed topmost-first. Resolved via the active-host
  // registry because the child may be an app-owned singleton this popup has no
  // direct handle to.
  void closeChildPopups();

  void prepareFrame(bool needsUpdate, bool needsLayout);
  void buildScene(std::uint32_t width, std::uint32_t height);
  void layoutScene(float width, float height);
  [[nodiscard]] bool mapPointerEvent(const PointerEvent& event, float& localX, float& localY) const noexcept;
  [[nodiscard]] Surface* resolveEventSurface(const PointerEvent& event) const noexcept;
  [[nodiscard]] std::optional<LayerPopupParentContext> resolveParentContext() const;
  void syncPointerStateFromCurrentPosition();
  [[nodiscard]] bool ownsSurface(const Surface* surface) const noexcept;
  void markDirtyTail();
};
