#pragma once

#include "shell/settings/settings_places.h"
#include "shell/settings/settings_registry.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

class Flex;
class InputArea;
class Label;
class Node;
class ConfigService;
class SettingsControl;
struct DesktopEntry;

namespace settings {

  // Pango line budget for setting descriptions: wrap up to this many lines, then ellipsize.
  inline constexpr int kSettingDescriptionMaxLines = 5;

  [[nodiscard]] std::unique_ptr<Label> makeSettingSubtitleLabel(std::string_view text, float scale);

  struct SearchPickerOpenRequest {
    std::string title;
    std::vector<SelectOption> options;
    std::string selectedValue;
    std::string placeholder;
    std::string emptyText;
    std::vector<std::string> settingPath;
    // When set, replaces the default "empty clears, otherwise set" commit for settingPath.
    // Needed where the chosen option is not itself the stored value.
    std::function<void(const std::string&)> onSelect;
  };

  // "Add App…": the apps the launcher shows, less the ids in `listed`.
  [[nodiscard]] SearchPickerOpenRequest appPickerRequest(
      std::span<const DesktopEntry> entries, std::span<const std::string> listed,
      std::function<void(const std::string&)> onSelect
  );

  class SettingsControlFactory;

  struct SettingsContentContext {
    const Config& config;
    ConfigService* configService = nullptr;
    const SettingsControl* compositorSettings = nullptr;
    float scale = 1.0F;
    std::string_view searchQuery;
    // The page part being drawn (settings_pages.h).
    std::string_view part;
    const BarConfig* selectedBar = nullptr;
    std::string_view selectedMonitorOverride;
    // The open sub-page, whose rows show in place of the page's own; empty = the page.
    std::string_view detail;
    // Key of the row a search result opened; drawn highlighted and scrolled into view.
    std::string_view highlightKey;
    // Section id whose first group is the scroll target, drawn plain and scrolled to the top.
    std::string_view scrollSection;
    std::vector<SelectOption> batteryDeviceOptions;

    std::string& editingWidgetName;
    std::string& editingCapsuleGroupId;
    std::string& pendingDeleteWidgetSettingPath;
    std::string& renamingWidgetName;
    std::string& pendingGestureKey;
    std::string& pendingGestureVerb;
    std::string& actionsExpandedFor;
    std::unordered_map<std::string, std::unordered_set<std::string>>& expandedGroupsByPage;
    // Bindable IPC commands for the gesture action picker: value = command, label = usage,
    // description = the command's --help text.
    std::vector<GestureActionOption> actionCatalog;

    // Opens the page a search result belongs to, with the row highlighted.
    std::function<void(const SettingEntry&)> openSearchResult;
    // Opens a page, or a row its page draws by hand, which it finds by its label.
    std::function<void(const SettingsPlace&)> openPlace;
    std::function<void()> requestRebuild;
    std::function<void()> requestContentRebuild;
    std::function<void()> resetContentScroll;
    std::function<void(Node*)> setScrollTarget;
    // Holds the search highlight on the row a search opened, then fades it out.
    // Fades a lit row or piece to `rest`, the fill it has otherwise.
    std::function<void(Flex&, const ColorSpec& rest)> fadeHighlight;
    std::function<void(const Node&)> scrollContentToTop;
    std::function<void(InputArea*)> focusArea;
    std::function<void(const std::vector<std::string>&)> openBarWidgetAddPopup;
    std::function<void(SearchPickerOpenRequest request)> openSearchPickerPopup;
    std::function<void(std::vector<std::string>, ConfigOverrideValue)> setOverride;
    std::function<void(std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>)> setOverrides;
    std::function<void(std::vector<std::string>)> clearOverride;
    std::function<void(std::vector<std::vector<std::string>>)> clearOverrides;
    // Sets and clears in one commit; a set wins over a clear of the same path, a restored stash over both.
    std::function<void(
        std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>, std::vector<std::vector<std::string>>,
        std::vector<OverrideStash>
    )>
        mutateOverrides;
    std::function<void(std::vector<std::string>)> resetBarLane;
    std::function<void(std::string, std::string, std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>)>
        renameWidgetInstance;

    std::function<void(std::size_t)> openSessionActionEntryEditor;
    std::function<void(std::size_t)> openNotificationFilterEntryEditor;
    // Null when the app has no icon that loads.
    std::function<std::unique_ptr<Node>(const DesktopEntry&, float size)> appIcon;
    std::function<void(std::vector<std::string> laneListPath, std::string widgetName)> openWidgetInspectorEditor;
    std::function<void(std::vector<std::string> laneListPath, std::string groupId)> openCapsuleGroupEditor;

    std::function<void(std::size_t, Label*)> registerSessionActionSummaryLabel;
    std::function<void(std::shared_ptr<std::vector<SessionPanelActionConfig>>)> bindSessionActionsEditState;

    std::function<void()> closeHostedEditor;
    std::function<void(std::string, std::string, std::string, std::function<void()>)> confirmDelete;
    bool supportsTaskbarWorkspaceGrouping = true;
  };

  // Global search: a list of matching rows from every page; a result opens its page.
  std::size_t
  addSettingsSearchResults(Flex& content, const std::vector<SettingEntry>& registry, const SettingsContentContext& ctx);

  std::size_t
  addSettingsContentSections(Flex& content, const std::vector<SettingEntry>& registry, SettingsContentContext ctx);

  // The power menu's actions: drag to order, press a name for its settings, switch it off; then the row that adds one.
  void addSessionActionRows(Flex& card, SettingsControlFactory& factory, const SettingEntry& entry);
  void buildSessionActionEntryDetailContent(
      Flex& parent, SettingsContentContext& ctx, SessionPanelActionConfig& row, const std::function<void()>& persist
  );
  void buildNotificationFilterEntryDetailContent(
      Flex& parent, SettingsContentContext& ctx, NotificationFilterConfig& row, const std::function<void()>& persist
  );

} // namespace settings
