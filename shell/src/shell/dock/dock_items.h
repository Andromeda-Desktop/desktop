#pragma once

#include "render/animation/animation_manager.h"
#include "shell/clock_icon.h"
#include "app_catalog/desktop_entry.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

class Box;
class ConfigService;
class Flex;
class Glyph;
class IconResolver;
class Image;
class InputArea;
class Label;
class LiveActivities;
class Node;
class ProgressBar;
class RenderContext;
enum class DockEdge : std::uint8_t;
struct DockSettings;

namespace shell::dock {

  struct DockInstance;
  struct DockSnapshot;

  struct DockItemView {
    InputArea* area = nullptr;
    std::array<Box*, 3> dotIndicators{};
    Box* runningIndicator = nullptr;
    ProgressBar* progress = nullptr; // in place of the running dot while the app's work runs
    Box* badge = nullptr;
    Label* badgeLabel = nullptr;
    std::string tooltipText;
    Image* iconImage = nullptr;
    ClockHands clock; // children of iconImage on the Time app's icon
    Node* iconFallback = nullptr;
    float restMainPos = 0.0F;
    float restCrossPos = 0.0F;
    float hoverMainOffset = 0.0F;
    // While a drag reorders the row: the source follows the pointer, the others spring aside to dragTarget.
    float dragMainOffset = 0.0F;
    float dragTarget = 0.0F;
    bool carried = false; // from the lift until it lands: drawn above the row, and the row does not stretch to it
    AnimationManager::Id dragAnimId = 0;
    bool isDragGhost = false;    // drawn at reduced opacity as the placeholder slot
    float visualScale = -1.0F;
    AnimationManager::Id scaleAnimId = 0;
    float pressScale = 1.0F;
    AnimationManager::Id pressAnimId = 0;
    bool runningShown = false;
    float runningScale = 0.0F;
    AnimationManager::Id runningAnimId = 0;
    std::string idLower;
    // After a rebuild the item glides from where it was to its new rest place (rulebook spring `move`).
    float glideMainOffset = 0.0F;
    AnimationManager::Id glideAnimId = 0;
    AnimationManager::Id enterAnimId = 0;
  };

  struct DockItemAction {
    DesktopEntry entry;
    std::string idLower;
    std::string startupWmClassLower;
    std::string windowLookupIdLower;
    std::string windowLookupWmClassLower;
  };

  struct DockItemModelDependencies {
    ConfigService& config;
  };

  struct DockItemSceneDependencies {
    DockItemModelDependencies model;
    RenderContext& renderContext;
    IconResolver& iconResolver;
    const LiveActivities* activities = nullptr;
  };

  struct DockItemCallbacks {
    std::function<void(DockInstance&, const DockItemAction&)> activateOrLaunch;
    std::function<void(DockInstance&, Node*, std::string_view)> togglePanel;
    std::function<void(DockInstance&)> openTrash;
    std::function<void(DockInstance&, bool onTrash)> openDockMenu;
    std::function<void(DockInstance&, const DockItemAction&)> openItemMenu;
    // Drag-to-reorder: only called when the source item is pinned.
    std::function<void(DockInstance&, std::size_t itemIndex, float mainPos)> beginDrag;
    std::function<void(DockInstance&, float mainPos)> updateDrag;
    std::function<void(DockInstance&, bool commit)> endDrag;
  };

  [[nodiscard]] std::string_view dockEdgeKey(DockEdge edge);
  [[nodiscard]] std::string_view dockLauncherIconGlyph(const DockSettings& cfg);
  [[nodiscard]] std::unique_ptr<Flex> makeDockItemRow(const DockSettings& cfg, bool vertical);
  void rebuildItems(
      DockInstance& instance, DockItemSceneDependencies deps, const DockSnapshot& snapshot,
      const DockItemCallbacks& callbacks
  );
  void updateVisuals(DockInstance& instance, DockItemSceneDependencies deps, const DockSnapshot& snapshot);
  // relaid: a layout just put the icon nodes back at rest; re-apply their current zoom.
  [[nodiscard]] bool updateHoverZoom(
      DockInstance& instance, const DockSnapshot& snapshot, float deltaMs, bool relaid = false
  );
  [[nodiscard]] bool
  syncHoverPointerFromScene(DockInstance& instance, const DockSettings& cfg, float sceneX, float sceneY);
  void clearHoverZoom(DockInstance& instance, const DockSnapshot& snapshot);
  void syncDockItemRestPositions(DockInstance& instance, const DockSettings& cfg);
  // Pins launcher and trash to the pill ends of a dock that scrolls and fades the apps clipped at those ends.
  void applyDockOverflowEnds(DockInstance& instance, const DockSettings& cfg);
  // Sets the Trash icon (theme image or glyph) from instance.trashFull.
  void applyTrashIcon(DockInstance& instance);
  void applyDragVisuals(DockInstance& instance, const DockSettings& cfg);
  // The dragged icon springs from the pointer to `sourceOffset` from its rest place. The others stay aside when the drop
  // reorders the row (the rebuild glides every icon on from there), or spring home.
  void releaseDragVisuals(
      DockInstance& instance, const DockSettings& cfg, std::size_t sourceIndex, float sourceOffset, bool reordered
  );
  // The hover zoom is on, or its last frames still have to be drawn.
  [[nodiscard]] bool hoverZoomRunning(const DockInstance& instance);
  void dismissDockTooltip();
  // The app item under a surface point (the launcher button is not an item).
  [[nodiscard]] std::optional<std::size_t> itemAt(const DockInstance& instance, float x, float y);
  // True when the surface point is over the Trash cell.
  [[nodiscard]] bool onTrash(const DockInstance& instance, float x, float y);
  [[nodiscard]] std::size_t
  computeDragTargetIndex(const DockInstance& instance, const DockSettings& cfg, float mainPos);

} // namespace shell::dock
