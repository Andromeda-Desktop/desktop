#pragma once

#include "compositors/compositor_platform.h"
#include "core/signal.h"
#include "render/animation/animation_manager.h"
#include "ui/controls/lens_track.h"
#include "shell/bar/widget.h"
#include "system/icon_resolver.h"
#include "ui/palette.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

class Box;
class ConfigService;
class Image;
class InputArea;
class Label;

class WorkspacesWidgetTestAccess;

enum class WorkspacesStyle : std::uint8_t {
  Regular,
  Minimal,
  FocusHint,
};

enum class WorkspacesLabelSource : std::uint8_t {
  Id,
  Name,
};

class WorkspacesWidget : public Widget {
public:
  struct Options {
    WorkspacesStyle style = WorkspacesStyle::Regular;
    WorkspacesLabelSource labelSource = WorkspacesLabelSource::Id;
    bool showLabels = true;
    bool showIcons = true;
    ColorSpec focusedColor = colorSpecFromRole(ColorRole::Accent);
    ColorSpec occupiedColor = colorSpecFromRole(ColorRole::Accent);
    ColorSpec emptyColor = colorSpecFromRole(ColorRole::Accent);
    ColorSpec urgentColor = colorSpecFromRole(ColorRole::Danger);
    bool changeColorOnHover = true;
    std::size_t maxLabelChars = 1;
    bool labelsOnlyWhenOccupied = false;
    bool hideWhenEmpty = false;
    bool showAllOutputs = false;
    float pillScale = 1.0F;
    float activePillSize = 2.2F;
    float inactivePillSize = 1.0F;
    bool focusedOutputOnly = false;
    bool islandDots = false; // plain dots: token dot gap, no dimming of empty workspaces
    // Shared off-thread icon decode; null decodes in place (tests).
  };

  WorkspacesWidget(CompositorPlatform& platform, ConfigService& config, wl_output* output, Options options);
  ~WorkspacesWidget() override;

  void create() override;
  [[nodiscard]] bool wantsBarHoverHighlight() const noexcept override { return false; }
  // Island dots beside the dock: one length for the strip, however many workspaces there are.
  void setBesideDock(bool besideDock) { m_besideDock = besideDock; }

private:
  friend class WorkspacesWidgetTestAccess;

  struct Item;

  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  void doUpdate(Renderer& renderer) override;
  void rebuild(Renderer& renderer);
  void computeTargets();
  void updateItemFlowPositions();
  void retarget(Renderer& renderer);
  void updateContainerSize();
  [[nodiscard]] float slideDots(float total);
  void startAnimation();
  [[nodiscard]] bool animating() const;
  void cancelAnimation();
  void finishAnimation();
  void syncLens(bool animate);
  // islandDots: the compositor's slide on this output drives the dots and the capsule frame by frame.
  void onWorkspaceSlide();
  // False when this bar cannot show the slide; the follow state is then dropped.
  bool applySlide();
  void placeSlideLens();
  void cancelTrail();
  void endSlide();
  void applyItemLayout(Item& item);
  void applyItemLayouts();
  void snapshotItemsForRebuild();
  void scheduleRebuildFromSnapshot();
  [[nodiscard]] float workspacePillRadius(float width, float height) const noexcept;
  [[nodiscard]] float workspaceMainAxisMinWidth(float baseSize, bool active) const noexcept;
  // The workspaces that have a place in the strip.
  [[nodiscard]] int shownWorkspaces() const;

  [[nodiscard]] static std::optional<std::size_t> numericWorkspaceId(const Workspace& workspace);
  [[nodiscard]] std::string workspaceLabel(const Workspace& workspace, std::size_t displayIndex) const;
  // The workspace name, unless the pill already shows it in full. Empty means no tooltip.
  [[nodiscard]] static std::string
  workspaceTooltipText(const Workspace& workspace, const std::string& label, bool showLabel);
  [[nodiscard]] std::string activeWindowAppId() const;
  [[nodiscard]] std::string resolveIconPath(const std::string& appId);
  [[nodiscard]] float focusedPillIconSize() const noexcept;
  [[nodiscard]] float focusedPillDotSize() const noexcept;
  [[nodiscard]] float focusedPillActiveMainAxisSize(
      float textWidth, float textHeight, bool showLabel, bool hasIcon, float baseSize, float padding
  ) const noexcept;
  void buildDesktopIconIndex();
  void syncActiveWindowIcon(Renderer& renderer, Item& item);
  [[nodiscard]] bool shouldShowWorkspaceLabel(const Workspace& workspace, std::string_view label) const noexcept;
  [[nodiscard]] bool isMinimal() const noexcept { return m_style == WorkspacesStyle::Minimal; }
  [[nodiscard]] bool isFocusHint() const noexcept { return m_style == WorkspacesStyle::FocusHint; }
  // FocusHint is the only style that draws the focused app icon.
  [[nodiscard]] bool showsActiveIcon() const noexcept { return isFocusHint() && m_showIcons; }
  [[nodiscard]] bool isWorkspaceHidden(const Workspace& workspace) const noexcept;
  void syncWidgetVisibility(bool showWidget);
  void recalculateItemMetrics(Renderer& renderer, Item& item, const Workspace& workspace, std::size_t displayIndex);
  void ensureItemLabel(Renderer& renderer, Item& item, const Workspace& workspace);
  void syncItemTooltip(Item& item, const Workspace& workspace);
  void setWorkspaceClickHandler(InputArea& area, wl_output* output, const Workspace& workspace);
  void applyItemVisualStyle(Item& item);
  void updateHoverOverlay();
  [[nodiscard]] bool shouldHoldPreviousVisualWorkspace(
      const Workspace& previousVisualWorkspace, const Workspace& currentWorkspace
  ) const noexcept;
  [[nodiscard]] bool releaseHeldVisualStyles();

  struct WorkspaceState {
    Workspace workspace;
    wl_output* output = nullptr;
  };

  struct Item {
    InputArea* area = nullptr;
    Box* indicator = nullptr;
    Label* text = nullptr;
    Image* icon = nullptr;
    Workspace workspace;
    Workspace visualWorkspace;
    wl_output* output = nullptr;
    std::string key;
    std::string label;
    std::string tooltip;
    std::string iconPath;
    bool showLabel = false;
    bool showIcon = false;
    bool active = false;
    bool exiting = false;
    bool releaseVisualAfterAnimation = false;
    float inactiveWidth = 0.0F;
    float activeWidth = 0.0F;
    float targetX = 0.0F;
    float targetWidth = 0.0F;
    float currentX = 0.0F;
    float currentWidth = 0.0F;
    float targetOpacity = 1.0F;
    float currentOpacity = 1.0F;
    // One spring per value, so an interrupted item keeps its own speed. The velocities start the springs of an item
    // that a rebuild recreated mid-travel.
    AnimationManager::Id widthAnim = 0;
    AnimationManager::Id opacityAnim = 0;
    float widthVelocity = 0.0F;
    float opacityVelocity = 0.0F;
  };

  // Main-axis capsule edges for a slide `progress` of the way from item `from` to item `to`: the capsule is that
  // fraction of the way between its two rest places, and each dot widens by its closeness to the slide position, so
  // dots and capsule share one driver and land on the compositor's frame.
  struct LensSpan {
    float start = 0.0F;
    float end = 0.0F;
    float opacity = 1.0F;
  };
  [[nodiscard]] static LensSpan
  layoutSlide(std::vector<Item>& items, std::size_t from, std::size_t to, double progress, float gap);
  static void flowItems(std::vector<Item>& items, float gap);

  // The slide the capsule follows. `span` is the capsule without stretch; `trailStart` and `trailEnd` follow its two
  // edges on the trail spring, so the edge behind the motion lags and widens the capsule (P1).
  struct SlideFollow {
    WorkspaceSlide slide;
    LensSpan span;
    float trailStart = 0.0F;
    float trailEnd = 0.0F;
  };

  struct ItemSnapshot {
    std::string key;
    Workspace workspace;
    wl_output* output = nullptr;
    std::string label;
    bool showLabel = false;
    float width = 0.0F;
    float opacity = 1.0F;
    float widthVelocity = 0.0F;
    float opacityVelocity = 0.0F;
  };

  [[nodiscard]] bool workspaceUsesFocusedStyle(const Workspace& workspace, wl_output* output) const;
  [[nodiscard]] ColorSpec workspaceFillColor(const Workspace& workspace, wl_output* output) const;
  [[nodiscard]] ColorSpec workspaceTextColor(const Workspace& workspace, wl_output* output) const;
  [[nodiscard]] static ColorRole onRoleForFill(ColorRole fill);
  [[nodiscard]] static ColorSpec readableColorForFill(const ColorSpec& fill);

  CompositorPlatform& m_platform;
  ConfigService& m_configService;
  wl_output* m_output = nullptr;
  WorkspacesLabelSource m_labelSource = WorkspacesLabelSource::Id;
  bool m_showLabels = true;
  std::size_t m_maxLabelChars = 1;
  bool m_labelsOnlyWhenOccupied = false;
  bool m_showIcons = true;
  bool m_hideWhenEmpty = false;
  bool m_showAllOutputs = false;
  float m_pillScale = 1.0F;
  float m_activePillSize = 2.2F;
  float m_inactivePillSize = 1.0F;
  WorkspacesStyle m_style = WorkspacesStyle::Regular;
  bool m_focusedOutputOnly = false;
  bool m_islandDots = false;
  bool m_besideDock = false;
  LensTrack m_lens; // islandDots: the current-workspace capsule, travels per P1
  // Set while the capsule follows the compositor's slide; empty while it travels on its own springs.
  std::optional<SlideFollow> m_slideFollow;
  Signal<>::ScopedConnection m_slideConn;
  bool m_changeColorOnHover = true;
  wl_output* m_lastFocusedOutput = nullptr;
  std::string m_cachedActiveWindowAppId;
  IconResolver m_iconResolver;
  std::unordered_map<std::string, std::string> m_appIcons;
  std::uint64_t m_desktopEntriesVersion = 0;
  Node* m_container = nullptr;
  Node* m_strip = nullptr; // holds the pills; wider than the container when more dots exist than show
  std::vector<WorkspaceState> m_cachedState;
  std::vector<Item> m_items;
  std::vector<ItemSnapshot> m_rebuildSnapshot;
  bool m_resized = false; // the strip's length moved: a layout follows when it comes to rest
  bool m_rebuildPending = true;
  bool m_iconColorizeRefreshPending = false;
  std::uint64_t m_textMetricsGeneration = 0;
  Signal<>::ScopedConnection m_appIconColorizeConn;

  float m_gap = 0.0F;
  float m_indicatorHeight = 0.0F;
  Box* m_hoverOverlay = nullptr;
  float m_hoverProgress = 0.0F;
  InputArea* m_hoveredArea = nullptr;
  bool m_isVertical = false;

  AnimationManager::Id m_trailStartId = 0;
  AnimationManager::Id m_trailEndId = 0;
  ColorSpec m_focusedColor = colorSpecFromRole(ColorRole::Accent);
  ColorSpec m_occupiedColor = colorSpecFromRole(ColorRole::Accent);
  ColorSpec m_emptyColor = colorSpecFromRole(ColorRole::Accent);
  ColorSpec m_urgentColor = colorSpecFromRole(ColorRole::Danger);
};
