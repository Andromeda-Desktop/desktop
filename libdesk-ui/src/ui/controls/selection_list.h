#pragma once

#include "render/animation/animation_manager.h"
#include "render/scene/hover_tracker.h"
#include "ui/palette.h"
#include "ui/controls/flex.h"
#include "ui/controls/lens_track.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

class Box;

// A vertical list with one accent tint behind the selected child (rulebook §9.7). On a change the tint travels: its
// leading edge on spring.snap, its trailing edge on spring.trail; `onCross` runs once at half the travel, where the
// label weight crosses to the new row (motion P1). A fill_1 pane slides to the hovered row the same way (rulebook §6
// hover, §4 fill ladder) and fades out when the pointer leaves the list; rows inside draw no hover fill of their own.
// The hovered row is the innermost StatusRow under the pointer, so rows inside a grouped child get the pane one by one.
class SelectionList final : public Flex, public HoverTracker {
public:
  explicit SelectionList(float scale);

  void hoverMoved(InputArea* area) override;
  // A removed row (or group) is no longer the selected, hovered or opening row.
  std::unique_ptr<Node> removeChild(Node* child) override;

  // Runs when the hover pane moves to a row, or leaves the list (nullptr): the owner shows what belongs to the hovered row.
  void setOnHoverRow(std::function<void(Node* row)> callback) { m_onHoverRow = std::move(callback); }

  // nullptr hides the tint. `animate` false jumps (first build, reduced motion is handled by the springs).
  void setSelected(Node* child, bool animate, std::function<void()> onCross = {});
  // The tint's fill; nullopt takes the desktop accent tint. An app with its own theme passes that theme's tint.
  void setTint(std::optional<ColorSpec> fill) { m_fill = std::move(fill); }
  // The accent's alpha in the default tint, for an app tint of another hue.
  [[nodiscard]] static float selectionTintAlpha();

  // Motion P13: the row opens from height 0 to `height` on spring.move, its content fades in from content_gate of the
  // travel; at rest it takes its own height again (XL text grows it). `index` counts rows, not the tint.
  void insertAnimated(std::unique_ptr<Flex> row, std::size_t index, float height);
  // The row fades out on spring.fade_out, then its height closes on spring.move; `beforeFree` runs after it left the
  // scene and before it is freed (drop input focus and hover held by its areas).
  void removeAnimated(Flex* row, std::function<void()> beforeFree);

protected:
  void doLayout(Renderer& renderer) override;
  void doArrange(Renderer& renderer, const LayoutRect& rect) override;

private:
  void place();
  void placeHover(bool animate);
  void travel(AnimationManager& animations, float top, float bottom);
  void apply();

  float m_scale;
  Box* m_tint = nullptr;
  std::optional<ColorSpec> m_fill;
  Node* m_selected = nullptr;
  LensTrack m_hover;
  bool m_hoverAttached = false;
  Node* m_hovered = nullptr; // the row the hover pane is on or travelling to
  Node* m_inserting = nullptr; // the row that is opening, and its rest height
  float m_insertHeight = 0.0F;
  float m_top = 0.0F;
  float m_bottom = 0.0F;
  float m_travelFrom = 0.0F; // the travel's start and target edges
  float m_travelTop = 0.0F;
  float m_travelBottom = 0.0F;
  bool m_topMoving = false;
  bool m_bottomMoving = false;
  bool m_pendingTravel = false;
  std::function<void()> m_onCross;
  std::function<void(Node*)> m_onHoverRow;
  AnimationManager::Id m_topAnim = 0;
  AnimationManager::Id m_bottomAnim = 0;
};
