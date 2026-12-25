#include "shell/settings/bar_widget_editor.h"

#include "config/config_service.h"
#include "config/config_types.h"
#include "config/schema/config_schema.h"
#include "config/schema/engine.h"
#include "config/schema/ranges.h"
#include "core/input/cursor_shape.h"
#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "render/scene/hover_tracker.h"
#include "render/scene/node.h"
#include "shell/bar/widget_gesture.h"
#include "shell/bar/widget_gesture_defaults.h"
#include "shell/settings/color_spec_picker.h"
#include "shell/settings/path_browse.h"
#include "shell/settings/settings_content.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/live_activity/stats_pick.h"
#include "ui/controls/reorder_controller.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "shell/settings/widget_settings_registry.h"
#include "ui/builders.h"
#include "ui/dialogs/file_dialog.h"
#include "ui/dialogs/glyph_picker_dialog.h"
#include "ui/hover_fade.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace settings {

  // Defined in settings_content_common.cpp (header not included here to avoid a makeLabel overload clash).
  [[nodiscard]] std::string formatSliderValue(double value, bool integerValue);
  [[nodiscard]] std::optional<double> parseDoubleInput(std::string_view text);
  void addSettingsRowSeparators(Flex& body, float scale);

  namespace {

    constexpr std::string_view kLaneKeys[] = {"start", "center", "end"};

    struct LaneWidgetDragState {
      bool active = false;
      bool moved = false;
      float startLocalX = 0.0F;
      float startLocalY = 0.0F;
      float lastLocalX = 0.0F;
      float lastLocalY = 0.0F;
      std::optional<std::size_t> targetZoneIndex;
      std::optional<std::size_t> targetInsertionIndex;
      // Set when hovering over the middle of another loose widget: dropping forms a new group with it.
      std::optional<std::size_t> combineZoneIndex;
      std::optional<std::size_t> combineItemIndex;
      // The card currently highlighted as a combine target (so it can be reset).
      std::optional<std::size_t> highlightZoneIndex;
      std::optional<std::size_t> highlightItemIndex;
    };

    // A drop zone is either a bar lane (entries = widget refs / group tokens) or a group's member list.
    // Both lanes and group containers register as zones so widgets can be dragged into and out of groups.
    struct DropZone {
      bool isGroup = false;
      std::vector<std::string> lanePath; // when !isGroup
      std::string groupId;               // when isGroup
      std::vector<std::string> items;    // lane entries or group members (snapshot)
      Flex* container = nullptr;
      Box* indicator = nullptr;
      std::shared_ptr<std::vector<Flex*>> itemNodes;
    };

    std::unique_ptr<Label> makeLabel(
        std::string_view text, float fontSize, const ColorSpec& color, FontWeight fontWeight = FontWeight::Normal
    ) {
      return ui::label({
          .text = std::string(text),
          .fontSize = fontSize,
          .fontWeight = fontWeight,
          .color = color,
      });
    }

    std::unique_ptr<Glyph> makeGlyph(std::string_view name, float glyphSize, const ColorSpec& color) {
      return ui::glyph({
          .glyph = std::string(name),
          .glyphSize = glyphSize,
          .color = color,
      });
    }

    std::unique_ptr<Node> makeMiniSectionHeader(std::string_view title, float scale, bool withSeparator = true) {
      auto header = ui::column({
          .align = FlexAlign::Stretch,
          .gap = Style::spaceXs * scale,
          .configure = [scale](Flex& flex) { flex.setPadding(Style::spaceSm * scale, 0.0F, 0.0F, 0.0F); },
      });
      if (withSeparator) {
        header->addChild(ui::separator());
      }
      header->addChild(
          makeLabel(title, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::AccentText), FontWeight::Bold)
      );
      return header;
    }

    // One row per bindable gesture: a picker over Default / Disabled / every command / a free-form
    // shell command, plus an argument field when the choice takes one.
    // One row per bindable gesture, built by the shared factory so this matches every other
    // gesture-binding surface.
    void addGestureActionRows(
        Flex& panel, const BarWidgetEditorContext& ctx, const SettingEntry& entry,
        const WidgetSettingStringMap& defaults, const WidgetSettingStringMap& configured,
        noctalia::bar::GestureMask reserved
    ) {
      for (const auto gesture : noctalia::bar::allGestures()) {
        if (reserved.contains(gesture)) {
          continue;
        }
        const std::string key(noctalia::bar::gestureConfigKey(gesture));
        std::vector<std::string> path = entry.path;
        path.push_back(key);

        const auto configuredIt = configured.find(key);
        const auto defaultIt = defaults.find(key);

        SettingEntry rowEntry = entry;
        rowEntry.path = path;
        rowEntry.title = i18n::tr(noctalia::bar::gestureLabelKey(gesture));
        rowEntry.subtitle.clear();

        GestureActionSetting setting{
            .gestureKey = key,
            .configured = configuredIt != configured.end() ? configuredIt->second : std::string{},
            .defaultAction = defaultIt != defaults.end() ? defaultIt->second : std::string{},
        };
        ctx.makeRow(panel, rowEntry, ctx.makeGestureActionRow(setting, rowEntry.title, path));
      }
    }

    std::unique_ptr<Node> makePathBrowseControl(
        const BarWidgetEditorContext& ctx, std::vector<std::string> path, const std::string& currentValue,
        std::string glyph, FileDialogOptions options, PathBrowseKind kind, std::string dialogStartValue = {}
    ) {
      if (dialogStartValue.empty()) {
        dialogStartValue = currentValue;
      }

      auto textNode = ctx.makeText(currentValue, {}, path);
      return ui::row(
          {
              .align = FlexAlign::Center,
              .gap = Style::spaceSm * ctx.scale,
          },
          std::move(textNode),
          ui::button({
              .glyph = std::move(glyph),
              .glyphSize = Style::fontSizeBody * ctx.scale,
              .variant = ButtonVariant::Default,
              .minWidth = Style::controlHeight * ctx.scale,
              .minHeight = Style::controlHeight * ctx.scale,
              .paddingV = Style::spaceXs * ctx.scale,
              .paddingH = Style::spaceSm * ctx.scale,
              .radius = Style::scaledRadiusMd(ctx.scale),
              .onClick = [setOverride = ctx.setOverride, requestRebuild = ctx.requestRebuild, path = std::move(path),
                          options = std::move(options), kind, dialogStartValue = std::move(dialogStartValue)] {
                FileDialogOptions dialogOptions = options;
                applyPathDialogStartValue(dialogOptions, dialogStartValue, kind);
                (void)FileDialog::open(
                    std::move(dialogOptions),
                    [setOverride, requestRebuild, path](std::optional<std::filesystem::path> picked) {
                      if (!picked.has_value()) {
                        return;
                      }
                      setOverride(path, picked->string());
                      if (requestRebuild) {
                        requestRebuild();
                      }
                    }
                );
              },
          })
      );
    }

    std::string pathKey(const std::vector<std::string>& path) {
      std::string out;
      for (const auto& part : path) {
        if (!out.empty()) {
          out.push_back('.');
        }
        out += part;
      }
      return out;
    }

    std::vector<std::string> pathWithLastSegment(std::vector<std::string> path, std::string segment) {
      if (!path.empty()) {
        path.back() = std::move(segment);
      }
      return path;
    }

    std::vector<std::string> barWidgetItemsForPath(const Config& cfg, const std::vector<std::string>& path) {
      if (!isBarWidgetListPath(path) || path.size() < 3) {
        return {};
      }

      const auto* bar = findBar(cfg, path[1]);
      if (bar == nullptr) {
        return {};
      }

      const auto& lane = path.back();
      if (path.size() >= 5 && path[2] == "monitor") {
        const auto* ovr = findMonitorOverride(*bar, path[3]);
        if (ovr != nullptr) {
          if (lane == "start") {
            return ovr->startWidgets.value_or(bar->startWidgets);
          }
          if (lane == "center") {
            return ovr->centerWidgets.value_or(bar->centerWidgets);
          }
          if (lane == "end") {
            return ovr->endWidgets.value_or(bar->endWidgets);
          }
        }
      }

      if (lane == "start") {
        return bar->startWidgets;
      }
      if (lane == "center") {
        return bar->centerWidgets;
      }
      if (lane == "end") {
        return bar->endWidgets;
      }
      return {};
    }

    bool isMonitorWidgetListPath(const std::vector<std::string>& path) {
      return isBarWidgetListPath(path) && path.size() >= 5 && path[2] == "monitor";
    }

    bool monitorWidgetListHasExplicitValue(const Config& cfg, const std::vector<std::string>& path) {
      if (!isMonitorWidgetListPath(path)) {
        return true;
      }

      const auto* bar = findBar(cfg, path[1]);
      if (bar == nullptr) {
        return true;
      }
      const auto* ovr = findMonitorOverride(*bar, path[3]);
      if (ovr == nullptr) {
        return false;
      }

      const auto& lane = path.back();
      if (lane == "start") {
        return ovr->startWidgets.has_value();
      }
      if (lane == "center") {
        return ovr->centerWidgets.has_value();
      }
      if (lane == "end") {
        return ovr->endWidgets.has_value();
      }
      return true;
    }

    void collectWidgetReferenceNames(const std::vector<std::string>& widgets, std::unordered_set<std::string>& seen) {
      for (const auto& widget : widgets) {
        seen.insert(widget);
      }
    }

    bool widgetReferenceNameExists(const Config& cfg, std::string_view name) {
      const std::string key(name);
      if (isBuiltInWidgetType(name) || cfg.widgets.contains(key)) {
        return true;
      }

      std::unordered_set<std::string> seen;
      for (const auto& bar : cfg.bars) {
        collectWidgetReferenceNames(bar.startWidgets, seen);
        collectWidgetReferenceNames(bar.centerWidgets, seen);
        collectWidgetReferenceNames(bar.endWidgets, seen);
        for (const auto& ovr : bar.monitorOverrides) {
          if (ovr.startWidgets.has_value()) {
            collectWidgetReferenceNames(*ovr.startWidgets, seen);
          }
          if (ovr.centerWidgets.has_value()) {
            collectWidgetReferenceNames(*ovr.centerWidgets, seen);
          }
          if (ovr.endWidgets.has_value()) {
            collectWidgetReferenceNames(*ovr.endWidgets, seen);
          }
        }
      }
      return seen.contains(key);
    }

    bool removeWidgetReference(std::vector<std::string>& items, std::string_view widgetName) {
      const auto oldSize = items.size();
      const std::string key(widgetName);
      std::erase(items, key);
      return items.size() != oldSize;
    }

    void appendReferenceRemoval(
        std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>& overrides, std::vector<std::string> path,
        std::vector<std::string> items, std::string_view widgetName
    ) {
      if (removeWidgetReference(items, widgetName)) {
        overrides.emplace_back(std::move(path), std::move(items));
      }
    }

    std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>
    widgetReferenceRemovalOverrides(const Config& cfg, std::string_view widgetName) {
      std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> overrides;
      for (const auto& bar : cfg.bars) {
        appendReferenceRemoval(overrides, {"bar", bar.name, "start"}, bar.startWidgets, widgetName);
        appendReferenceRemoval(overrides, {"bar", bar.name, "center"}, bar.centerWidgets, widgetName);
        appendReferenceRemoval(overrides, {"bar", bar.name, "end"}, bar.endWidgets, widgetName);

        for (const auto& ovr : bar.monitorOverrides) {
          const std::vector<std::string> prefix = {"bar", bar.name, "monitor", ovr.match};
          if (ovr.startWidgets.has_value()) {
            appendReferenceRemoval(
                overrides, {prefix[0], prefix[1], prefix[2], prefix[3], "start"}, *ovr.startWidgets, widgetName
            );
          }
          if (ovr.centerWidgets.has_value()) {
            appendReferenceRemoval(
                overrides, {prefix[0], prefix[1], prefix[2], prefix[3], "center"}, *ovr.centerWidgets, widgetName
            );
          }
          if (ovr.endWidgets.has_value()) {
            appendReferenceRemoval(
                overrides, {prefix[0], prefix[1], prefix[2], prefix[3], "end"}, *ovr.endWidgets, widgetName
            );
          }
        }
      }
      return overrides;
    }

    std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>
    widgetReferenceRenameOverrides(const Config& cfg, std::string_view oldName, std::string_view newName) {
      std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> overrides;
      for (const auto& bar : cfg.bars) {
        auto appendRename = [&](std::vector<std::string> path, std::vector<std::string> items) {
          bool changed = false;
          for (auto& item : items) {
            if (item == oldName) {
              item = std::string(newName);
              changed = true;
            }
          }
          if (changed) {
            overrides.emplace_back(std::move(path), std::move(items));
          }
        };

        appendRename({"bar", bar.name, "start"}, bar.startWidgets);
        appendRename({"bar", bar.name, "center"}, bar.centerWidgets);
        appendRename({"bar", bar.name, "end"}, bar.endWidgets);

        for (const auto& ovr : bar.monitorOverrides) {
          const std::vector<std::string> prefix = {"bar", bar.name, "monitor", ovr.match};
          if (ovr.startWidgets.has_value()) {
            appendRename({prefix[0], prefix[1], prefix[2], prefix[3], "start"}, *ovr.startWidgets);
          }
          if (ovr.centerWidgets.has_value()) {
            appendRename({prefix[0], prefix[1], prefix[2], prefix[3], "center"}, *ovr.centerWidgets);
          }
          if (ovr.endWidgets.has_value()) {
            appendRename({prefix[0], prefix[1], prefix[2], prefix[3], "end"}, *ovr.endWidgets);
          }
        }
      }
      return overrides;
    }

    bool isNamedWidgetInstance(const Config& cfg, std::string_view widgetName) {
      return cfg.widgets.contains(std::string(widgetName)) && !isBuiltInWidgetType(widgetName);
    }

    bool isGuiManagedNamedWidgetInstance(const BarWidgetEditorContext& ctx, std::string_view widgetName) {
      return isNamedWidgetInstance(ctx.config, widgetName)
          && ctx.configService != nullptr
          && ctx.configService->hasOverride({"widget", std::string(widgetName)});
    }

    bool widgetHasPlacementAfterLaneEdit(
        const Config& cfg, const std::vector<std::string>& editedLanePath,
        const std::vector<std::string>& editedLaneItems, std::string_view widgetName
    ) {
      const auto editedItems = [&](const std::vector<std::string>& path,
                                   const std::vector<std::string>& items) -> const std::vector<std::string>& {
        return path == editedLanePath ? editedLaneItems : items;
      };
      const auto scopeContains = [&](const std::vector<std::string>& start, const std::vector<std::string>& center,
                                     const std::vector<std::string>& end,
                                     const std::vector<BarCapsuleGroupStyle>& groups) {
        if (std::ranges::contains(start, widgetName)
            || std::ranges::contains(center, widgetName)
            || std::ranges::contains(end, widgetName)) {
          return true;
        }
        return std::ranges::any_of(groups, [&](const auto& group) {
          if (!std::ranges::contains(group.members, widgetName)) {
            return false;
          }
          const std::string token = makeCapsuleGroupToken(group.id);
          return std::ranges::contains(start, token)
              || std::ranges::contains(center, token)
              || std::ranges::contains(end, token);
        });
      };

      for (const auto& bar : cfg.bars) {
        const std::vector<std::string>& baseStart = editedItems({"bar", bar.name, "start"}, bar.startWidgets);
        const std::vector<std::string>& baseCenter = editedItems({"bar", bar.name, "center"}, bar.centerWidgets);
        const std::vector<std::string>& baseEnd = editedItems({"bar", bar.name, "end"}, bar.endWidgets);
        if (scopeContains(baseStart, baseCenter, baseEnd, bar.widgetCapsuleGroups)) {
          return true;
        }

        for (const auto& ovr : bar.monitorOverrides) {
          const std::vector<std::string>& monitorStart = ovr.startWidgets.has_value()
              ? editedItems({"bar", bar.name, "monitor", ovr.match, "start"}, *ovr.startWidgets)
              : baseStart;
          const std::vector<std::string>& monitorCenter = ovr.centerWidgets.has_value()
              ? editedItems({"bar", bar.name, "monitor", ovr.match, "center"}, *ovr.centerWidgets)
              : baseCenter;
          const std::vector<std::string>& monitorEnd = ovr.endWidgets.has_value()
              ? editedItems({"bar", bar.name, "monitor", ovr.match, "end"}, *ovr.endWidgets)
              : baseEnd;
          const auto& groups = ovr.widgetCapsuleGroups.has_value() ? *ovr.widgetCapsuleGroups : bar.widgetCapsuleGroups;
          if (scopeContains(monitorStart, monitorCenter, monitorEnd, groups)) {
            return true;
          }
        }
      }
      return false;
    }

    bool isValidWidgetInstanceId(std::string_view id) {
      if (id.empty()) {
        return false;
      }
      return std::ranges::all_of(id, [&](char c) {
        const auto uc = static_cast<unsigned char>(c);
        return std::isalnum(uc) != 0 || c == '_' || c == '-';
      });
    }

    bool canRenameWidgetInstance(const Config& cfg, std::string_view oldName, std::string_view newName) {
      return isValidWidgetInstanceId(newName) && oldName != newName && !widgetReferenceNameExists(cfg, newName);
    }

    const BarConfig* barForLanePath(const Config& cfg, const std::vector<std::string>& path) {
      if (path.size() < 2 || path[0] != "bar") {
        return nullptr;
      }
      return findBar(cfg, path[1]);
    }

    const BarMonitorOverride* monitorOverrideForLanePath(const Config& cfg, const std::vector<std::string>& path) {
      if (!isMonitorWidgetListPath(path)) {
        return nullptr;
      }
      const BarConfig* bar = barForLanePath(cfg, path);
      return bar != nullptr ? findMonitorOverride(*bar, path[3]) : nullptr;
    }

    std::vector<std::string> capsuleGroupPathForLanePath(const std::vector<std::string>& lanePath) {
      if (isMonitorWidgetListPath(lanePath)) {
        return {"bar", lanePath[1], "monitor", lanePath[3], "capsule_group"};
      }
      if (lanePath.size() >= 2 && lanePath[0] == "bar") {
        return {"bar", lanePath[1], "capsule_group"};
      }
      return {};
    }

    std::vector<BarCapsuleGroupStyle>
    capsuleGroupsForLanePath(const Config& cfg, const std::vector<std::string>& lanePath) {
      const BarConfig* bar = barForLanePath(cfg, lanePath);
      if (bar == nullptr) {
        return {};
      }
      const BarMonitorOverride* ovr = monitorOverrideForLanePath(cfg, lanePath);
      if (ovr != nullptr && ovr->widgetCapsuleGroups.has_value()) {
        return *ovr->widgetCapsuleGroups;
      }
      return bar->widgetCapsuleGroups;
    }

    const BarCapsuleGroupStyle*
    findCapsuleGroupStyle(const std::vector<BarCapsuleGroupStyle>& groups, std::string_view id) {
      const auto it = std::ranges::find(groups, id, &BarCapsuleGroupStyle::id);
      return it != groups.end() ? &*it : nullptr;
    }

    // Smallest unused `g<N>` id within an owner scope's existing groups.
    std::string nextCapsuleGroupId(const std::vector<BarCapsuleGroupStyle>& groups) {
      int n = 1;
      std::string candidate = "g" + std::to_string(n);
      while (std::ranges::contains(groups, candidate, &BarCapsuleGroupStyle::id)) {
        candidate = "g" + std::to_string(++n);
      }
      return candidate;
    }

    // New group style seeded from the effective bar/monitor capsule defaults.
    BarCapsuleGroupStyle
    seedCapsuleGroupStyle(const Config& cfg, const std::vector<std::string>& lanePath, std::string id) {
      BarCapsuleGroupStyle group;
      group.id = std::move(id);
      const BarConfig* bar = barForLanePath(cfg, lanePath);
      if (bar == nullptr) {
        return group;
      }
      group.fill = colorSpecFromRole(ColorRole::Fill2);
      group.borderSpecified = false;
      group.border = std::nullopt;
      group.foreground = std::nullopt;
      group.borderWidth = Style::borderWidth;
      group.padding = Style::barCapsuleInsetSymbol;
      if (bar->widgetCapsuleRadius.has_value()) {
        group.radius = static_cast<float>(*bar->widgetCapsuleRadius);
      }
      group.opacity = 1.0F;

      const BarMonitorOverride* ovr = monitorOverrideForLanePath(cfg, lanePath);
      if (ovr == nullptr) {
        return group;
      }
      if (ovr->widgetCapsuleRadius.has_value()) {
        group.radius = static_cast<float>(std::clamp(*ovr->widgetCapsuleRadius, 0.0, 80.0));
      }
      return group;
    }

    std::size_t insertionIndexForSceneY(float sceneY, const std::vector<Flex*>& itemNodes) {
      for (std::size_t i = 0; i < itemNodes.size(); ++i) {
        const auto* item = itemNodes[i];
        if (item == nullptr) {
          continue;
        }
        float ignoredX = 0.0F;
        float itemY = 0.0F;
        Node::absolutePosition(item, ignoredX, itemY);
        if (sceneY < itemY + item->height() * 0.5F) {
          return i;
        }
      }
      return itemNodes.size();
    }

    bool insertionWouldNotMove(
        std::size_t sourceZoneIndex, std::size_t targetZoneIndex, std::size_t fromIndex, std::size_t insertionIndex
    ) {
      return sourceZoneIndex == targetZoneIndex && (insertionIndex == fromIndex || insertionIndex == fromIndex + 1);
    }

    // Innermost zone containing the point. Group zones win over the lane that encloses them.
    std::optional<std::size_t> zoneAtScenePoint(const std::vector<DropZone>& zones, float sceneX, float sceneY) {
      std::optional<std::size_t> laneHit;
      for (std::size_t i = 0; i < zones.size(); ++i) {
        const auto* container = zones[i].container;
        if (container == nullptr) {
          continue;
        }
        float zoneX = 0.0F;
        float zoneY = 0.0F;
        Node::absolutePosition(container, zoneX, zoneY);
        const bool inside = sceneX >= zoneX
            && sceneX < zoneX + container->width()
            && sceneY >= zoneY
            && sceneY < zoneY + container->height();
        if (!inside) {
          continue;
        }
        if (zones[i].isGroup) {
          return i;
        }
        laneHit = i;
      }
      return laneHit;
    }

    void hideDropIndicators(const std::vector<DropZone>& zones) {
      for (const auto& zone : zones) {
        if (zone.indicator != nullptr) {
          zone.indicator->setVisible(false);
        }
      }
    }

    // Applies a drag move from (srcZone, srcIdx) to (dstZone, insertionIndex) by writing the affected lane
    // vectors and/or the bar's capsule-group vector. Group member edits funnel through one group-vector write.
    void performZoneMove(
        const Config& cfg, const std::vector<std::string>& laneListPath, const std::vector<DropZone>& zones,
        std::size_t srcZone, std::size_t srcIdx, std::size_t dstZone, std::size_t insertionIndex,
        const std::function<void(std::vector<std::string>, ConfigOverrideValue)>& setOverride,
        const std::function<void(std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>)>& setOverrides
    ) {
      if (srcZone >= zones.size() || dstZone >= zones.size()) {
        return;
      }
      std::vector<std::string> srcItems = zones[srcZone].items;
      if (srcIdx >= srcItems.size()) {
        return;
      }
      const std::string moving = srcItems[srcIdx];
      const bool sameZone = srcZone == dstZone;
      // No nesting: a group token cannot be dropped inside a group.
      if (zones[dstZone].isGroup && isCapsuleGroupToken(moving)) {
        return;
      }
      if (sameZone && insertionWouldNotMove(srcZone, dstZone, srcIdx, insertionIndex)) {
        return;
      }

      srcItems.erase(srcItems.begin() + static_cast<std::ptrdiff_t>(srcIdx));
      std::vector<std::string> dstItems = sameZone ? srcItems : zones[dstZone].items;
      std::size_t insert = insertionIndex;
      if (sameZone && insertionIndex > srcIdx) {
        --insert;
      }
      insert = std::min(insert, dstItems.size());
      dstItems.insert(dstItems.begin() + static_cast<std::ptrdiff_t>(insert), moving);

      std::vector<BarCapsuleGroupStyle> groups = capsuleGroupsForLanePath(cfg, laneListPath);
      bool groupsTouched = false;
      // Lane edits keyed by zone index, so a later empty-group cleanup can also drop a token from a lane.
      std::vector<std::pair<std::size_t, std::vector<std::string>>> laneEdits;
      const auto setLane = [&](std::size_t zoneIndex, std::vector<std::string> items) {
        for (auto& edit : laneEdits) {
          if (edit.first == zoneIndex) {
            edit.second = std::move(items);
            return;
          }
        }
        laneEdits.emplace_back(zoneIndex, std::move(items));
      };
      const auto laneItemsFor = [&](std::size_t zoneIndex) {
        for (const auto& edit : laneEdits) {
          if (edit.first == zoneIndex) {
            return edit.second;
          }
        }
        return zones[zoneIndex].items;
      };
      const auto applyZone = [&](std::size_t zoneIndex, const std::vector<std::string>& items) {
        const DropZone& zone = zones[zoneIndex];
        if (zone.isGroup) {
          for (auto& g : groups) {
            if (g.id == zone.groupId) {
              g.members = items;
              break;
            }
          }
          groupsTouched = true;
        } else {
          setLane(zoneIndex, items);
        }
      };
      if (sameZone) {
        applyZone(srcZone, dstItems);
      } else {
        applyZone(srcZone, srcItems);
        applyZone(dstZone, dstItems);
      }

      // Dragging the last member out empties a group: drop it and its lane token.
      if (groupsTouched) {
        for (const auto& g : groups) {
          if (!g.members.empty()) {
            continue;
          }
          const std::string token = makeCapsuleGroupToken(g.id);
          for (std::size_t zi = 0; zi < zones.size(); ++zi) {
            if (zones[zi].isGroup) {
              continue;
            }
            std::vector<std::string> items = laneItemsFor(zi);
            const auto it = std::ranges::find(items, token);
            if (it != items.end()) {
              items.erase(it);
              setLane(zi, std::move(items));
            }
          }
        }
        std::vector<BarCapsuleGroupStyle> kept;
        for (auto& g : groups) {
          if (!g.members.empty()) {
            kept.push_back(std::move(g));
          }
        }
        groups.swap(kept);
      }

      std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> batch;
      batch.reserve(laneEdits.size());
      for (const auto& edit : laneEdits) {
        batch.emplace_back(zones[edit.first].lanePath, edit.second);
      }
      if (groupsTouched) {
        const std::vector<std::string> groupPath = capsuleGroupPathForLanePath(laneListPath);
        if (!groupPath.empty()) {
          batch.emplace_back(groupPath, groups);
        }
      }
      if (batch.size() == 1) {
        setOverride(batch[0].first, batch[0].second);
      } else if (!batch.empty()) {
        setOverrides(batch);
      }
    }

    // Index of the item under sceneY, plus whether the pointer is in its middle band (a "combine" gesture
    // rather than an insertion between items).
    std::optional<std::pair<std::size_t, bool>> hoveredItemBand(float sceneY, const std::vector<Flex*>& itemNodes) {
      for (std::size_t i = 0; i < itemNodes.size(); ++i) {
        const auto* node = itemNodes[i];
        if (node == nullptr) {
          continue;
        }
        float nodeX = 0.0F;
        float nodeY = 0.0F;
        Node::absolutePosition(node, nodeX, nodeY);
        const float h = node->height();
        if (h > 0.0F && sceneY >= nodeY && sceneY < nodeY + h) {
          const float rel = (sceneY - nodeY) / h;
          return std::make_pair(i, rel > 0.3F && rel < 0.7F);
        }
      }
      return std::nullopt;
    }

    // Toggles the combine-target outline on a loose widget card (reset matches makeWidgetCard's default border).
    void
    setCardCombineHighlight(const std::vector<DropZone>& zones, std::size_t zoneIndex, std::size_t itemIndex, bool on) {
      if (zoneIndex >= zones.size()
          || zones[zoneIndex].itemNodes == nullptr
          || itemIndex >= zones[zoneIndex].itemNodes->size()) {
        return;
      }
      Flex* card = (*zones[zoneIndex].itemNodes)[itemIndex];
      if (card == nullptr) {
        return;
      }
      if (on) {
        card->setBorder(colorSpecFromRole(ColorRole::Accent), Style::borderWidth * 2.0F);
      } else {
        card->setBorder(clearColorSpec(), Style::borderWidth);
      }
    }

    // Creates a new group from two loose widgets (the dragged one dropped onto the target). The target keeps
    // its lane position (now a group token); the dragged widget is pulled from its source lane.
    void createGroupByCombine(
        const Config& cfg, const std::vector<DropZone>& zones, std::size_t draggedZone, std::size_t draggedIdx,
        std::size_t targetZone, std::size_t targetIdx,
        const std::function<void(std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>)>& setOverrides
    ) {
      if (draggedZone >= zones.size()
          || targetZone >= zones.size()
          || zones[draggedZone].isGroup
          || zones[targetZone].isGroup) {
        return;
      }
      const DropZone& dz = zones[draggedZone];
      const DropZone& tz = zones[targetZone];
      if (draggedIdx >= dz.items.size() || targetIdx >= tz.items.size()) {
        return;
      }
      const std::string draggedName = dz.items[draggedIdx];
      const std::string targetName = tz.items[targetIdx];
      if (isCapsuleGroupToken(draggedName) || isCapsuleGroupToken(targetName)) {
        return;
      }
      const std::vector<std::string> groupPath = capsuleGroupPathForLanePath(dz.lanePath);
      if (groupPath.empty()) {
        return;
      }
      std::vector<BarCapsuleGroupStyle> groups = capsuleGroupsForLanePath(cfg, dz.lanePath);
      const std::string newId = nextCapsuleGroupId(groups);
      BarCapsuleGroupStyle newGroup = seedCapsuleGroupStyle(cfg, dz.lanePath, newId);
      newGroup.members = {targetName, draggedName};
      groups.push_back(std::move(newGroup));
      const std::string token = makeCapsuleGroupToken(newId);

      std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> batch;
      if (draggedZone == targetZone) {
        std::vector<std::string> lane;
        lane.reserve(dz.items.size());
        for (std::size_t k = 0; k < dz.items.size(); ++k) {
          if (k == draggedIdx) {
            continue;
          }
          if (k == targetIdx) {
            lane.push_back(token);
            continue;
          }
          lane.push_back(dz.items[k]);
        }
        batch.emplace_back(dz.lanePath, lane);
      } else {
        std::vector<std::string> draggedLane = dz.items;
        draggedLane.erase(draggedLane.begin() + static_cast<std::ptrdiff_t>(draggedIdx));
        std::vector<std::string> targetLane = tz.items;
        targetLane[targetIdx] = token;
        batch.emplace_back(dz.lanePath, draggedLane);
        batch.emplace_back(tz.lanePath, targetLane);
      }
      batch.emplace_back(groupPath, groups);
      setOverrides(batch);
    }

    void updateDropIndicator(
        Box& indicator, const Flex& lane, const std::vector<Flex*>& itemNodes, std::size_t insertionIndex, float scale
    ) {
      if (insertionIndex > itemNodes.size()) {
        indicator.setVisible(false);
        return;
      }

      const float x = Style::spaceSm * scale;
      const float width = std::max(1.0F, lane.width() - Style::spaceSm * scale * 2.0F);
      const float gapHalf = Style::spaceXs * scale * 0.5F;
      float y = Style::spaceXs * scale;
      if (!itemNodes.empty()) {
        if (insertionIndex == itemNodes.size()) {
          const auto* target = itemNodes.back();
          y = target != nullptr ? target->y() + target->height() + gapHalf : y;
        } else {
          const auto* target = itemNodes[insertionIndex];
          y = target != nullptr ? target->y() - gapHalf : y;
        }
      }

      indicator.setPosition(x, y);
      indicator.setFrameSize(width, std::max(2.0F, 3.0F * scale));
      indicator.setVisible(true);
    }

    std::vector<std::string> widgetSettingPath(std::string widgetName, std::string settingKey) {
      return {"widget", std::move(widgetName), std::move(settingKey)};
    }

    WidgetSettingValue
    widgetSettingValue(const Config& cfg, std::string_view widgetName, const WidgetSettingSpec& spec) {
      if (const auto it = cfg.widgets.find(std::string(widgetName)); it != cfg.widgets.end()) {
        if (const auto settingIt = it->second.settings.find(spec.schema.key); settingIt != it->second.settings.end()) {
          return settingIt->second;
        }
      }
      return spec.schema.defaultValue;
    }

    [[nodiscard]] bool isBarHorizontal(const Config& cfg, std::string_view barName) {
      const BarConfig* bar = findBar(cfg, barName);
      if (bar == nullptr) {
        return true;
      }
      return bar->position != "left" && bar->position != "right";
    }

    bool settingValueAsBool(const WidgetSettingValue& value) {
      if (const auto* v = std::get_if<bool>(&value)) {
        return *v;
      }
      return false;
    }

    std::int64_t settingValueAsInt(const WidgetSettingValue& value) {
      if (const auto* v = std::get_if<std::int64_t>(&value)) {
        return *v;
      }
      if (const auto* v = std::get_if<double>(&value)) {
        return static_cast<std::int64_t>(std::llround(*v));
      }
      return std::int64_t{0};
    }

    double settingValueAsDouble(const WidgetSettingValue& value) {
      if (const auto* v = std::get_if<double>(&value)) {
        return *v;
      }
      if (const auto* v = std::get_if<std::int64_t>(&value)) {
        return static_cast<double>(*v);
      }
      return 0.0;
    }

    int inheritedCapsuleRadiusForLane(const Config& cfg, const std::vector<std::string>& lanePath) {
      if (lanePath.size() < 2 || lanePath[0] != "bar") {
        return 8;
      }
      const BarConfig* bar = findBar(cfg, lanePath[1]);
      if (bar == nullptr) {
        return 8;
      }
      if (isMonitorWidgetListPath(lanePath) && lanePath.size() >= 4) {
        if (const auto* ovr = findMonitorOverride(*bar, lanePath[3]);
            ovr != nullptr && ovr->widgetCapsuleRadius.has_value()) {
          return std::clamp(static_cast<int>(std::lround(*ovr->widgetCapsuleRadius)), 0, 80);
        }
      }
      if (bar->widgetCapsuleRadius.has_value()) {
        return std::clamp(static_cast<int>(std::lround(*bar->widgetCapsuleRadius)), 0, 80);
      }
      return 8;
    }

    std::string settingValueAsString(const WidgetSettingValue& value) {
      if (const auto* v = std::get_if<std::string>(&value)) {
        return *v;
      }
      if (const auto* v = std::get_if<std::int64_t>(&value)) {
        return std::to_string(*v);
      }
      return {};
    }

    std::vector<std::string> settingValueAsStringList(const WidgetSettingValue& value) {
      if (const auto* v = std::get_if<std::vector<std::string>>(&value)) {
        return *v;
      }
      return {};
    }

    std::string settingValueAsDisplayString(const WidgetSettingValue& value) {
      return std::visit(
          [](const auto& concrete) -> std::string {
            using T = std::decay_t<decltype(concrete)>;
            if constexpr (std::is_same_v<T, bool>) {
              return concrete ? "true" : "false";
            } else if constexpr (std::is_same_v<T, std::int64_t>) {
              return std::to_string(concrete);
            } else if constexpr (std::is_same_v<T, double>) {
              return std::format("{}", concrete);
            } else if constexpr (std::is_same_v<T, std::string>) {
              return "\"" + concrete + "\"";
            } else if constexpr (std::is_same_v<T, std::vector<std::string>>) {
              std::string out = "[";
              for (std::size_t i = 0; i < concrete.size(); ++i) {
                if (i > 0) {
                  out += ", ";
                }
                out += "\"" + concrete[i] + "\"";
              }
              out += ']';
              return out;
            } else if constexpr (std::is_same_v<T, WidgetSettingStringMap>) {
              std::vector<std::string> keys;
              keys.reserve(concrete.size());
              for (const auto& [key, mapValue] : concrete) {
                (void)mapValue;
                keys.push_back(key);
              }
              std::ranges::sort(keys);
              std::string out = "{";
              for (std::size_t i = 0; i < keys.size(); ++i) {
                if (i > 0) {
                  out += ", ";
                }
                out += "\"" + keys[i] + "\" = \"" + concrete.at(keys[i]) + "\"";
              }
              out += '}';
              return out;
            }
          },
          value
      );
    }

    SelectSetting
    sourcedSelectSetting(const BarWidgetEditorContext& ctx, const WidgetSettingSpec& spec, std::string selectedValue) {
      std::vector<SelectOption> options;
      const auto appendUnique = [&](SelectOption option) {
        if (!std::ranges::contains(options, option.value, &SelectOption::value)) {
          options.push_back(std::move(option));
        }
      };
      options.reserve(spec.options.size());
      for (const auto& option : spec.options) {
        appendUnique(
            SelectOption{
                .value = option.value,
                .label = spec.literalLabels ? option.labelKey : i18n::tr(option.labelKey),
            }
        );
      }

      std::vector<SelectOption> sourcedOptions;
      switch (spec.optionSource) {
      case WidgetSettingOptionSource::BatteryDevices:
        sourcedOptions = ctx.batteryDeviceOptions;
        break;
      case WidgetSettingOptionSource::Static:
        break;
      }
      options.reserve(options.size() + sourcedOptions.size());
      for (auto& option : sourcedOptions) {
        appendUnique(std::move(option));
      }

      const auto hasEmptyOption = std::ranges::contains(options, std::string_view{}, &SelectOption::value);
      if (selectedValue.empty() && !hasEmptyOption) {
        selectedValue = settingValueAsString(spec.schema.defaultValue);
      }

      const auto hasSelected = std::ranges::contains(options, selectedValue, &SelectOption::value);
      if (!selectedValue.empty() && !hasSelected) {
        options.push_back(
            SelectOption{
                .value = selectedValue,
                .label = i18n::tr("settings.controls.select.unknown-value", "value", selectedValue),
            }
        );
      }

      return SelectSetting{std::move(options), std::move(selectedValue)};
    }

    // Keys in the widget's table that no setting declares; returns the card, or null when there are none.
    Flex* addRawWidgetSettings(
        Flex& body, std::string_view widgetName, const std::vector<WidgetSettingSpec>& specs,
        const BarWidgetEditorContext& ctx
    ) {
      if (!ctx.showAdvanced) {
        return nullptr;
      }

      const auto widgetIt = ctx.config.widgets.find(std::string(widgetName));
      if (widgetIt == ctx.config.widgets.end()) {
        return nullptr;
      }

      std::unordered_set<std::string> knownKeys;
      knownKeys.reserve(specs.size());
      for (const auto& spec : specs) {
        knownKeys.insert(spec.schema.key);
      }

      std::vector<std::string> rawKeys;
      for (const auto& [key, value] : widgetIt->second.settings) {
        if (knownKeys.contains(key)) {
          continue;
        }
        rawKeys.push_back(key);
      }

      if (rawKeys.empty()) {
        return nullptr;
      }
      std::ranges::sort(rawKeys);

      Flex* card = page_rows::addSection(body, i18n::tr("settings.entities.widget.raw.title"), nullptr, ctx.scale);
      page_rows::addFootnote(*card, i18n::tr("settings.entities.widget.raw.description"), ctx.scale);

      for (const auto& key : rawKeys) {
        const auto valueIt = widgetIt->second.settings.find(key);
        if (valueIt == widgetIt->second.settings.end()) {
          continue;
        }
        const auto path = widgetSettingPath(std::string(widgetName), key);
        const std::string deleteKey = pathKey(path);
        const bool overridden = ctx.configService != nullptr && ctx.configService->hasEffectiveOverride(path);
        const bool pendingDelete = ctx.pendingDeleteWidgetSettingPath == deleteKey;

        auto row = page_rows::labelRow({}, key, ctx.scale);
        row->addChild(page_rows::valueText(settingValueAsDisplayString(valueIt->second), ctx.scale));

        if (overridden) {
          row->addChild(
              ui::button({
                  .text = pendingDelete ? std::optional<std::string>(i18n::tr("settings.entities.widget.raw.delete"))
                                        : std::nullopt,
                  .glyph = "trash",
                  .fontSize = Style::fontSizeCaption * ctx.scale,
                  .glyphSize = Style::fontSizeCaption * ctx.scale,
                  .variant = pendingDelete ? ButtonVariant::Default : ButtonVariant::Ghost,
                  .minWidth = Style::controlHeight * ctx.scale,
                  .minHeight = Style::controlHeight * ctx.scale,
                  .padding = Style::spaceXs * ctx.scale,
                  .radius = Style::scaledRadiusSm(ctx.scale),
                  .onClick = [&pendingDeleteWidgetSettingPath = ctx.pendingDeleteWidgetSettingPath, deleteKey, path,
                              clearOverride = ctx.clearOverride, requestRebuild = ctx.requestRebuild] {
                    if (pendingDeleteWidgetSettingPath != deleteKey) {
                      pendingDeleteWidgetSettingPath = deleteKey;
                      requestRebuild();
                      return;
                    }

                    pendingDeleteWidgetSettingPath.clear();
                    clearOverride(path);
                  },
              })
          );
        }

        card->addChild(std::move(row));
      }
      return card;
    }

    SettingEntry widgetSettingEntry(const std::string& widgetName, const WidgetSettingSpec& spec, bool caption) {
      SettingEntry entry{
          .section = SettingsSection::Bar,
          .group = "widget-settings",
          .title = !spec.literalLabel.empty() ? spec.literalLabel
              : spec.labelKey.empty()         ? std::string{}
                                              : i18n::tr(spec.labelKey),
          .subtitle = {},
          .path = widgetSettingPath(widgetName, spec.schema.key),
          .control = TextSetting{},
          .searchText = {},
      };
      if (caption) {
        entry.subtitle = !spec.literalDescription.empty() ? spec.literalDescription
            : spec.descriptionKey.empty()                 ? std::string{}
                                                          : i18n::tr(spec.descriptionKey);
      }
      return entry;
    }

    // What the stats show, like the widgets of a lane: one row per value with its switch, and a handle on those that
    // show, whose order is the order in the bar. Every change is in the bar at once. With three on, the switches of the
    // others wait, and the last one on stays on.
    void addStatsValueRows(
        Flex& card, const std::vector<std::string>& path, const std::vector<std::string>& keys,
        const BarWidgetEditorContext& ctx
    ) {
      const float scale = ctx.scale;
      auto shown = std::make_shared<std::vector<std::string>>();
      for (const stats_pick::Metric metric : stats_pick::parse(keys)) {
        shown->emplace_back(stats_pick::keyOf(metric));
      }
      const auto commit = [setOverride = ctx.setOverride, requestRebuild = ctx.requestRebuild, path, shown] {
        setOverride(path, *shown);
        requestRebuild();
      };
      const bool full = shown->size() >= stats_pick::kMost;
      const auto addRow = [&](Flex& list, stats_pick::Metric metric, std::unique_ptr<Node> handle) {
        const std::string key(stats_pick::keyOf(metric));
        const bool on = std::ranges::contains(*shown, key);
        auto row = page_rows::row(scale);
        row->setGap(Style::spaceMd * scale);
        if (handle != nullptr) {
          row->addChild(std::move(handle));
        }
        const std::string name = i18n::tr(stats_pick::nameKey(metric));
        row->addChild(page_rows::title(name, scale));
        row->addChild(ui::toggle({
            .checked = on,
            .enabled = on ? shown->size() > 1 : !full,
            .scale = scale,
            .onChange =
                [shown, commit, key](bool checked) {
                  std::erase(*shown, key);
                  if (checked) {
                    shown->push_back(key);
                  }
                  commit();
                },
            .configure =
                [&](Toggle& toggle) {
                  toggle.setTabFocusKey("settings.bar.stats." + key); // the rows are rebuilt with every change
                  toggle.accessibleState().name = name;
                },
        }));
        return list.addChild(std::move(row));
      };

      auto list = std::make_unique<ReorderList>(scale, [shown, commit](ReorderDrag::Move move) {
        if (applyReorder(*shown, move)) {
          commit();
        }
      });
      list->setAlign(FlexAlign::Stretch);
      std::vector<Node*> rows;
      for (std::size_t i = 0; i < shown->size(); ++i) {
        rows.push_back(addRow(
            *list, stats_pick::parse(std::span(*shown).subspan(i, 1)).front(),
            list->reorder().makeHandle(i, i18n::tr("settings.controls.list.drag"))
        ));
      }
      addSettingsRowSeparators(*list, scale);
      std::vector<Node*> separators;
      for (const auto& child : list->children()) {
        if (std::ranges::find(rows, child.get()) == rows.end()) {
          separators.push_back(child.get());
        }
      }
      list->reorder().attach(*list, std::move(rows), std::move(separators));
      card.addChild(std::move(list));

      for (const stats_pick::Name& name : stats_pick::kNames) {
        if (!std::ranges::contains(*shown, std::string(name.key))) {
          addRow(card, name.metric, nullptr);
        }
      }
      if (full) {
        page_rows::addFootnote(card, i18n::tr("stats.menu.full"), scale);
      }
    }

    void addWidgetOptionRow(
        Flex& card, const WidgetSettingSpec& spec, bool caption, const std::string& widgetName,
        const WidgetConfig* widgetConfig, const BarWidgetEditorContext& ctx
    ) {
      const SettingEntry entry = widgetSettingEntry(widgetName, spec, caption);
      const std::vector<std::string>& path = entry.path;
      const auto value = widgetSettingValue(ctx.config, widgetName, spec);

      const auto makeGlyphTextControl = [&ctx, path](std::string currentValue) -> std::unique_ptr<Node> {
        auto textNode = ctx.makeText(currentValue, {}, path);
        return ui::row(
            {
                .align = FlexAlign::Center,
                .gap = Style::spaceSm * ctx.scale,
            },
            std::move(textNode),
            ui::button({
                .glyph = "apps",
                .glyphSize = Style::fontSizeBody * ctx.scale,
                .variant = ButtonVariant::Default,
                .minWidth = Style::controlHeight * ctx.scale,
                .minHeight = Style::controlHeight * ctx.scale,
                .paddingV = Style::spaceXs * ctx.scale,
                .paddingH = Style::spaceSm * ctx.scale,
                .radius = Style::scaledRadiusMd(ctx.scale),
                .onClick = [setOverride = ctx.setOverride, requestRebuild = ctx.requestRebuild, path,
                            currentValue = std::move(currentValue)] {
                  GlyphPickerDialogOptions options;
                  if (!currentValue.empty()) {
                    options.initialGlyph = currentValue;
                  }
                  (void)GlyphPickerDialog::open(
                      std::move(options), [setOverride, requestRebuild, path](std::optional<GlyphPickerResult> result) {
                        if (!result.has_value()) {
                          return;
                        }
                        setOverride(path, result->name);
                        if (requestRebuild) {
                          requestRebuild();
                        }
                      }
                  );
                },
            })
        );
      };

      switch (spec.control) {
      case WidgetControlKind::Bool: {
        const bool resolved = settingValueAsBool(value);
        std::optional<bool> clearWhenValue;
        if (const auto* defaultBool = std::get_if<bool>(&spec.schema.defaultValue)) {
          clearWhenValue = *defaultBool;
        }
        ctx.makeRow(card, entry, ctx.makeToggle(resolved, path, clearWhenValue));
        break;
      }
      case WidgetControlKind::Int: {
        // A plugin manifest may declare minValue > maxValue; order the range so
        // the clamp, stepper, and slider below all get a valid [min, max].
        const double rawMin = spec.schema.minValue.value_or(0.0);
        const double rawMax = spec.schema.maxValue.value_or(100.0);
        const double minValue = std::min(rawMin, rawMax);
        const double maxValue = std::max(rawMin, rawMax);
        if (spec.stepper) {
          const int minStep = static_cast<int>(std::lround(minValue));
          const int maxStep = static_cast<int>(std::lround(maxValue));
          const int stepValue = static_cast<int>(std::clamp(
              settingValueAsInt(value), static_cast<std::int64_t>(minStep), static_cast<std::int64_t>(maxStep)
          ));
          ctx.makeRow(
              card, entry,
              ctx.makeStepper(
                  StepperSetting{
                      .value = stepValue,
                      .minValue = minStep,
                      .maxValue = maxStep,
                      .step = static_cast<int>(std::max(1.0, spec.schema.step.value_or(1.0))),
                      .valueSuffix = spec.valueSuffix,
                  },
                  path
              )
          );
        } else {
          ctx.makeRow(
              card, entry,
              ctx.makeSlider(
                  static_cast<double>(settingValueAsInt(value)), minValue, maxValue, spec.schema.step.value_or(1.0),
                  path, true
              )
          );
        }
        break;
      }
      case WidgetControlKind::Double: {
        const double minValue = spec.schema.minValue.value_or(0.0);
        const double maxValue = spec.schema.maxValue.value_or(1.0);
        ctx.makeRow(
            card, entry,
            ctx.makeSlider(settingValueAsDouble(value), minValue, maxValue, spec.schema.step.value_or(1.0), path, false)
        );
        break;
      }
      case WidgetControlKind::OptionalDouble:
        // The only optional setting is capsule_radius, which has no sheet row.
        break;
      case WidgetControlKind::String:
        ctx.makeRow(card, entry, ctx.makeText(settingValueAsString(value), {}, path));
        break;
      case WidgetControlKind::File: {
        FileDialogOptions options;
        options.mode = FileDialogMode::Open;
        options.defaultViewMode = FileDialogViewMode::List;
        options.title = i18n::tr("settings.controls.path-browse.file-title");
        options.extensions = spec.extensions;
        ctx.makeRow(
            card, entry,
            makePathBrowseControl(
                ctx, path, settingValueAsString(value), "file-text", std::move(options), PathBrowseKind::File
            )
        );
        break;
      }
      case WidgetControlKind::Folder: {
        FileDialogOptions options;
        options.mode = FileDialogMode::SelectFolder;
        options.defaultViewMode = FileDialogViewMode::List;
        options.title = i18n::tr("settings.controls.path-browse.folder-title");
        ctx.makeRow(
            card, entry,
            makePathBrowseControl(
                ctx, path, settingValueAsString(value), "folder", std::move(options), PathBrowseKind::Folder
            )
        );
        break;
      }
      case WidgetControlKind::Glyph:
        ctx.makeRow(card, entry, makeGlyphTextControl(settingValueAsString(value)));
        break;
      case WidgetControlKind::StringList:
        if (spec.schema.key == "values" && widgetTypeForReference(ctx.config, widgetName) == "stats") {
          addStatsValueRows(card, path, settingValueAsStringList(value), ctx);
        } else {
          ctx.makeListBlock(card, entry, ListSetting{.items = settingValueAsStringList(value)});
        }
        break;
      case WidgetControlKind::StringMap: {
        WidgetSettingStringMap entries;
        if (widgetConfig != nullptr) {
          if (const auto tableIt = widgetConfig->tables.find(spec.schema.key); tableIt != widgetConfig->tables.end()) {
            entries = tableIt->second;
          } else if (const auto* defaults = std::get_if<WidgetSettingStringMap>(&spec.schema.defaultValue)) {
            entries = *defaults;
          }
        } else if (const auto* defaults = std::get_if<WidgetSettingStringMap>(&spec.schema.defaultValue)) {
          entries = *defaults;
        }
        ctx.makeStringMapBlock(
            card, entry,
            StringMapSetting{
                .entries = std::move(entries),
                .suggestedKeys = {},
                .keyPlaceholder = i18n::tr("settings.widgets.map-placeholders.key"),
                .valuePlaceholder = i18n::tr("settings.widgets.map-placeholders.value"),
            }
        );
        break;
      }
      case WidgetControlKind::Select: {
        SelectSetting selectSetting;
        const std::string selectedValue = settingValueAsString(value);
        if (spec.optionSource != WidgetSettingOptionSource::Static) {
          selectSetting = sourcedSelectSetting(ctx, spec, selectedValue);
        } else {
          std::vector<SelectOption> options;
          options.reserve(spec.options.size());
          for (const auto& option : spec.options) {
            options.push_back(
                SelectOption{option.value, spec.literalLabels ? option.labelKey : i18n::tr(option.labelKey)}
            );
          }
          selectSetting = SelectSetting{std::move(options), selectedValue};
        }
        selectSetting.segmented = spec.segmented;
        selectSetting.valueType = spec.integerValue ? SelectValueType::Integer : SelectValueType::String;
        if (const auto* defaultString = std::get_if<std::string>(&spec.schema.defaultValue); defaultString != nullptr) {
          selectSetting.clearOnEmpty = defaultString->empty();
        }
        ctx.makeRow(card, entry, ctx.makeSelect(selectSetting, path));
        break;
      }
      case WidgetControlKind::ColorSpec: {
        ColorSpecPickerSetting pickerSetting;
        pickerSetting.selectedValue = settingValueAsString(value);
        pickerSetting.allowNone = spec.advanced;
        pickerSetting.allowCustomColor = spec.allowCustomColor;
        ctx.makeRow(card, entry, ctx.makeColorSpecPicker(pickerSetting, path));
        break;
      }
      }
    }

    // One row per gesture is long and most widgets never need it, so it starts folded. The open state lives on
    // the settings window: editing a binding rebuilds the scene.
    void addGestureCard(
        Flex& card, const WidgetSettingSpec& spec, const std::string& widgetName, std::string_view widgetType,
        const WidgetConfig* widgetConfig, const BarWidgetEditorContext& ctx
    ) {
      const bool expanded = ctx.actionsExpandedFor == widgetName;
      const SettingEntry entry = widgetSettingEntry(widgetName, spec, false);
      auto header = page_rows::labelRow({}, entry.title, ctx.scale);
      header->addChild(
          page_rows::chevronButton(
              entry.title, ctx.scale,
              [&expandedFor = ctx.actionsExpandedFor, widgetName, expanded, requestRebuild = ctx.requestRebuild] {
                expandedFor = expanded ? std::string{} : widgetName;
                requestRebuild();
              },
              expanded ? "chevron-up" : "chevron-down"
          )
      );
      card.addChild(std::move(header));
      if (!expanded) {
        return;
      }

      WidgetSettingStringMap defaults;
      if (const auto* declared = std::get_if<WidgetSettingStringMap>(&spec.schema.defaultValue)) {
        defaults = *declared;
      }
      WidgetSettingStringMap configured;
      if (widgetConfig != nullptr) {
        if (const auto tableIt = widgetConfig->tables.find(spec.schema.key); tableIt != widgetConfig->tables.end()) {
          configured = tableIt->second;
        }
      }
      addGestureActionRows(card, ctx, entry, defaults, configured, noctalia::bar::reservedGesturesForType(widgetType));
    }

    // Every setting of the widget that the reset row clears, including those without a row of their own.
    std::vector<std::vector<std::string>> overriddenWidgetPaths(
        const std::string& widgetName, std::string_view widgetType, const WidgetConfig* widgetConfig,
        const std::vector<WidgetSettingSpec>& specs, const BarWidgetEditorContext& ctx
    ) {
      std::vector<std::vector<std::string>> paths;
      if (!ctx.clearOverrides || ctx.configService == nullptr || widgetType.empty()) {
        return paths;
      }
      const auto addIfOverridden = [&](std::vector<std::string> path) {
        if (ctx.configService->hasEffectiveOverride(path)) {
          paths.push_back(std::move(path));
        }
      };
      const noctalia::bar::GestureMask reserved = noctalia::bar::reservedGesturesForType(widgetType);
      std::set<std::string> knownKeys;
      for (const auto& spec : specs) {
        knownKeys.insert(spec.schema.key);
        if (spec.schema.key != "actions") {
          addIfOverridden(widgetSettingPath(widgetName, spec.schema.key));
          continue;
        }
        for (const auto gesture : noctalia::bar::allGestures()) {
          if (!reserved.contains(gesture)) {
            addIfOverridden({"widget", widgetName, "actions", std::string(noctalia::bar::gestureConfigKey(gesture))});
          }
        }
      }
      if (widgetConfig != nullptr) {
        for (const auto& [key, value] : widgetConfig->settings) {
          if (!knownKeys.contains(key)) {
            addIfOverridden(widgetSettingPath(widgetName, key));
          }
        }
      }
      return paths;
    }

    // Puts a member of a capsule group back beside the group; a group left empty goes away.
    void takeOutOfGroup(
        const Config& cfg, const std::vector<std::string>& lanePath, std::string_view groupId, const std::string& name,
        const std::function<void(std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>)>& setOverrides
    ) {
      const std::vector<std::string> groupPath = capsuleGroupPathForLanePath(lanePath);
      std::vector<BarCapsuleGroupStyle> groups = capsuleGroupsForLanePath(cfg, lanePath);
      const auto group = std::ranges::find(groups, groupId, &BarCapsuleGroupStyle::id);
      if (groupPath.empty() || group == groups.end() || std::erase(group->members, name) == 0) {
        return;
      }
      const bool emptied = group->members.empty();
      std::vector<std::string> lane = barWidgetItemsForPath(cfg, lanePath);
      auto place = std::ranges::find(lane, makeCapsuleGroupToken(std::string(groupId)));
      if (place != lane.end()) {
        place = emptied ? lane.erase(place) : std::next(place);
      }
      lane.insert(place, name);
      if (emptied) {
        groups.erase(group);
      }
      setOverrides({{lanePath, lane}, {groupPath, groups}});
    }

    // A row whose rare buttons come while the pointer is on it; everything they do is also in the settings its name
    // opens, for a finger or a keyboard.
    class QuietRow final : public Flex, public HoverTracker {
    public:
      explicit QuietRow(float scale) : m_fade(*this, [this](float shown) { show(shown); }) {
        setDirection(FlexDirection::Horizontal);
        setAlign(FlexAlign::Center);
        setGap(Tokens::spaceP4 * scale);
        setMinHeight(metrics::kRowHeight * scale);
        setFillWidth(true);
      }

      // Kept in its place while it is away, so nothing moves.
      void addQuiet(std::unique_ptr<Node> button, float scale) {
        auto place = ui::row({.align = FlexAlign::Center, .minHeight = Tokens::sizeControlS * scale});
        place->setMinWidth(Tokens::sizeControlS * scale);
        m_quiet.push_back(place->addChild(std::move(button)));
        addChild(std::move(place));
        show(m_fade.value());
      }

      void hoverMoved(InputArea* area) override { m_fade.set(area != nullptr); }

    private:
      void show(float shown) {
        for (Node* node : m_quiet) {
          node->setVisible(shown > 0.0F);
          node->setOpacity(shown);
        }
      }

      std::vector<Node*> m_quiet;
      HoverFade m_fade;
    };

    std::unique_ptr<Node> makeRenameRow(const std::string& widgetName, const BarWidgetEditorContext& ctx) {
      auto row = page_rows::row(ctx.scale);
      row->setGap(Style::spaceSm * ctx.scale);

      Input* inputPtr = nullptr;
      auto input = ui::input({
          .out = &inputPtr,
          .value = widgetName,
          .placeholder = i18n::tr("settings.entities.widget.instance.id-placeholder"),
          .fontSize = Style::fontSizeBody * ctx.scale,
          .controlHeight = Style::controlHeight * ctx.scale,
          .horizontalPadding = Style::spaceSm * ctx.scale,
          .width = 140.0F * ctx.scale,
          .height = Style::controlHeight * ctx.scale,
          .flexGrow = 1.0F,
      });

      auto doRename = [&editingWidgetName = ctx.editingWidgetName, &renamingWidgetName = ctx.renamingWidgetName,
                       config = ctx.config, renameWidgetInstance = ctx.renameWidgetInstance, widgetName,
                       inputPtr](std::string newName) mutable {
        if (!canRenameWidgetInstance(config, widgetName, newName)) {
          inputPtr->setInvalid(true);
          return;
        }
        inputPtr->setInvalid(false);
        auto referenceRenames = widgetReferenceRenameOverrides(config, widgetName, newName);
        renamingWidgetName.clear();
        if (editingWidgetName == widgetName) {
          editingWidgetName = newName;
        }
        renameWidgetInstance(widgetName, std::move(newName), std::move(referenceRenames));
      };

      input->setOnChange([inputPtr](const std::string& /*text*/) { inputPtr->setInvalid(false); });
      input->setOnSubmit([doRename](const std::string& text) mutable { doRename(text); });

      row->addChild(std::move(input));
      row->addChild(
          page_rows::plainButton(
              i18n::tr("settings.entities.widget.instance.rename-save"), ButtonVariant::Default, ctx.scale,
              [doRename, inputPtr]() mutable { doRename(inputPtr->value()); }
          )
      );
      row->addChild(
          page_rows::plainButton(
              i18n::tr("common.actions.cancel"), ButtonVariant::Ghost, ctx.scale,
              [&renamingWidgetName = ctx.renamingWidgetName, requestRebuild = ctx.requestRebuild] {
                renamingWidgetName.clear();
                requestRebuild();
              }
          )
      );
      return row;
    }

    // Moves the widget between the bar's three lanes; the labels follow the bar's orientation.
    std::unique_ptr<Node> makePositionRow(
        const std::string& widgetName, const std::vector<std::string>& laneListPath, std::string_view currentLaneKey,
        const BarWidgetEditorContext& ctx
    ) {
      std::vector<std::vector<std::string>> lanePaths;
      std::vector<std::vector<std::string>> laneItems;
      std::vector<ui::SegmentedOption> options;
      std::size_t currentIndex = 0;
      for (const auto laneKey : kLaneKeys) {
        if (laneKey == currentLaneKey) {
          currentIndex = lanePaths.size();
        }
        lanePaths.push_back(pathWithLastSegment(laneListPath, std::string(laneKey)));
        laneItems.push_back(barWidgetItemsForPath(ctx.config, lanePaths.back()));
        options.push_back(ui::SegmentedOption{.label = barLaneLabel(ctx.config, lanePaths.back())});
      }

      auto row = page_rows::labelRow({}, i18n::tr("settings.entities.widget.sheet.position"), ctx.scale);
      row->addChild(
          ui::segmented({
              .options = std::move(options),
              .selectedIndex = currentIndex,
              .scale = ctx.scale,
              .onChange = [setOverrides = ctx.setOverrides, lanePaths, laneItems, currentIndex,
                           widgetName](std::size_t index) {
                if (index == currentIndex || index >= lanePaths.size()) {
                  return;
                }
                auto sourceItems = laneItems[currentIndex];
                const auto it = std::ranges::find(sourceItems, widgetName);
                if (it == sourceItems.end()) {
                  return;
                }
                sourceItems.erase(it);
                auto targetItems = laneItems[index];
                targetItems.push_back(widgetName);
                setOverrides({{lanePaths[currentIndex], sourceItems}, {lanePaths[index], targetItems}});
              },
          })
      );
      return row;
    }

    void addInspectorPane(Flex& body, const std::vector<std::string>& laneListPath, const BarWidgetEditorContext& ctx) {
      if (ctx.editingWidgetName.empty()) {
        return;
      }

      {
        const std::string widgetName = ctx.editingWidgetName;
        const bool guiManaged = isGuiManagedNamedWidgetInstance(ctx, widgetName);

        std::string currentLaneKey;
        bool currentLaneInherited = false;
        for (const auto laneKey : kLaneKeys) {
          const auto lanePath = pathWithLastSegment(laneListPath, std::string(laneKey));
          if (std::ranges::contains(barWidgetItemsForPath(ctx.config, lanePath), widgetName)) {
            currentLaneKey = std::string(laneKey);
            currentLaneInherited =
                isMonitorWidgetListPath(lanePath) && !monitorWidgetListHasExplicitValue(ctx.config, lanePath);
            break;
          }
        }

        const std::vector<BarCapsuleGroupStyle> inspectorGroups = capsuleGroupsForLanePath(ctx.config, laneListPath);
        std::string capsuleGroup;
        for (const auto& g : inspectorGroups) {
          if (std::ranges::contains(g.members, widgetName)) {
            capsuleGroup = g.id;
            break;
          }
        }
        const bool renaming = ctx.renamingWidgetName == widgetName;
        const bool movable = !currentLaneInherited && !currentLaneKey.empty();

        std::vector<Flex*> cards;
        const auto addCard = [&] {
          cards.push_back(page_rows::addCard(body, ctx.scale));
          return cards.back();
        };

        if (!capsuleGroup.empty() || movable) {
          Flex& card = *addCard();
          if (!capsuleGroup.empty()) {
            const std::string title = i18n::tr("settings.entities.widget.group.hint");
            auto groupRow = page_rows::labelRow({}, title, ctx.scale);
            groupRow->addChild(
                page_rows::chevronButton(
                    title, ctx.scale,
                    [openCapsuleGroupInspector = ctx.openCapsuleGroupInspector, laneListPath, capsuleGroup] {
                      if (openCapsuleGroupInspector) {
                        openCapsuleGroupInspector(laneListPath, capsuleGroup);
                      }
                    }
                )
            );
            card.addChild(std::move(groupRow));
          }
          if (movable) {
            card.addChild(makePositionRow(widgetName, laneListPath, currentLaneKey, ctx));
          }
        }

        const auto widgetType = widgetTypeForReference(ctx.config, widgetName);
        const auto widgetIt = ctx.config.widgets.find(widgetName);
        const WidgetConfig* widgetConfig = widgetIt != ctx.config.widgets.end() ? &widgetIt->second : nullptr;
        std::vector<WidgetSettingSpec> specs;
        if (!widgetType.empty()) {
          specs = widgetSettingSpecs(widgetType, widgetConfig);
          const bool barHorizontal =
              laneListPath.size() < 2 || laneListPath[0] != "bar" || isBarHorizontal(ctx.config, laneListPath[1]);
          Flex* options = nullptr;
          Flex* look = nullptr;
          for (const auto& row : widgetSheetRows(widgetType, specs)) {
            if ((row.spec->horizontalBarOnly && !barHorizontal)
                || !widgetSettingIsVisible(
                    ctx.config, widgetName, *row.spec, specs,
                    WidgetSettingCapabilities{.taskbarWorkspaceGrouping = ctx.supportsTaskbarWorkspaceGrouping}
                )) {
              continue;
            }
            switch (row.card) {
            case WidgetSheetCard::Options:
              if (options == nullptr) {
                options = addCard();
              }
              addWidgetOptionRow(*options, *row.spec, row.caption, widgetName, widgetConfig, ctx);
              break;
            case WidgetSheetCard::Look:
              if (look == nullptr) {
                look = page_rows::addSection(body, i18n::tr("settings.entities.widget.sheet.look"), nullptr, ctx.scale);
                cards.push_back(look);
              }
              addWidgetOptionRow(*look, *row.spec, row.caption, widgetName, widgetConfig, ctx);
              break;
            case WidgetSheetCard::Actions:
              addGestureCard(*addCard(), *row.spec, widgetName, widgetType, widgetConfig, ctx);
              break;
            }
          }
          if (Flex* raw = addRawWidgetSettings(body, widgetName, specs, ctx); raw != nullptr) {
            cards.push_back(raw);
          }
        }

        std::vector<std::vector<std::string>> resetPaths =
            overriddenWidgetPaths(widgetName, widgetType, widgetConfig, specs, ctx);
        const bool editable = guiManaged && movable;
        // One that has a name of its own is deleted instead.
        std::string removeLabel;
        std::function<void()> remove;
        if (!capsuleGroup.empty()) {
          for (const auto laneKey : kLaneKeys) {
            const auto lanePath = pathWithLastSegment(laneListPath, std::string(laneKey));
            if (std::ranges::contains(barWidgetItemsForPath(ctx.config, lanePath), makeCapsuleGroupToken(capsuleGroup))
                && (!isMonitorWidgetListPath(lanePath) || monitorWidgetListHasExplicitValue(ctx.config, lanePath))) {
              removeLabel = i18n::tr("settings.entities.widget.group.remove-from-group");
              remove = [config = &ctx.config, lanePath, capsuleGroup, widgetName, setOverrides = ctx.setOverrides] {
                takeOutOfGroup(*config, lanePath, capsuleGroup, widgetName, setOverrides);
              };
              break;
            }
          }
        } else if (movable && !editable) {
          const auto lanePath = pathWithLastSegment(laneListPath, currentLaneKey);
          removeLabel = i18n::tr("settings.entities.widget.group.remove-widget");
          remove = [items = barWidgetItemsForPath(ctx.config, lanePath), lanePath, widgetName,
                    setOverride = ctx.setOverride, closeHostedEditor = ctx.closeHostedEditor] mutable {
            if (const auto it = std::ranges::find(items, widgetName); it != items.end()) {
              items.erase(it);
            }
            setOverride(lanePath, items);
            if (closeHostedEditor) {
              closeHostedEditor();
            }
          };
        }
        if (renaming || editable || remove || !resetPaths.empty()) {
          Flex& card = *addCard();
          if (remove) {
            page_rows::addActionRow(card, removeLabel, false, ctx.scale, std::move(remove));
          }
          if (renaming) {
            card.addChild(makeRenameRow(widgetName, ctx));
          } else if (editable) {
            page_rows::addActionRow(
                card, i18n::tr("settings.entities.widget.instance.rename"), false, ctx.scale,
                [&renamingWidgetName = ctx.renamingWidgetName, widgetName, requestRebuild = ctx.requestRebuild] {
                  renamingWidgetName = widgetName;
                  requestRebuild();
                }
            );
          }
          if (editable) {
            page_rows::addActionRow(
                card, i18n::tr("settings.entities.widget.instance.delete"), false, ctx.scale,
                [confirmDelete = ctx.confirmDelete, &renamingWidgetName = ctx.renamingWidgetName, config = &ctx.config,
                 widgetName, clearOverride = ctx.clearOverride, setOverrides = ctx.setOverrides,
                 closeHostedEditor = ctx.closeHostedEditor] {
                  confirmDelete(
                      i18n::tr("settings.entities.widget.instance.delete-confirm-title", "name", widgetName),
                      i18n::tr("settings.entities.widget.instance.delete-confirm-desc"),
                      i18n::tr("settings.entities.widget.instance.delete"),
                      [&renamingWidgetName, config, widgetName, clearOverride, setOverrides, closeHostedEditor] {
                        renamingWidgetName.clear();
                        // The config as it is now: the content may have rebuilt while the alert was open.
                        auto referenceRemovals = widgetReferenceRemovalOverrides(*config, widgetName);
                        if (!referenceRemovals.empty()) {
                          setOverrides(std::move(referenceRemovals));
                        }
                        clearOverride({"widget", widgetName});
                        if (closeHostedEditor) {
                          closeHostedEditor();
                        }
                      }
                  );
                },
                ColorRole::DangerText
            );
          }
          if (!resetPaths.empty()) {
            page_rows::addActionRow(
                card, i18n::tr("settings.entities.widget.inspector.reset-defaults"), false, ctx.scale,
                [clearOverrides = ctx.clearOverrides, paths = std::move(resetPaths)] { clearOverrides(paths); }
            );
          }
        }

        for (Flex* card : cards) {
          addSettingsRowSeparators(*card, ctx.scale);
        }
        SettingsControlFactory::bindRowClicks(body);
      }
    }

    // Color picker control (no label) — placed into a standard settings row via ctx.makeRow.
    std::unique_ptr<Node> makeGroupColorControl(
        const BarWidgetEditorContext& ctx, std::string selectedValue, bool allowNone,
        const std::function<void(std::optional<ColorSpec>)>& onChange
    ) {
      ColorSpecSelectOptions opts;
      opts.selectedValue = std::move(selectedValue);
      opts.allowNone = allowNone;
      opts.allowCustomColor = true;
      opts.fontSize = Style::fontSizeBody * ctx.scale;
      opts.controlHeight = Style::controlHeight * ctx.scale;
      opts.glyphSize = Style::fontSizeBody * ctx.scale;
      opts.width = 190.0F * ctx.scale;
      return makeColorSpecSelect(
          std::move(opts),
          [onChange](const std::string& value) {
            onChange(colorSpecFromConfigString(value, "bar.capsule_group.color"));
          },
          [onChange] { onChange(std::nullopt); }
      );
    }

    // Slider + editable numeric value field (no label), matching the shell's standard slider control.
    std::unique_ptr<Node> makeGroupSliderControl(
        const BarWidgetEditorContext& ctx, double value, double minV, double maxV, double step, bool integerValue,
        const std::function<void(double)>& onCommit
    ) {
      Input* valueInputPtr = nullptr;
      auto valueInput = ui::input({
          .out = &valueInputPtr,
          .value = formatSliderValue(value, integerValue),
          .fontSize = Style::fontSizeCaption * ctx.scale,
          .controlHeight = Style::controlHeight * ctx.scale,
          .horizontalPadding = Style::spaceXs * ctx.scale,
          .width = 50.0F * ctx.scale,
          .height = Style::controlHeight * ctx.scale,
      });

      Slider* sliderPtr = nullptr;
      auto slider = ui::slider({
          .out = &sliderPtr,
          .minValue = minV,
          .maxValue = maxV,
          .step = step,
          .value = value,
          .trackHeight = Style::sliderTrackHeight * ctx.scale,
          .thumbSize = Style::sliderThumbSize * ctx.scale,
          .controlHeight = Style::controlHeight * ctx.scale,
          .width = Style::sliderDefaultWidth * ctx.scale,
          .height = Style::controlHeight * ctx.scale,
          .onValueChanged = [valueInputPtr, integerValue](double next) {
            valueInputPtr->setInvalid(false);
            valueInputPtr->setValue(formatSliderValue(next, integerValue));
          },
      });
      valueInputPtr->setValue(formatSliderValue(sliderPtr->value(), integerValue));
      slider->setOnDragEnd([sliderPtr, onCommit] { onCommit(sliderPtr->value()); });

      const auto commitInputText = [sliderPtr, valueInputPtr, minV, maxV, integerValue,
                                    onCommit](const std::string& text) {
        const auto parsed = parseDoubleInput(text);
        if (!parsed.has_value() || *parsed < minV || *parsed > maxV) {
          valueInputPtr->setInvalid(true);
          return false;
        }
        valueInputPtr->setInvalid(false);
        sliderPtr->setValue(*parsed);
        valueInputPtr->setValue(formatSliderValue(sliderPtr->value(), integerValue));
        onCommit(sliderPtr->value());
        return true;
      };
      valueInput->setOnChange([valueInputPtr](const std::string& /*text*/) { valueInputPtr->setInvalid(false); });
      valueInput->setOnSubmit([commitInputText](const std::string& text) { (void)commitInputText(text); });
      valueInput->setOnFocusLoss([commitInputText, valueInputPtr] { (void)commitInputText(valueInputPtr->value()); });

      auto wrap = ui::row({.align = FlexAlign::Center, .gap = Style::spaceSm * ctx.scale});
      wrap->addChild(std::move(slider));
      wrap->addChild(std::move(valueInput));
      return wrap;
    }

    // Radius Auto | Custom segmented control + stepper (no label).
    std::unique_ptr<Node> makeGroupRadiusControl(
        const BarWidgetEditorContext& ctx, std::optional<float> radius, float inheritedRadius,
        const std::function<void(std::optional<float>)>& onChange
    ) {
      const int radiusValue = static_cast<int>(std::lround(std::clamp(radius.value_or(inheritedRadius), 0.0F, 80.0F)));
      auto wrap = ui::row({.align = FlexAlign::Center, .gap = Style::spaceSm * ctx.scale});
      wrap->addChild(
          ui::segmented({
              .options =
                  std::vector<ui::SegmentedOption>{
                      {.label = i18n::tr("common.states.auto")},
                      {.label = i18n::tr("common.states.custom")},
                  },
              .selectedIndex = static_cast<std::size_t>(radius.has_value() ? 1 : 0),
              .scale = ctx.scale,
              .onChange = [onChange, radiusValue](std::size_t index) {
                onChange(index == 0 ? std::optional<float>{} : std::optional<float>{static_cast<float>(radiusValue)});
              },
          })
      );
      wrap->addChild(
          ui::stepper({
              .minValue = 0,
              .maxValue = 80,
              .step = 1,
              .value = radiusValue,
              .enabled = radius.has_value(),
              .scale = ctx.scale,
              .onValueCommitted = [onChange](int v) { onChange(std::optional<float>{static_cast<float>(v)}); },
          })
      );
      return wrap;
    }

    // Spacing Auto | Custom segmented control + stepper (no label). "Auto" inherits the bar's widget spacing.
    std::unique_ptr<Node> makeGroupSpacingControl(
        const BarWidgetEditorContext& ctx, std::optional<std::int32_t> spacing, std::int32_t inherited,
        const std::function<void(std::optional<std::int32_t>)>& onChange
    ) {
      const int spacingValue = std::clamp(static_cast<int>(spacing.value_or(inherited)), 0, 32);
      auto wrap = ui::row({.align = FlexAlign::Center, .gap = Style::spaceSm * ctx.scale});
      wrap->addChild(
          ui::segmented({
              .options =
                  std::vector<ui::SegmentedOption>{
                      {.label = i18n::tr("common.states.auto")},
                      {.label = i18n::tr("common.states.custom")},
                  },
              .selectedIndex = static_cast<std::size_t>(spacing.has_value() ? 1 : 0),
              .scale = ctx.scale,
              .onChange = [onChange, spacingValue](std::size_t index) {
                onChange(
                    index == 0 ? std::optional<std::int32_t>{}
                               : std::optional<std::int32_t>{static_cast<std::int32_t>(spacingValue)}
                );
              },
          })
      );
      wrap->addChild(
          ui::stepper({
              .minValue = 0,
              .maxValue = 32,
              .step = 1,
              .value = spacingValue,
              .enabled = spacing.has_value(),
              .scale = ctx.scale,
              .onValueCommitted = [onChange](int v) {
                onChange(std::optional<std::int32_t>{static_cast<std::int32_t>(v)});
              },
          })
      );
      return wrap;
    }

    void addCapsuleGroupInspector(
        Flex& body, const std::vector<std::string>& laneListPath, const BarWidgetEditorContext& ctx
    ) {
      if (ctx.editingCapsuleGroupId.empty() || laneListPath.size() < 2 || laneListPath[0] != "bar") {
        return;
      }
      const std::string groupId = ctx.editingCapsuleGroupId;
      const std::vector<std::string> groupPath = capsuleGroupPathForLanePath(laneListPath);
      if (groupPath.empty()) {
        return;
      }
      const std::vector<BarCapsuleGroupStyle> groups = capsuleGroupsForLanePath(ctx.config, laneListPath);
      const BarCapsuleGroupStyle* stylePtr = findCapsuleGroupStyle(groups, groupId);
      if (stylePtr == nullptr) {
        if (ctx.closeHostedEditor) {
          ctx.closeHostedEditor();
        }
        return;
      }
      const BarCapsuleGroupStyle style = *stylePtr;
      const std::size_t memberCount = stylePtr->members.size();

      body.addChild(makeSettingSubtitleLabel(
          i18n::tr("settings.entities.widget.group.members", "count", std::to_string(memberCount)), ctx.scale
      ));

      // Commits a mutated copy of the group style vector.
      const auto mutateGroup = [setOverride = ctx.setOverride, groups, groupPath,
                                groupId](const std::function<void(BarCapsuleGroupStyle&)>& fn) {
        std::vector<BarCapsuleGroupStyle> updated = groups;
        for (auto& g : updated) {
          if (g.id == groupId) {
            fn(g);
            break;
          }
        }
        setOverride(groupPath, updated);
      };

      // Controls use the standard settings row (ctx.makeRow), matching the per-widget settings editor.
      auto panel = ui::column({
          .align = FlexAlign::Stretch,
          .gap = Style::spaceXs * ctx.scale,
      });
      Flex* panelPtr = panel.get();

      const auto groupEntry = [&](std::string_view field) {
        const std::string base = std::string("settings.entities.widget.group.") + std::string(field);
        std::vector<std::string> fieldPath = groupPath;
        fieldPath.push_back(groupId);
        fieldPath.emplace_back(field);
        return SettingEntry{
            .section = SettingsSection::Bar,
            .group = "capsule-group",
            .title = i18n::tr(base),
            .subtitle = i18n::tr(base + "-description"),
            .path = std::move(fieldPath),
            .control = {},
            .searchText = {},
        };
      };

      panel->addChild(makeMiniSectionHeader(i18n::tr("settings.entities.widget.group.style"), ctx.scale, false));

      ctx.makeRow(
          *panelPtr, groupEntry("fill"),
          makeGroupColorControl(
              ctx, colorSpecConfigValue(style.fill), false, [mutateGroup](std::optional<ColorSpec> c) {
                if (c.has_value()) {
                  mutateGroup([&](BarCapsuleGroupStyle& g) { g.fill = *c; });
                }
              }
          )
      );
      ctx.makeRow(
          *panelPtr, groupEntry("border"),
          makeGroupColorControl(
              ctx, optionalColorSpecConfigValue(style.border), true, [mutateGroup](std::optional<ColorSpec> c) {
                mutateGroup([&](BarCapsuleGroupStyle& g) {
                  g.borderSpecified = true;
                  g.border = c;
                });
              }
          )
      );
      ctx.makeRow(
          *panelPtr, groupEntry("foreground"),
          makeGroupColorControl(
              ctx, optionalColorSpecConfigValue(style.foreground), true, [mutateGroup](std::optional<ColorSpec> c) {
                mutateGroup([&](BarCapsuleGroupStyle& g) { g.foreground = c; });
              }
          )
      );
      const auto& borderWidthRange = noctalia::config::schema::kBarCapsuleBorderWidthRange;
      ctx.makeRow(
          *panelPtr, groupEntry("border-width"),
          makeGroupSliderControl(
              ctx, static_cast<double>(style.borderWidth), static_cast<double>(*borderWidthRange.min),
              static_cast<double>(*borderWidthRange.max), static_cast<double>(*borderWidthRange.step), false,
              [mutateGroup](double v) {
                mutateGroup([&](BarCapsuleGroupStyle& g) { g.borderWidth = static_cast<float>(v); });
              }
          )
      );
      ctx.makeRow(
          *panelPtr, groupEntry("padding"),
          makeGroupSliderControl(
              ctx, static_cast<double>(style.padding), 0.0, 48.0, 1.0, true, [mutateGroup](double v) {
                mutateGroup([&](BarCapsuleGroupStyle& g) { g.padding = static_cast<float>(v); });
              }
          )
      );
      const BarConfig* laneBar = barForLanePath(ctx.config, laneListPath);
      const BarMonitorOverride* laneOvr = monitorOverrideForLanePath(ctx.config, laneListPath);
      // "Auto" inherits the spacing this lane actually resolves to, monitor override included.
      const std::int32_t inheritedSpacing = laneOvr != nullptr && laneOvr->widgetSpacing.has_value()
          ? *laneOvr->widgetSpacing
          : (laneBar != nullptr ? laneBar->widgetSpacing : 6);
      ctx.makeRow(
          *panelPtr, groupEntry("widget-spacing"),
          makeGroupSpacingControl(
              ctx, style.widgetSpacing, inheritedSpacing, [mutateGroup](std::optional<std::int32_t> s) {
                mutateGroup([&](BarCapsuleGroupStyle& g) { g.widgetSpacing = s; });
              }
          )
      );
      ctx.makeRow(
          *panelPtr, groupEntry("opacity"),
          makeGroupSliderControl(
              ctx, static_cast<double>(style.opacity), 0.0, 1.0, 0.05, false, [mutateGroup](double v) {
                mutateGroup([&](BarCapsuleGroupStyle& g) { g.opacity = static_cast<float>(v); });
              }
          )
      );

      const auto inheritedRadius = static_cast<float>(inheritedCapsuleRadiusForLane(ctx.config, laneListPath));

      ctx.makeRow(
          *panelPtr, groupEntry("radius"),
          makeGroupRadiusControl(ctx, style.radius, inheritedRadius, [mutateGroup](std::optional<float> r) {
            mutateGroup([&](BarCapsuleGroupStyle& g) { g.radius = r; });
          })
      );
      ctx.makeRow(
          *panelPtr, groupEntry("accordion"),
          ui::toggle({
              .checked = style.accordion,
              .scale = ctx.scale,
              .onChange = [mutateGroup](bool checked) {
                mutateGroup([&](BarCapsuleGroupStyle& g) { g.accordion = checked; });
              },
          })
      );
      // Direction only matters while accordion is on; the inspector rebuilds when the toggle commits.
      if (style.accordion) {
        ctx.makeRow(
            *panelPtr, groupEntry("accordion-direction"),
            ui::segmented({
                .options =
                    std::vector<ui::SegmentedOption>{
                        {.label = i18n::tr("settings.options.accordion-direction.end")},
                        {.label = i18n::tr("settings.options.accordion-direction.start")},
                    },
                .selectedIndex =
                    static_cast<std::size_t>(style.accordionDirection == BarAccordionDirection::Start ? 1 : 0),
                .scale = ctx.scale,
                .onChange = [mutateGroup](std::size_t index) {
                  mutateGroup([&](BarCapsuleGroupStyle& g) {
                    g.accordionDirection = index == 1 ? BarAccordionDirection::Start : BarAccordionDirection::End;
                  });
                },
            })
        );
        const auto& accordionMsRange = noctalia::config::schema::kBarCapsuleAccordionMsRange;
        const auto accordionMsMin = static_cast<double>(*accordionMsRange.min);
        const auto accordionMsMax = static_cast<double>(*accordionMsRange.max);
        const auto accordionMsStep = static_cast<double>(*accordionMsRange.step);
        ctx.makeRow(
            *panelPtr, groupEntry("accordion-delay"),
            makeGroupSliderControl(
                ctx, static_cast<double>(style.accordionDelayMs.value_or(0)), accordionMsMin, accordionMsMax,
                accordionMsStep, true, [mutateGroup](double v) {
                  mutateGroup([&](BarCapsuleGroupStyle& g) { g.accordionDelayMs = static_cast<std::int32_t>(v); });
                }
            )
        );
      }

      body.addChild(std::move(panel));
      body.addChild(
          ui::button({
              .text = i18n::tr("settings.entities.widget.group.ungroup"),
              .glyph = "stack-pop",
              .fontSize = Style::fontSizeCaption * ctx.scale,
              .glyphSize = Style::fontSizeCaption * ctx.scale,
              .variant = ButtonVariant::Default,
              .minHeight = Style::controlHeight * ctx.scale,
              .paddingV = Style::spaceXs * ctx.scale,
              .paddingH = Style::spaceSm * ctx.scale,
              .radius = Style::scaledRadiusSm(ctx.scale),
              .onClick = [setOverrides = ctx.setOverrides, groupId, groupPath, laneListPath, config = &ctx.config,
                          closeHostedEditor = ctx.closeHostedEditor] {
                std::vector<BarCapsuleGroupStyle> currentGroups = capsuleGroupsForLanePath(*config, laneListPath);
                const BarCapsuleGroupStyle* g = findCapsuleGroupStyle(currentGroups, groupId);
                if (g == nullptr) {
                  if (closeHostedEditor) {
                    closeHostedEditor();
                  }
                  return;
                }
                if (groupPath.empty()) {
                  return;
                }
                const std::vector<std::string> members = g->members;
                std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> batch;
                // Replace the group token with its members in whichever lane holds it.
                const std::string token = makeCapsuleGroupToken(groupId);
                for (const auto* laneKey : {"start", "center", "end"}) {
                  std::vector<std::string> lanePath = pathWithLastSegment(laneListPath, laneKey);
                  std::vector<std::string> lane = barWidgetItemsForPath(*config, lanePath);
                  const auto it = std::ranges::find(lane, token);
                  if (it == lane.end()) {
                    continue;
                  }
                  const std::size_t pos = static_cast<std::size_t>(it - lane.begin());
                  lane.erase(lane.begin() + static_cast<std::ptrdiff_t>(pos));
                  lane.insert(lane.begin() + static_cast<std::ptrdiff_t>(pos), members.begin(), members.end());
                  batch.emplace_back(lanePath, lane);
                }
                std::vector<BarCapsuleGroupStyle> remaining;
                for (const auto& gx : currentGroups) {
                  if (gx.id != groupId) {
                    remaining.push_back(gx);
                  }
                }
                batch.emplace_back(groupPath, remaining);
                setOverrides(std::move(batch));
                if (closeHostedEditor) {
                  closeHostedEditor();
                }
              },
          })
      );
    }

    enum class LaneSide { Left, Center, Right, Top, Bottom };

    LaneSide laneSide(const Config& cfg, const std::vector<std::string>& lanePath) {
      const std::string& lane = lanePath.back();
      if (lane == "center") {
        return LaneSide::Center;
      }
      std::string position;
      if (const auto* bar = findBar(cfg, lanePath[1]); bar != nullptr) {
        position = bar->position;
        if (lanePath.size() >= 5 && lanePath[2] == "monitor") {
          if (const auto* ovr = findMonitorOverride(*bar, lanePath[3]); ovr != nullptr) {
            position = ovr->position.value_or(position);
          }
        }
      }
      const bool vertical = position == "left" || position == "right";
      if (lane == "start") {
        return vertical ? LaneSide::Top : LaneSide::Left;
      }
      return vertical ? LaneSide::Bottom : LaneSide::Right;
    }

  } // namespace

  bool isBarWidgetListPath(const std::vector<std::string>& path) {
    if (path.size() < 3 || path.front() != "bar") {
      return false;
    }
    const auto& key = path.back();
    return key == "start" || key == "center" || key == "end";
  }

  bool isFirstBarWidgetListPath(const std::vector<std::string>& path) {
    return isBarWidgetListPath(path) && path.back() == "start";
  }

  void buildWidgetInspectorBody(
      Flex& body, const std::vector<std::string>& laneListPath, const BarWidgetEditorContext& ctx
  ) {
    addInspectorPane(body, laneListPath, ctx);
  }

  void
  buildCapsuleGroupBody(Flex& body, const std::vector<std::string>& laneListPath, const BarWidgetEditorContext& ctx) {
    addCapsuleGroupInspector(body, laneListPath, ctx);
  }

  std::string barLaneLabel(const Config& cfg, const std::vector<std::string>& lanePath) {
    if (lanePath.size() < 3) {
      return {};
    }
    switch (laneSide(cfg, lanePath)) {
    case LaneSide::Left:
      return i18n::tr("settings.entities.widget.lanes.left");
    case LaneSide::Center:
      return i18n::tr("settings.entities.widget.lanes.center");
    case LaneSide::Right:
      return i18n::tr("settings.entities.widget.lanes.right");
    case LaneSide::Top:
      return i18n::tr("settings.entities.widget.lanes.top");
    case LaneSide::Bottom:
      return i18n::tr("settings.entities.widget.lanes.bottom");
    }
    return {};
  }

  Flex* addBarWidgetLaneEditor(Flex& content, const SettingEntry& entry, const BarWidgetEditorContext& ctx) {
    Flex& section = *static_cast<Flex*>(content.addChild(pieces::thirds(ctx.scale)));
    bool canDrag = false;

    auto zones = std::make_shared<std::vector<DropZone>>();

    // Wires a drag handle so its card can be dragged between any registered zone (lane or group).
    auto wireDrag = [&ctx, zones, laneListPath = entry.path](
                        Button& handle, Button* handlePtr, Flex* cardPtr, std::size_t homeZoneIndex,
                        std::size_t itemIndex
                    ) {
      auto dragState = std::make_shared<LaneWidgetDragState>();
      handle.setOnPress([dragState, cardPtr, zones, config = &ctx.config, laneListPath, setOverride = ctx.setOverride,
                         setOverrides = ctx.setOverrides, homeZoneIndex,
                         itemIndex](float localX, float localY, bool pressed) {
        const auto clearHighlight = [&] {
          if (dragState->highlightZoneIndex.has_value() && dragState->highlightItemIndex.has_value()) {
            setCardCombineHighlight(*zones, *dragState->highlightZoneIndex, *dragState->highlightItemIndex, false);
          }
          dragState->highlightZoneIndex = std::nullopt;
          dragState->highlightItemIndex = std::nullopt;
        };
        if (pressed) {
          dragState->active = true;
          dragState->moved = false;
          dragState->startLocalX = localX;
          dragState->startLocalY = localY;
          dragState->lastLocalX = localX;
          dragState->lastLocalY = localY;
          dragState->targetZoneIndex = std::nullopt;
          dragState->targetInsertionIndex = std::nullopt;
          dragState->combineZoneIndex = std::nullopt;
          dragState->combineItemIndex = std::nullopt;
          clearHighlight();
          cardPtr->setOpacity(0.72F);
          hideDropIndicators(*zones);
          return;
        }
        if (!dragState->active) {
          return;
        }
        dragState->active = false;
        cardPtr->setOpacity(1.0F);
        clearHighlight();
        hideDropIndicators(*zones);
        if (!dragState->moved) {
          return;
        }
        if (dragState->combineZoneIndex.has_value() && dragState->combineItemIndex.has_value()) {
          createGroupByCombine(
              *config, *zones, homeZoneIndex, itemIndex, *dragState->combineZoneIndex, *dragState->combineItemIndex,
              setOverrides
          );
          return;
        }
        if (!dragState->targetZoneIndex.has_value() || !dragState->targetInsertionIndex.has_value()) {
          return;
        }
        performZoneMove(
            *config, laneListPath, *zones, homeZoneIndex, itemIndex, *dragState->targetZoneIndex,
            *dragState->targetInsertionIndex, setOverride, setOverrides
        );
      });
      handle.setOnPointerMotion([dragState, handlePtr, zones, homeZoneIndex, itemIndex,
                                 scale = ctx.scale](float localX, float localY) {
        if (!dragState->active) {
          return;
        }
        dragState->lastLocalX = localX;
        dragState->lastLocalY = localY;
        if (std::hypot(localX - dragState->startLocalX, localY - dragState->startLocalY)
            >= Style::dragStartThreshold * scale) {
          dragState->moved = true;
        }
        if (!dragState->moved) {
          return;
        }
        const auto clearHighlight = [&] {
          if (dragState->highlightZoneIndex.has_value() && dragState->highlightItemIndex.has_value()) {
            setCardCombineHighlight(*zones, *dragState->highlightZoneIndex, *dragState->highlightItemIndex, false);
          }
          dragState->highlightZoneIndex = std::nullopt;
          dragState->highlightItemIndex = std::nullopt;
        };
        const auto clear = [&] {
          dragState->targetZoneIndex = std::nullopt;
          dragState->targetInsertionIndex = std::nullopt;
          dragState->combineZoneIndex = std::nullopt;
          dragState->combineItemIndex = std::nullopt;
          clearHighlight();
          hideDropIndicators(*zones);
        };
        float absX = 0.0F;
        float absY = 0.0F;
        Node::absolutePosition(handlePtr, absX, absY);
        const float sceneX = absX + localX;
        const float sceneY = absY + localY;
        const auto targetZone = zoneAtScenePoint(*zones, sceneX, sceneY);
        if (!targetZone.has_value() || *targetZone >= zones->size()) {
          clear();
          return;
        }
        const DropZone& zone = (*zones)[*targetZone];
        if (zone.itemNodes == nullptr || zone.container == nullptr || zone.indicator == nullptr) {
          clear();
          return;
        }

        // Combine: a loose widget dropped onto the middle of another loose widget forms a new group.
        const bool draggedIsLooseWidget = homeZoneIndex < zones->size()
            && !(*zones)[homeZoneIndex].isGroup
            && itemIndex < (*zones)[homeZoneIndex].items.size()
            && !isCapsuleGroupToken((*zones)[homeZoneIndex].items[itemIndex]);
        if (!zone.isGroup && draggedIsLooseWidget) {
          if (const auto hovered = hoveredItemBand(sceneY, *zone.itemNodes); hovered.has_value()) {
            const std::size_t hoveredIdx = hovered->first;
            const bool onMiddle = hovered->second;
            const bool sameItem = *targetZone == homeZoneIndex && hoveredIdx == itemIndex;
            const bool hoveredIsWidget = hoveredIdx < zone.items.size() && !isCapsuleGroupToken(zone.items[hoveredIdx]);
            if (onMiddle && hoveredIsWidget && !sameItem) {
              if (dragState->highlightZoneIndex != *targetZone || dragState->highlightItemIndex != hoveredIdx) {
                clearHighlight();
                setCardCombineHighlight(*zones, *targetZone, hoveredIdx, true);
                dragState->highlightZoneIndex = targetZone;
                dragState->highlightItemIndex = hoveredIdx;
              }
              dragState->combineZoneIndex = targetZone;
              dragState->combineItemIndex = hoveredIdx;
              dragState->targetZoneIndex = std::nullopt;
              dragState->targetInsertionIndex = std::nullopt;
              hideDropIndicators(*zones);
              return;
            }
          }
        }

        // Insertion (between items / into a group).
        clearHighlight();
        dragState->combineZoneIndex = std::nullopt;
        dragState->combineItemIndex = std::nullopt;
        const std::size_t insertion = insertionIndexForSceneY(sceneY, *zone.itemNodes);
        if (insertionWouldNotMove(homeZoneIndex, *targetZone, itemIndex, insertion)) {
          dragState->targetZoneIndex = std::nullopt;
          dragState->targetInsertionIndex = std::nullopt;
          hideDropIndicators(*zones);
          return;
        }
        dragState->targetZoneIndex = targetZone;
        dragState->targetInsertionIndex = insertion;
        hideDropIndicators(*zones);
        updateDropIndicator(*zone.indicator, *zone.container, *zone.itemNodes, insertion, scale);
      });
    };

    // Looks like ReorderController::makeHandle; the drag itself crosses lanes and groups.
    auto makeDragHandle = [&ctx, &wireDrag](Flex* cardPtr, std::size_t homeZoneIndex, std::size_t itemIndex) {
      Button* handlePtr = nullptr;
      auto handle = ui::button({
          .out = &handlePtr,
          .glyph = "grip-vertical",
          .glyphSize = Tokens::sizeSymbolInline * ctx.scale,
          .variant = ButtonVariant::Ghost,
          .tooltip = i18n::tr("settings.entities.widget.group.drag"),
          .minWidth = Tokens::spaceP20 * ctx.scale,
          .minHeight = Tokens::sizeControlS * ctx.scale,
          .padding = 0.0F,
          .configure = [](Button& button) {
            button.setCursorShape(CursorShape::Grab);
            button.setGlyphColor(colorSpecFromRole(ColorRole::Label3));
          },
      });
      wireDrag(*handle, handlePtr, cardPtr, homeZoneIndex, itemIndex);
      return handle;
    };

    // The name, which opens the settings of what it names.
    auto makeOpener = [&ctx](std::unique_ptr<Label> title, const std::string& name, std::function<void()> open) {
      return ui::button({
          .contentAlign = ButtonContentAlign::Start,
          .variant = ButtonVariant::Ghost,
          .customPalette = rovingRowPalette(),
          .minHeight = Tokens::sizeControlS * ctx.scale,
          .paddingV = 0.0F,
          .paddingH = Tokens::spaceP4 * ctx.scale,
          .gap = Tokens::spaceP4 * ctx.scale,
          .radius = Style::scaledRadiusSm(ctx.scale),
          .flexGrow = 1.0F,
          .onClick = std::move(open),
          .configure = [&](Button& button) {
            button.setAccessible({.role = AccessibleRole::Button, .name = name, .actionName = "press"});
            title->setFlexGrow(1.0F);
            title->setEllipsize(TextEllipsize::End);
            button.addChild(std::move(title));
          },
      });
    };

    // Builds a draggable widget card (used for both loose lane widgets and group members).
    auto makeWidgetCard = [&ctx, &makeDragHandle, &makeOpener, &entry](
                              const std::string& name, std::size_t homeZoneIndex, std::size_t itemIndex, bool inherited,
                              std::string_view removeGlyph, std::function<void()> removeAction
                          ) -> std::unique_ptr<Flex> {
      const auto info = widgetReferenceInfo(ctx.config, name, false);
      auto card = ui::column({
          .align = FlexAlign::Stretch,
          .radius = Style::scaledRadiusMd(ctx.scale),
          .border = clearColorSpec(),
          .borderWidth = Style::borderWidth,
      });
      auto* cardPtr = card.get();

      auto row = std::make_unique<QuietRow>(ctx.scale);
      if (!inherited) {
        row->addChild(makeDragHandle(cardPtr, homeZoneIndex, itemIndex));
      }
      if (info.kind == WidgetReferenceKind::Plugin) {
        row->addChild(page_rows::symbol("puzzle", Tokens::sizeSymbolInline * ctx.scale, ColorRole::Accent));
      } else if (info.kind == WidgetReferenceKind::Unknown) {
        row->addChild(page_rows::symbol("help-circle", Tokens::sizeSymbolInline * ctx.scale, ColorRole::Danger));
      }
      auto title = makeLabel(info.title, Style::fontSizeBody * ctx.scale, colorSpecFromRole(ColorRole::Label1));
      title->setMaxLines(1);
      if (widgetTypeForReference(ctx.config, name).empty()) {
        title->setFlexGrow(1.0F);
        row->addChild(std::move(title));
      } else {
        row->addChild(
            makeOpener(std::move(title), info.title, [open = ctx.openWidgetInspector, path = entry.path, name] {
              if (open) {
                open(path, name);
              }
            })
        );
      }
      if (!inherited && removeAction) {
        row->addQuiet(
            page_rows::iconButton(
                removeGlyph,
                removeGlyph == "stack-pop" ? i18n::tr("settings.entities.widget.group.remove-from-group")
                                           : i18n::tr("settings.entities.widget.group.remove-widget"),
                ctx.scale, std::move(removeAction)
            ),
            ctx.scale
        );
      }
      {
        bool widgetEnabled = true;
        if (auto it = ctx.config.widgets.find(name); it != ctx.config.widgets.end()) {
          widgetEnabled = it->second.getBool("enabled", true);
        }
        row->addChild(ctx.makeToggle(widgetEnabled, {"widget", name, "enabled"}, std::nullopt));
      }
      card->addChild(std::move(row));
      return card;
    };

    for (const auto laneKey : kLaneKeys) {
      auto lanePath = pathWithLastSegment(entry.path, std::string(laneKey));
      const auto laneItems = barWidgetItemsForPath(ctx.config, lanePath);
      // Lane content includes the styles of the capsule groups it holds, so an edit that only lands
      // in the scope's capsule_group array still marks its lane as overridden.
      const bool overridden = ctx.configService != nullptr && ctx.configService->hasEffectiveBarLaneOverride(lanePath);
      const bool hasGuiOverride = ctx.configService != nullptr && ctx.configService->hasOverride(lanePath);
      const bool monitorLaneExplicit = monitorWidgetListHasExplicitValue(ctx.config, lanePath);
      const bool inherited = isMonitorWidgetListPath(lanePath) && !monitorLaneExplicit;

      // The lane's title row carries its badge, Customize and reset.
      auto trailing = ui::row(
          {.align = FlexAlign::Center, .gap = Style::spaceXs * ctx.scale, .minHeight = Style::controlHeight * ctx.scale}
      );
      if (inherited) {
        trailing->addChild(
            ui::row(
                {
                    .align = FlexAlign::Center,
                    .paddingV = 0,
                    .paddingH = Style::spaceXs * ctx.scale,
                    .fill = colorSpecFromRole(ColorRole::Fill2),
                    .radius = Style::scaledRadiusSm(ctx.scale),
                },
                makeLabel(
                    i18n::tr("settings.badges.inherited"), Style::fontSizeCaption * ctx.scale,
                    colorSpecFromRole(ColorRole::Label2), FontWeight::Bold
                )
            )
        );
      }
      if (inherited) {
        trailing->addChild(
            ui::button({
                .text = i18n::tr("settings.entities.widget.lanes.customize"),
                .fontSize = Style::fontSizeCaption * ctx.scale,
                .variant = ButtonVariant::Ghost,
                .minHeight = Style::controlHeight * ctx.scale,
                .paddingV = Style::spaceXs * ctx.scale,
                .paddingH = Style::spaceSm * ctx.scale,
                .radius = Style::scaledRadiusSm(ctx.scale),
                .onClick = [setOverride = ctx.setOverride, items = laneItems, path = lanePath] {
                  setOverride(path, items);
                },
            })
        );
      }
      // Reset reverts the whole lane: its widget list and the capsule groups it holds.
      if (overridden || (monitorLaneExplicit && hasGuiOverride)) {
        trailing->addChild(ctx.makeResetActionButton(lanePath, [resetBarLane = ctx.resetBarLane, lanePath] {
          resetBarLane(lanePath);
        }));
      }
      if (!inherited) {
        trailing->addChild(
            page_rows::iconButton(
                "add", i18n::tr("settings.entities.widget.add"), ctx.scale,
                [&editingWidgetName = ctx.editingWidgetName, &renamingWidgetName = ctx.renamingWidgetName,
                 &pendingDeleteWidgetSettingPath = ctx.pendingDeleteWidgetSettingPath,
                 openWidgetAddPopup = ctx.openWidgetAddPopup, lanePath] {
                  editingWidgetName.clear();
                  renamingWidgetName.clear();
                  pendingDeleteWidgetSettingPath.clear();
                  if (openWidgetAddPopup) {
                    openWidgetAddPopup(lanePath);
                  }
                }
            )
        );
      }
      // The whole piece takes a drop, also below its last widget.
      auto laneColumn = ui::column({.align = FlexAlign::Stretch, .flexGrow = 1.0F});
      Flex* lane = laneColumn.get();
      section.addChild(
          pieces::titled(
              barLaneLabel(ctx.config, lanePath), std::move(laneColumn), ctx.scale, pieces::Room::Full,
              std::move(trailing)
          )
      );

      auto dropIndicator = ui::box({
          .fill = colorSpecFromRole(ColorRole::Accent),
          .radius = std::max(1.0F, 1.5F * ctx.scale),
          .visible = false,
          .participatesInLayout = false,
          .configure = [](Box& box) { box.setZIndex(10); },
      });
      auto* dropIndicatorPtr = dropIndicator.get();
      lane->addChild(std::move(dropIndicator));

      auto laneItemNodes = std::make_shared<std::vector<Flex*>>();
      laneItemNodes->reserve(laneItems.size());
      const std::size_t laneZoneIndex = zones->size();
      zones->push_back(
          DropZone{
              .isGroup = false,
              .lanePath = lanePath,
              .groupId = {},
              .items = laneItems,
              .container = lane,
              .indicator = dropIndicatorPtr,
              .itemNodes = laneItemNodes,
          }
      );

      const std::vector<BarCapsuleGroupStyle> laneGroups = capsuleGroupsForLanePath(ctx.config, lanePath);
      for (std::size_t i = 0; i < laneItems.size(); ++i) {
        const std::string& entryName = laneItems[i];

        // Group token → render a container holding its members; members are dragged in/out of it.
        if (isCapsuleGroupToken(entryName)) {
          const std::string gid = capsuleGroupTokenId(entryName);
          const BarCapsuleGroupStyle* group = findCapsuleGroupStyle(laneGroups, gid);
          if (group == nullptr) {
            auto orphan = ui::column({
                .align = FlexAlign::Center,
                .gap = Style::spaceXs * ctx.scale,
                .paddingV = Style::spaceXs * ctx.scale,
                .paddingH = Style::spaceSm * ctx.scale,
                .radius = Style::scaledRadiusSm(ctx.scale),
                .border = colorSpecFromRole(ColorRole::Danger),
            });
            orphan->addChild(makeLabel(
                i18n::tr("settings.entities.widget.group.orphan"), Style::fontSizeCaption * ctx.scale,
                colorSpecFromRole(ColorRole::Label2), FontWeight::Normal
            ));
            if (!inherited) {
              orphan->addChild(
                  ui::button({
                      .glyph = "close",
                      .glyphSize = Style::fontSizeCaption * ctx.scale,
                      .variant = ButtonVariant::Ghost,
                      .tooltip = i18n::tr("settings.entities.widget.group.remove-orphan"),
                      .minHeight = Style::controlHeight * ctx.scale,
                      .padding = Style::spaceXs * ctx.scale,
                      .radius = Style::scaledRadiusSm(ctx.scale),
                      .onClick = [setOverride = ctx.setOverride, items = laneItems, lanePath, i] mutable {
                        items.erase(items.begin() + static_cast<std::ptrdiff_t>(i));
                        setOverride(lanePath, items);
                      },
                  })
              );
            }
            laneItemNodes->push_back(orphan.get());
            lane->addChild(std::move(orphan));
            continue;
          }

          // Tint the container by the group's own fill so groups with different colors are distinguishable.
          // A color meant to blend into surfaces (e.g. surface_container) can't separate the box from the lane,
          // so fall back to a neutral border + slight surface lift when the fill is too close to the lane.
          const Color groupFillColor = resolveColorSpec(group->fill);
          const Color laneBgColor = colorForRole(ColorRole::Fill2);
          const float dr = groupFillColor.r - laneBgColor.r;
          const float dg = groupFillColor.g - laneBgColor.g;
          const float db = groupFillColor.b - laneBgColor.b;
          const bool fillDistinct = std::sqrt(dr * dr + dg * dg + db * db) >= 0.15F;
          ColorSpec groupFillTint;
          ColorSpec groupBorder;
          if (fillDistinct) {
            groupFillTint = group->fill;
            groupFillTint.alpha *= 0.15F;
            groupBorder = group->fill; // full opacity
          } else {
            groupFillTint = colorSpecFromRole(ColorRole::Fill2); // slight neutral lift
            groupBorder = colorSpecFromRole(ColorRole::Stroke);     // full opacity
          }
          auto container = ui::column({
              .align = FlexAlign::Stretch,
              .gap = Style::spaceXs * ctx.scale,
              .padding = Style::spaceXs * ctx.scale,
              .fill = groupFillTint,
              .radius = Style::scaledRadiusSm(ctx.scale),
              .border = groupBorder,
              .opacity = group->enabled ? 1.0F : 0.45F,
          });
          auto* containerPtr = container.get();

          auto groupIndicator = ui::box({
              .fill = colorSpecFromRole(ColorRole::Accent),
              .radius = std::max(1.0F, 1.5F * ctx.scale),
              .visible = false,
              .participatesInLayout = false,
              .configure = [](Box& box) { box.setZIndex(10); },
          });
          auto* groupIndicatorPtr = groupIndicator.get();
          container->addChild(std::move(groupIndicator));

          auto groupHeader = std::make_unique<QuietRow>(ctx.scale);
          if (!inherited) {
            groupHeader->addChild(makeDragHandle(containerPtr, laneZoneIndex, i));
          }
          {
            auto groupLabel = makeLabel(
                i18n::tr("settings.entities.widget.group.label"), Style::fontSizeCaption * ctx.scale,
                colorSpecFromRole(ColorRole::Label1), FontWeight::SemiBold
            );
            groupHeader->addChild(makeOpener(
                std::move(groupLabel), i18n::tr("settings.entities.widget.group.label"),
                [open = ctx.openCapsuleGroupInspector, path = entry.path, gid] {
                  if (open) {
                    open(path, gid);
                  }
                }
            ));
          }
          if (!inherited) {
            groupHeader->addQuiet(
                page_rows::iconButton(
                    "stack-pop", i18n::tr("settings.entities.widget.group.ungroup"), ctx.scale,
                    [config = &ctx.config, lanePath, gid, setOverrides = ctx.setOverrides] {
                      std::vector<BarCapsuleGroupStyle> groups = capsuleGroupsForLanePath(*config, lanePath);
                      const BarCapsuleGroupStyle* g = findCapsuleGroupStyle(groups, gid);
                      if (g == nullptr) {
                        return;
                      }
                      const std::vector<std::string> groupPath = capsuleGroupPathForLanePath(lanePath);
                      if (groupPath.empty()) {
                        return;
                      }
                      const std::vector<std::string> members = g->members;
                      std::vector<std::string> laneEntries = barWidgetItemsForPath(*config, lanePath);
                      const std::string token = makeCapsuleGroupToken(gid);
                      const auto it = std::ranges::find(laneEntries, token);
                      if (it != laneEntries.end()) {
                        const std::size_t pos = static_cast<std::size_t>(it - laneEntries.begin());
                        laneEntries.erase(laneEntries.begin() + static_cast<std::ptrdiff_t>(pos));
                        laneEntries.insert(
                            laneEntries.begin() + static_cast<std::ptrdiff_t>(pos), members.begin(), members.end()
                        );
                      }
                      std::vector<BarCapsuleGroupStyle> remaining;
                      for (const auto& x : groups) {
                        if (x.id != gid) {
                          remaining.push_back(x);
                        }
                      }
                      setOverrides({{lanePath, laneEntries}, {groupPath, remaining}});
                    }
                ),
                ctx.scale
            );
          }
          groupHeader->addChild(
              ui::toggle({
                  .checked = group->enabled,
                  .scale = ctx.scale,
                  .onChange = [setOverrides = ctx.setOverrides, groups = laneGroups, lanePathCopy = lanePath, gid,
                               requestRebuild = ctx.requestRebuild](bool enabled) {
                    std::vector<BarCapsuleGroupStyle> updated = groups;
                    for (auto& g : updated) {
                      if (g.id == gid) {
                        g.enabled = enabled;
                        break;
                      }
                    }
                    const std::vector<std::string> groupPath = capsuleGroupPathForLanePath(lanePathCopy);
                    if (!groupPath.empty()) {
                      setOverrides({{groupPath, updated}});
                      if (requestRebuild) {
                        requestRebuild();
                      }
                    }
                  },
              })
          );
          container->addChild(ui::column({.align = FlexAlign::Stretch}, std::move(groupHeader)));

          auto groupItemNodes = std::make_shared<std::vector<Flex*>>();
          const std::size_t groupZoneIndex = zones->size();
          zones->push_back(
              DropZone{
                  .isGroup = true,
                  .lanePath = {},
                  .groupId = gid,
                  .items = group->members,
                  .container = containerPtr,
                  .indicator = groupIndicatorPtr,
                  .itemNodes = groupItemNodes,
              }
          );

          for (std::size_t m = 0; m < group->members.size(); ++m) {
            std::function<void()> eject;
            if (!inherited) {
              eject = [config = &ctx.config, lanePath, gid, name = group->members[m], setOverrides = ctx.setOverrides] {
                takeOutOfGroup(*config, lanePath, gid, name, setOverrides);
              };
            }
            auto memberCard =
                makeWidgetCard(group->members[m], groupZoneIndex, m, inherited, "stack-pop", std::move(eject));
            groupItemNodes->push_back(memberCard.get());
            container->addChild(std::move(memberCard));
          }

          laneItemNodes->push_back(containerPtr);
          lane->addChild(std::move(container));
          continue;
        }

        // Loose widget card.
        std::function<void()> removeClose;
        if (!inherited) {
          auto items = laneItems;
          items.erase(items.begin() + static_cast<std::ptrdiff_t>(i));
          const bool removeInstance = isGuiManagedNamedWidgetInstance(ctx, entryName)
              && !widgetHasPlacementAfterLaneEdit(ctx.config, lanePath, items, entryName);
          removeClose = [setOverride = ctx.setOverride, clearOverride = ctx.clearOverride, items = std::move(items),
                         lanePath, entryName, removeInstance] {
            setOverride(lanePath, items);
            if (removeInstance) {
              clearOverride({"widget", entryName});
            }
          };
        }
        auto card = makeWidgetCard(entryName, laneZoneIndex, i, inherited, "trash", std::move(removeClose));
        laneItemNodes->push_back(card.get());
        lane->addChild(std::move(card));
      }

      if (laneItems.empty()) {
        auto emptyRow = page_rows::row(ctx.scale);
        emptyRow->addChild(makeLabel(
            i18n::tr("settings.entities.widget.lanes.empty"), Style::fontSizeBody * ctx.scale,
            colorSpecFromRole(ColorRole::Label2)
        ));
        lane->addChild(std::move(emptyRow));
      }

      canDrag = canDrag || !inherited;
    }

    if (canDrag) {
      content.addChild(pieces::note(i18n::tr("settings.entities.widget.lanes.group-hint"), ctx.scale));
    }
    return &section;
  }

} // namespace settings
