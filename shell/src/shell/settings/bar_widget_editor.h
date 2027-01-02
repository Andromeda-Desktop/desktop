#pragma once

#include "bar/bar_settings.h"
#include "shell/settings/settings_registry.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class Button;
class ConfigService;
class Flex;
class InputArea;
class Node;

namespace settings {

  class SettingsControlFactory;

  struct BarWidgetEditorContext {
    const Config& config;
    ConfigService* configService = nullptr;
    float scale = 1.0F;
    bool showAdvanced = false;
    std::vector<SelectOption> batteryDeviceOptions;
    std::string& editingWidgetName;
    std::string& editingCapsuleGroupId;
    std::string& pendingDeleteWidgetSettingPath;
    std::string& renamingWidgetName;
    std::function<std::unique_ptr<Node>(const GestureActionSetting&, const std::string&, std::vector<std::string>)>
        makeGestureActionRow;
    std::string& pendingGestureKey;
    std::string& pendingGestureVerb;
    std::string& actionsExpandedFor;
    std::vector<GestureActionOption> actionCatalog;

    std::function<void()> requestRebuild;
    std::function<void()> resetContentScroll;
    std::function<void(Node*)> setScrollTarget;
    std::function<void(InputArea*)> focusArea;
    std::function<void(const std::vector<std::string>&)> openWidgetAddPopup;
    std::function<void(std::vector<std::string>, ConfigOverrideValue)> setOverride;
    std::function<void(std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>)> setOverrides;
    std::function<void(std::vector<std::string>)> clearOverride;
    std::function<void(std::vector<std::vector<std::string>>)> clearOverrides;
    // Reverts a lane and the capsule groups it holds to the config file.
    std::function<void(std::vector<std::string>)> resetBarLane;
    std::function<void(std::string, std::string, std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>)>
        renameWidgetInstance;
    std::function<void()> closeHostedEditor;
    // Shows a destructive alert (title, body, action label); the action runs only on confirm.
    std::function<void(std::string, std::string, std::string, std::function<void()>)> confirmDelete;
    std::function<void(std::vector<std::string> laneListPath, std::string widgetName)> openWidgetInspector;
    std::function<void(std::vector<std::string> laneListPath, std::string groupId)> openCapsuleGroupInspector;
    std::function<std::unique_ptr<Button>(const std::vector<std::string>&)> makeResetButton;
    // Reset-styled button (with the usual confirm step) that runs `action` instead of a plain clear.
    std::function<std::unique_ptr<Button>(const std::vector<std::string>&, std::function<void()>)>
        makeResetActionButton;
    std::function<void(Flex&, const SettingEntry&, std::unique_ptr<Node>)> makeRow;
    std::function<std::unique_ptr<Node>(bool, std::vector<std::string>, std::optional<bool> clearWhenValue)> makeToggle;
    std::function<std::unique_ptr<Node>(const SelectSetting&, std::vector<std::string>)> makeSelect;
    std::function<std::unique_ptr<Node>(double, double, double, double, std::vector<std::string>, bool)> makeSlider;
    std::function<std::unique_ptr<Node>(const StepperSetting&, std::vector<std::string>)> makeStepper;
    std::function<std::unique_ptr<Node>(const std::string&, const std::string&, std::vector<std::string>)> makeText;
    std::function<std::unique_ptr<Node>(const ColorSpecPickerSetting&, std::vector<std::string>)> makeColorSpecPicker;
    std::function<void(Flex&, const SettingEntry&, const ListSetting&)> makeListBlock;
    std::function<void(Flex&, const SettingEntry&, const StringMapSetting&)> makeStringMapBlock;
    bool supportsTaskbarWorkspaceGrouping = true;
  };

  [[nodiscard]] bool isBarWidgetListPath(const std::vector<std::string>& path);
  [[nodiscard]] bool isFirstBarWidgetListPath(const std::vector<std::string>& path);

  // Where the lane at `lanePath` sits on screen: Left, Center, Right, or Top, Center, Bottom on a vertical bar.
  [[nodiscard]] std::string barLaneLabel(const Config& cfg, const std::vector<std::string>& lanePath);

  // Whether the lane is a screen's that still follows the bar's.
  [[nodiscard]] bool barLaneInherited(const Config& cfg, const std::vector<std::string>& lanePath);

  // The group `groupId` of the bar a lane stands in.
  [[nodiscard]] std::optional<BarCapsuleGroupStyle>
  barLaneGroup(const Config& cfg, const std::vector<std::string>& lanePath, std::string_view groupId);

  // Moves entry `index` of lane `from` (0 to 2) to before `at` of lane `to`, as a drag in the lane lists does.
  // `firstLanePath` is the first lane's.
  void moveBarLaneEntry(
      const BarWidgetEditorContext& ctx, const std::vector<std::string>& firstLanePath, std::size_t from,
      std::size_t index, std::size_t to, std::size_t at
  );

  // Adds one titled card per lane to `content`; returns the added section.
  Flex* addBarWidgetLaneEditor(Flex& content, const SettingEntry& entry, const BarWidgetEditorContext& ctx);

  // Builds a BarWidgetEditorContext whose control factories delegate to `factory`. The returned
  // context references `factory` and `factory.context()`, so `factory` must outlive it.
  [[nodiscard]] BarWidgetEditorContext makeBarWidgetEditorContext(SettingsControlFactory& factory);

  // Builds the bar-widget settings inspector for `ctx.editingWidgetName` into `body`. `laneListPath`
  // is the first-lane bar-widget list path (e.g. {"bar", name, "start"}) used to resolve lane moves.
  void
  buildWidgetInspectorBody(Flex& body, const std::vector<std::string>& laneListPath, const BarWidgetEditorContext& ctx);
  // Builds the capsule-group style editor for `ctx.editingCapsuleGroupId` into `body`. `laneListPath`
  // identifies the owning bar (path[1]).
  void
  buildCapsuleGroupBody(Flex& body, const std::vector<std::string>& laneListPath, const BarWidgetEditorContext& ctx);

} // namespace settings
