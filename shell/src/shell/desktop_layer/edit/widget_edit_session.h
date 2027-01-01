#pragma once

#include "config/config_types.h"
#include "widgets/placed_widgets.h"
#include "render/core/image_file_loader.h"
#include "shell/desktop_layer/edit/tidy_up.h"
#include "widgets/widget_grid.h"
#include "shell/desktop/widget_layout.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace desktop_edit {

  using SavedWidgets = std::vector<GridWidgetState>;
  // The wallpaper of each output, by connector.
  using Pictures = std::vector<std::pair<std::string, std::string>>;

  // What one step of undo or redo brings back.
  struct Step {
    SavedWidgets widgets;
    Pictures pictures = {};

    bool operator==(const Step&) const = default;
  };
  inline constexpr std::size_t kMaxUndo = 50;

  enum class Direction : std::uint8_t { Left, Right, Up, Down };
  enum class PanelKind : std::uint8_t { Popover, Crop, Style };
  enum class NoticeKind : std::uint8_t { ReadOnly, SaveFailed };

  struct Point {
    float x = 0.0F;
    float y = 0.0F;

    bool operator==(const Point&) const = default;
  };

  struct DropPlace {
    std::string screen;
    desktop_widgets::WidgetBox box;
    // The upright and the level line that the box lies on.
    std::optional<float> guideX = std::nullopt;
    std::optional<float> guideY = std::nullopt;

    bool operator==(const DropPlace&) const = default;
  };

  struct DragExisting {
    std::string id;
    std::string originScreen;
    desktop_widgets::WidgetBox originBox;

    bool operator==(const DragExisting&) const = default;
  };

  struct DragNew {
    GridWidgetState templateWidget;
    desktop_widgets::WidgetExtent size;

    bool operator==(const DragNew&) const = default;
  };

  // The handle at a widget's bottom right corner; its top left stays.
  struct DragSize {
    std::string id;
    std::string originScreen;
    desktop_widgets::WidgetBox originBox;

    bool operator==(const DragSize&) const = default;
  };

  using DragSource = std::variant<DragExisting, DragNew, DragSize>;

  struct Closed {
    bool operator==(const Closed&) const = default;
  };

  struct Resting {
    std::optional<std::string> selected = std::nullopt;

    bool operator==(const Resting&) const = default;
  };

  struct Dragging {
    DragSource source;
    // From the widget's middle, or for a DragSize its bottom right corner, to where the pointer took it, in logical px.
    Point grab;
    std::string pointerScreen;
    Point pointer;
    std::optional<DropPlace> drop = std::nullopt;

    bool operator==(const Dragging&) const = default;
  };

  struct Choosing {
    std::string id;

    bool operator==(const Choosing&) const = default;
  };

  struct Cropping {
    std::string id;

    bool operator==(const Cropping&) const = default;
  };

  struct Styling {
    std::string id;
    // The setting that is changing now, as while its slider moves: its changes are one undo step, saved at its end.
    std::optional<std::string> run = std::nullopt;

    bool operator==(const Styling&) const = default;
  };

  using Mode = std::variant<Closed, Resting, Dragging, Choosing, Cropping, Styling>;

  struct State {
    Mode mode = Closed{};
    std::vector<Step> undo;
    std::vector<Step> redo = {};
    Pictures pictures = {};
    // What Dress changes now, as while its slider moves: its changes are one undo step, saved at its end.
    std::optional<std::string> run = std::nullopt;

    bool operator==(const State&) const = default;
  };

  struct Enter {
    Pictures pictures = {};
  };
  struct Done {};
  struct Escape {};
  struct ScreenLocked {};
  struct Select {
    std::optional<std::string> id = std::nullopt;
  };
  struct Tab {
    bool backwards = false;
  };
  struct ArrowMove {
    Direction direction = Direction::Right;
    // kFarStep instead of kArrowStep.
    bool far = false;
  };
  // In logical px before the UI scale.
  inline constexpr float kArrowStep = 8.0F;
  inline constexpr float kFarStep = 40.0F;
  // How near a line has to be to draw what is dragged to it.
  inline constexpr float kGuideReach = 6.0F;
  inline constexpr float kGuideMargin = 24.0F;
  struct BeginDragExisting {
    std::string id;
    std::string screen;
    float x = 0.0F;
    float y = 0.0F;
  };
  struct BeginDragNew {
    GridWidgetState widget;
    desktop_widgets::WidgetExtent size;
    std::string screen;
    float x = 0.0F;
    float y = 0.0F;
  };
  struct BeginDragSize {
    std::string id;
    float x = 0.0F;
    float y = 0.0F;
  };
  struct DragMove {
    std::string screen;
    float x = 0.0F;
    float y = 0.0F;
    // No line draws it, as while Alt is held.
    bool loose = false;
  };
  struct DragEnd {};
  struct DragCancel {};
  struct OpenPopover {
    std::string id;
  };
  struct OpenCrop {
    std::string id;
  };
  struct OpenStyle {
    std::string id;
  };
  // About the widget's middle.
  struct Resize {
    std::string id;
    desktop_widgets::WidgetExtent size;
  };
  struct Remove {
    std::string id;
  };
  struct CommitSettings {
    std::string id;
    std::unordered_map<std::string, WidgetSettingValue> settings;
  };
  // Settings that show at once while the style panel stays open. `key` names the one that changed, and `last` ends
  // its run of changes.
  struct AdjustSettings {
    std::string id;
    std::unordered_map<std::string, WidgetSettingValue> settings;
    std::string key;
    bool last = true;
  };
  // Settings from the editor's own tools, with no panel open. `run` names what a held slider changes, until Settled;
  // empty: a step of its own. `joins`: a part of the step before, which made the widget.
  struct Dress {
    std::string id;
    std::unordered_map<std::string, WidgetSettingValue> settings;
    std::string run = {};
    bool joins = false;
  };
  struct Settled {};
  struct Hang {
    Pictures pictures;
  };
  struct Undo {};
  struct Redo {};
  struct TidyUp {
    std::string screen;
    LumaGrid luma;
    std::optional<SubjectMask> subject = std::nullopt;
  };
  struct WidgetRemovedByPlugin {
    std::string id;
  };
  struct ConfigReload {
    SavedWidgets widgets;
    std::int32_t schemaVersion = kDesktopWidgetsSchemaVersion;
  };
  struct SaveFailed {
    std::string reason;
  };
  struct ScreenRemoved {
    std::string screen;
  };
  struct ScreensChanged {};
  struct WidgetAdded {
    std::string id;
  };

  using Event = std::variant<
      Enter, Done, Escape, ScreenLocked, Select, Tab, ArrowMove, BeginDragExisting, BeginDragNew, BeginDragSize,
      DragMove, DragEnd, DragCancel, OpenPopover, OpenCrop, OpenStyle, Resize, Remove, CommitSettings, AdjustSettings, Dress, Settled, Hang,
      Undo, Redo, TidyUp,
      WidgetRemovedByPlugin, ConfigReload, SaveFailed, ScreenRemoved, ScreensChanged, WidgetAdded>;

  struct MoveWidget {
    std::string id;
    std::string screen;
    float x = 0.0F;
    float y = 0.0F;
  };
  struct ResizeWidget {
    std::string id;
    desktop_widgets::WidgetBox box;
  };
  struct AddWidget {
    GridWidgetState widget;
    std::string screen;
    desktop_widgets::WidgetExtent size;
    float x = 0.0F;
    float y = 0.0F;
  };
  struct RemoveWidget {
    std::string id;
  };
  struct UpdateWidget {
    std::string id;
    std::string type;
    bool enabled = true;
    std::unordered_map<std::string, WidgetSettingValue> settings;
  };
  struct ApplyPlaces {
    std::string screen;
    std::vector<desktop_widgets::WidgetPlace> places;
  };
  struct RestoreLayout {
    SavedWidgets widgets;
    std::int32_t schemaVersion = kDesktopWidgetsSchemaVersion;
  };
  struct HangPictures {
    Pictures pictures;
  };
  struct MoveLive {
    std::optional<std::string> id;
    std::string screen;
    float x = 0.0F;
    float y = 0.0F;
  };
  struct SizeLive {
    std::string id;
    desktop_widgets::WidgetBox box;
  };
  struct ReturnLive {
    std::string id;
  };
  struct CancelPreview {};
  struct OpenPanel {
    PanelKind kind = PanelKind::Popover;
    std::string id;
  };
  struct ClosePanel {
    PanelKind kind = PanelKind::Popover;
    std::string id;
  };
  struct Save {};
  struct Notice {
    NoticeKind kind = NoticeKind::ReadOnly;
    std::string detail;
  };
  struct End {};

  using Effect = std::variant<
      MoveWidget, ResizeWidget, AddWidget, RemoveWidget, UpdateWidget, ApplyPlaces, RestoreLayout, HangPictures,
      MoveLive, SizeLive, ReturnLive, CancelPreview, OpenPanel, ClosePanel, Save, Notice, End>;

  struct Transition {
    State state;
    std::vector<Effect> effects;
  };

  // Pure: reads `layout` without mutating it; the caller applies the returned effects in order.
  [[nodiscard]] Transition transition(State state, const desktop_widgets::WidgetLayout& layout, const Event& event);

} // namespace desktop_edit
