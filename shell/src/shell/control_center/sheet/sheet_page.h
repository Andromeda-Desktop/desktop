#pragma once

#include "core/ui_phase.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

class Flex;
class Label;
class Node;
class Renderer;

// Base of every control-center page: the quick sheet, its sheet pages and its detail pages.
class SheetPage {
public:
  virtual ~SheetPage() = default;

  // Creates and returns the tab's root Flex container.
  // The returned node is owned by the caller (added to m_tabBodies).
  // Implementations may cache a raw pointer to it for later use.
  virtual std::unique_ptr<Flex> create() = 0;

  // Optional trailing header actions shown in the shared control-center header
  // while this tab is active.
  virtual std::unique_ptr<Flex> createHeaderActions() { return nullptr; }

  // The label that becomes the header title of the detail page `detailKey` (rulebook 7.4); null for none.
  [[nodiscard]] virtual Label* sharedTitleFor(std::string_view detailKey) { (void)detailKey; return nullptr; }

  // The glass piece on show that the detail page `detailKey` grows from (rulebook 7.4); null for none.
  [[nodiscard]] virtual Node* pieceFor(std::string_view detailKey) { (void)detailKey; return nullptr; }

  // The header title while this tab is active; empty keeps the title from the tab table.
  [[nodiscard]] virtual std::string headerTitle() const { return {}; }

  // The line under the header title while this tab is active; empty shows none.
  [[nodiscard]] virtual std::string headerSubtitle() const { return {}; }

  // Called by ControlCenterPanel::layout() with the available content dimensions.
  void layout(Renderer& renderer, float contentWidth, float bodyHeight) {
    UiPhaseScope layoutPhase(UiPhase::Layout);
    doLayout(renderer, contentWidth, bodyHeight);
  }

  // Called by ControlCenterPanel::update() every frame.
  void update(Renderer& renderer) {
    UiPhaseScope updatePhase(UiPhase::Update);
    doUpdate(renderer);
  }

  // Called every Wayland frame callback with elapsed milliseconds. Default is a no-op.
  // Tabs override this to advance per-frame animations independently of data arrival.
  virtual void onFrameTick(float deltaMs) { (void)deltaMs; }

  // Called when the tab becomes visible or hidden.
  virtual void setActive(bool active) { (void)active; }

  [[nodiscard]] virtual bool holdsOutput() const { return false; }

  // Called when the panel closes. Null out all raw pointers to freed nodes.
  virtual void onClose() {}

  // Allows a tab to close transient UI (menus/popovers) when external empty
  // chrome areas are clicked.
  virtual bool dismissTransientUi() { return false; }

  // Key presses offered to the active tab before panel-level navigation; return true to consume.
  virtual bool handleKey(std::uint32_t sym, std::uint32_t modifiers, bool pressed, bool preedit) {
    (void)sym;
    (void)modifiers;
    (void)pressed;
    (void)preedit;
    return false;
  }

  void setContentScale(float scale) noexcept { m_contentScale = scale; }
  void setPanelCardOpacity(float opacity) noexcept {
    const float clamped = std::clamp(opacity, 0.0F, 1.0F);
    if (m_panelCardOpacity == clamped) {
      return;
    }
    m_panelCardOpacity = clamped;
    onPanelCardOpacityChanged(clamped);
  }

protected:
  [[nodiscard]] float contentScale() const noexcept { return m_contentScale; }
  [[nodiscard]] float panelCardOpacity() const noexcept { return m_panelCardOpacity; }
  [[nodiscard]] float scaled(float value) const noexcept { return value * m_contentScale; }
  virtual void onPanelCardOpacityChanged(float opacity) { (void)opacity; }
  virtual void doLayout(Renderer& renderer, float contentWidth, float bodyHeight) {
    (void)renderer;
    (void)contentWidth;
    (void)bodyHeight;
  }
  virtual void doUpdate(Renderer& renderer) { (void)renderer; }

private:
  float m_contentScale = 1.0F;
  float m_panelCardOpacity = 1.0F;
};
