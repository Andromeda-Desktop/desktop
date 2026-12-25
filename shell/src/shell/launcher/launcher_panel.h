#pragma once

#include "core/timer_manager.h"
#include "launcher/launcher_actions.h"
#include "launcher/launcher_provider.h"
#include "launcher/search_broker.h"
#include "launcher/usage_tracker.h"
#include "render/core/thumbnail_service.h"
#include "shell/launcher/launcher_view.h"
#include "shell/panel/panel.h"
#include "system/desktop_entry.h"
#include "system/icon_resolver.h"
#include "ui/signal.h"

#include <array>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class ContextMenuPopup;
struct ContextMenuControlEntry;
class DragIconSurface;
class AccountsService;
class Button;
class Flex;
class InputArea;
class Glyph;
class Image;
class Input;
class Label;
class Node;
class LauncherResultAdapter;
class LauncherAppGridAdapter;
class LauncherStartCardAdapter;
struct LauncherStartCard;
class FilesProvider;
class SnippetProvider;
class LauncherSectionsAdapter;
class Renderer;
class Segmented;
class Separator;
class SettingsControl;
class ScrollView;
class VirtualGridView;
class VirtualListView;
class ConfigService;
class AsyncTextureCache;

namespace launcher_detail {
  struct LauncherListStyle;

  // What a row's slider does; the panel owns it and outlives the rows.
  struct LauncherRowControls {
    std::function<void(std::size_t, double)> move;
    std::function<void(std::size_t)> settle;
  };
}

class LauncherPanel : public Panel {
public:
  LauncherPanel(ConfigService* config, AccountsService* accounts, AsyncTextureCache* asyncTextures);
  ~LauncherPanel() override;

  void addProvider(std::unique_ptr<LauncherProvider> provider);
  // Drop every dynamically-registered (plugin-backed) provider, so the enabled
  // plugin set can be re-applied without disturbing the built-in providers.
  void clearDynamicProviders();
  // Drop providers whose stable id starts with `prefix` (e.g. config-driven "dmenu.").
  void clearProvidersWithIdPrefix(std::string_view prefix);
  // Restrict the next open to a single provider (stdin/dmenu session). When set,
  // onInputChanged queries only that provider and skips prefix routing/overview.
  // Cleared on close.
  void setScopedProvider(std::string_view providerId, std::string_view placeholder = {});

  void create() override;
  void onOpen(std::string_view context) override;
  [[nodiscard]] std::string handoffContext() const override;
  void onClose() override;
  [[nodiscard]] bool interceptPointerEvent(const PointerEvent& event, float width, float height) override;
  void onIconThemeChanged() override;

  void clearUsage();
  void syncUsageOrderingState();

  // Invoked after a terminal close when the activation copied text and the provider
  // supports auto-paste. The host schedules virtual-keyboard paste (clipboard path).
  void setCopiedActivationCallback(std::function<void(bool isImage)> callback) { m_onCopiedActivation = std::move(callback); }

  void setOnAppLaunchCallback(std::function<void()> callback) { m_onAppLaunch = std::move(callback); }
  // The default Files app and the action that opens a new window of it, for the Start footer's folder button.
  struct DefaultApp {
    DesktopEntry entry;
    std::optional<DesktopAction> action;
  };
  void setDefaultFilesResolver(std::function<std::optional<DefaultApp>()> resolver) {
    m_defaultFiles = std::move(resolver);
  }
  // Open windows of the app behind a desktop entry path; none hides Quit.
  void setWindowCounter(std::function<std::size_t(const std::string&)> counter) { m_windowCounter = std::move(counter); }
  // Closes every window of the app behind a desktop entry path; `force` ends the app at once.
  void setQuitAppCallback(std::function<void(const std::string& entryPath, bool force)> callback) {
    m_quitApp = std::move(callback);
  }
  // Pictures of the files a search finds.
  void setThumbnails(ThumbnailService& thumbnails);
  // "Add to Desktop" in the app menu (shown while desktop icons are on) and app drags dropped on the desktop.
  // The compositor's shortcuts, for "Set Key"; nullptr when it reports none.
  void setCompositorKeys(std::function<SettingsControl*()> compositor) { m_compositorKeys = std::move(compositor); }
  // Runs a result of an earlier search without opening the launcher, as its key does: a switch flips, the others do
  // what Enter does. False when it is gone.
  bool runResult(std::string_view providerId, const std::string& id);
  void setAddToDesktopCallback(std::function<void(const std::filesystem::path&)> callback) {
    m_addToDesktop = std::move(callback);
  }

  [[nodiscard]] float preferredWidth() const override;
  [[nodiscard]] float preferredHeight() const override;
  [[nodiscard]] bool fitsContentHeight() const noexcept override { return usesBrowserLayout() || usesStartLayout(); }
  [[nodiscard]] bool centersWithCenterLane() const override { return usesStartLayout(); }
  [[nodiscard]] float centerTopFraction() const noexcept override { return usesBrowserLayout() ? 0.2F : 0.0F; }
  [[nodiscard]] bool padsContent() const noexcept override { return !usesBrowserLayout() && !usesStartLayout(); }
  // The search sheet is one glass piece: the search line, the list and what stands beside it.
  [[nodiscard]] bool usesGlassPieces() const override { return usesBrowserLayout(); }
  [[nodiscard]] bool pieceIsSheet() const override { return usesBrowserLayout(); }
  [[nodiscard]] float sheetPieceRadius(float height) const override;
  // proto P19: the pieces grow out of the launcher button and return into it.
  [[nodiscard]] PiecePour piecePour() const override { return {.towardLeft = true, .motion = PourMotion::Scale}; }
  [[nodiscard]] float measureContentHeight(Renderer& renderer, float contentWidth) override;
  [[nodiscard]] LayerShellKeyboard keyboardMode() const override { return LayerShellKeyboard::Exclusive; }
  [[nodiscard]] InputArea* initialFocusArea() const override;
  [[nodiscard]] bool handleGlobalKey(std::uint32_t sym, std::uint32_t modifiers, bool pressed, bool preedit) override;
  [[nodiscard]] PanelPlacement panelPlacement() const noexcept override;
  [[nodiscard]] bool ignorePointerEvent() const override;
  [[nodiscard]] bool isContextActive(std::string_view context) const override;

private:
  friend class LauncherPanelTestAccess;

  enum ActiveCategoryType { All, Pinned, RecentlyUsed, Category, Other };
  enum class ResultsTransition : std::uint8_t { None, NavigationForward, NavigationBackward };

  struct CategoryFilterSlot {
    ActiveCategoryType type;
    std::size_t categoryIndex = 0;
  };

  struct BrowserViewState {
    ActiveCategoryType categoryType = All;
    std::size_t categorySlotIndex = 0;
    std::string category;
    std::string query;
    std::string providerViewId;
  };

  void onPanelCardOpacityChanged(float opacity) override;
  void doLayout(Renderer& renderer, float width, float height) override;
  void doUpdate(Renderer& renderer) override;
  void onInputChanged(const std::string& text);
  void setQuery(const std::string& query);
  // Re-gather the current query, preserving the selected result by identity.
  void reapplyCurrentQuery();
  // A plugin provider delivered fresh async results — re-gather if the panel is open.
  void onProviderResultsChanged(const LauncherProvider& provider);
  void refreshResults();
  void activateAt(std::size_t index);
  void openDefaultFiles(const Node& source);
  void activateSelected();
  bool handleKeyEvent(std::uint32_t sym, std::uint32_t modifiers);
  void applyEmptyState();
  void bindDetailResult();
  [[nodiscard]] bool shouldUseDetailPresentation() const;
  [[nodiscard]] bool startsWithLauncherPrefix(std::string_view text) const;
  void applyProviderConfig(LauncherProvider& provider) const;
  void finishActivation(LauncherProvider& provider, const std::string& resultId, bool copied, bool appLaunch = false);
  [[nodiscard]] std::vector<LauncherResult> providerOverviewResults(std::string_view text) const;
  // What the result at `index` can do, the Enter action first; an app's own actions come from its desktop entry.
  [[nodiscard]] std::vector<LauncherAction> actionsFor(std::size_t index) const;
  // Runs one of actionsFor(index). False when it did nothing.
  bool runAction(std::size_t index, std::string_view actionId);
  LauncherActionOutcome runAppAction(const LauncherResult& result, std::string_view actionId);
  bool runSecondAction(std::size_t index);
  bool runActionKey(std::size_t index, LauncherActionKey key);
  // An action that cannot be undone: the first pick asks in the row's title, the second returns true.
  bool confirmPick(std::size_t index, std::string_view id);
  void clearConfirm();
  [[nodiscard]] launcher_detail::LauncherListStyle rowStyle() const;
  [[nodiscard]] LauncherProvider* providerOf(const LauncherResult& result) const;
  // Enter or a click on a result with a control: flips the switch, starts the level, opens the choices.
  void activateControl(std::size_t index);
  bool moveControl(std::size_t index, double value);
  void syncControl(std::size_t index);
  [[nodiscard]] bool isAdjusting(const LauncherResult& result) const;
  // Ends the level that Left and Right move; `keep` false puts back what it was.
  void endAdjusting(bool keep);
  bool handleAdjustingKey(std::uint32_t sym, std::uint32_t modifiers);
  // The actions of the selected result: in the sheet, or as a menu over its row.
  bool openSelectedActions();
  // The actions of a result: beside the list in the search sheet, a context menu at the point in the other layouts.
  [[nodiscard]] bool openActionsMenu(std::size_t index, float anchorX, float anchorY, bool fromKeyboard = false);
  // The search sheet's actions: they take the preview's place and the search field filters them.
  void openActionsPane(std::size_t index);
  [[nodiscard]] bool askingOverGrid() const noexcept;
  void fitActionsPane(float width);
  void closeActionsPane();
  // The result whose actions are open.
  [[nodiscard]] std::vector<LauncherResult>::const_iterator actionsResult() const;
  [[nodiscard]] std::string emptyActionsText() const;
  // launcher_panel_habits.cpp: a nickname or a key for a result.
  [[nodiscard]] std::string shortcutAction(const LauncherResult& result) const;
  [[nodiscard]] std::string shortcutOf(const std::string& action) const;
  [[nodiscard]] std::string nicknameOf(const LauncherResult& result) const;
  void addHabitActions(const LauncherResult& result, std::vector<LauncherAction>& actions) const;
  [[nodiscard]] static bool isHabit(std::string_view actionId);
  bool askHabit(std::string_view actionId);
  void leaveHabit();
  void stopAsking();
  [[nodiscard]] std::vector<LauncherAction> habitAnswers(const std::string& text) const;
  bool saveHabit(std::string_view actionId);
  bool toggleFavorite(const LauncherResult& result);
  // launcher_panel_suggestions.cpp: Down on the empty field lists what the user pinned, used last and searched last.
  [[nodiscard]] std::vector<LauncherResult> suggestions();
  bool openSuggestions();
  void closeSuggestions();
  [[nodiscard]] bool suggesting() const noexcept { return m_view.is<launcher_view::Suggestions>(); }
  [[nodiscard]] bool tracksUsage() const;
  // Up on the empty field, then on a search it brought back: the search before.
  bool recallSearch();
  // "gh " typed in plain search turns into the token of that quicklink; the rest of the text is its value.
  bool enterQuicklink(const std::string& text);
  // Back to plain search, with this text in the field.
  void leaveQuicklink(const std::string& text);
  void syncFieldToken();
  // The whole search, the quicklink's name included.
  [[nodiscard]] std::string typedSearch() const;
  void rememberSearch();
  bool forgetSuggestion(const LauncherResult& result);
  void showActions(std::string title, std::vector<LauncherAction> actions);
  void filterActions(const std::string& text);
  void moveAction(int delta);
  void runShownAction(std::size_t shown);
  bool handleActionsKey(std::uint32_t sym, std::uint32_t modifiers);
  void syncActionsPane();
  void syncSearchHint();
  // Opens the launcher's one context menu at a point in panel coordinates. From the keyboard its first row is selected.
  bool openMenu(
      std::vector<ContextMenuControlEntry> entries, float anchorX, float anchorY,
      std::function<void(const ContextMenuControlEntry&)> onActivate, bool fromKeyboard = false,
      std::function<std::optional<std::size_t>(std::uint32_t sym, std::uint32_t modifiers)> rowForKey = {}
  );
  void updateCategoryFilterModel(const std::vector<LauncherCategory>& categories);
  void rebuildCategoryFilter();
  void rebuildLauncherNavigation();
  [[nodiscard]] ActiveCategoryType defaultCategoryType() const;
  void applyDefaultView();
  void updateCategorySelectionChrome();
  void rebuildAppsCategoryList();
  void selectAppsCategory(ActiveCategoryType type, const std::string& category);
  [[nodiscard]] bool showAppsCategoryList() const;
  void updateLauncherOptionButtons();
  void setCategoryFilterVisible(bool visible);
  void setActiveCategorySlot(std::size_t slotIndex);
  void setActiveBrowserCategory(std::size_t categoryIndex);
  void applyActiveCategory();
  void syncLauncherListStyle();
  void syncLauncherViewLayout(Renderer* renderer = nullptr);
  void updatePageDots(std::size_t page, std::size_t pages);
  void queueResultsTransition(ResultsTransition transition);
  void animateResultsTransition();
  [[nodiscard]] bool shouldUseAppGrid() const;
  [[nodiscard]] bool supportsResultGrid() const;
  [[nodiscard]] bool shouldUseLauncherSections() const;
  void rebuildLauncherSections();
  void selectResult(std::size_t index, bool scrollToSelection);
  // Key navigation: the current item shows the focus ring until the next pointer press.
  void showKeyFocus();
  void refreshLauncherAppIconColorization();
  void updateLauncherGridMetrics(Renderer& renderer);
  void updatePinnedApplicationState();
  void applyPinnedApplicationOrder();
  void reorderPinnedApplication(std::string_view sourcePath, std::string_view targetPath);
  void syncLauncherAvatar(Renderer& renderer);
  void bindPreview(Renderer& renderer);
  void setMode(std::string_view providerId);
  void cycleMode(int direction);
  void setFilesScope(bool on);
  void setFilesKind(std::size_t index);
  void syncKindTabs();
  void syncModeTabs();
  void syncModeDrops();
  std::unique_ptr<Flex> createModeRow();
  std::unique_ptr<Flex> createSearchHint();
  std::unique_ptr<Flex> createPreviewPane();
  std::unique_ptr<Flex> createActionsPane();
  [[nodiscard]] bool modeDropOn(std::size_t index) const;
  void toggleModeDrop(std::size_t index);
  void syncEmojiStrip();
  [[nodiscard]] bool pillExpanded() const;
  [[nodiscard]] FilesProvider* filesProvider() const;
  [[nodiscard]] SnippetProvider* snippetProvider() const;
  void showProviderOverview();
  void showSessionActions();
  [[nodiscard]] bool usesBrowserLayout() const;
  // Start layout (Windows): Pinned and All around one search field, the account footer under them.
  [[nodiscard]] bool usesStartLayout() const;
  [[nodiscard]] std::string launcherPlaceholder() const;
  void createStartSheet(std::unique_ptr<Input> input, std::unique_ptr<Flex> body);
  // Shows the home (Pinned, All) for an empty query and the results list for a search.
  void syncStartSheet();
  void rebuildStartHome();
  void setStartView(ShellConfig::LauncherStartView view);
  void openStartViewMenu();
  [[nodiscard]] ShellConfig::LauncherStartView startView() const;
  [[nodiscard]] float startHomeHeight() const;

  std::vector<std::unique_ptr<LauncherProvider>> m_providers;
  std::vector<LauncherResult> m_results;
  std::vector<LauncherResult> m_allResults;
  UsageTracker m_usageTracker;
  SearchBroker m_searchBroker{m_providers, m_usageTracker, "/"};
  IconResolver m_iconResolver;
  // App icon lookups run on the SharedWorker after startup and after each close, so an open only reads the cache.
  void prefetchAppIcons();
  // Lays out the first page of the Emoji and Symbols modes once after startup, one string per tick: the first layout
  // of a script makes Pango find and load its fallback font (~8-13 ms each), which otherwise lands on the first open.
  void warmModeText();
  std::vector<std::pair<std::string, float>> m_textWarmup;
  Timer m_textWarmupTimer;
  Timer m_iconPrefetchTimer;
  std::uint64_t m_iconPrefetchKey = 0;
  bool m_iconPrefetching = false;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);

  struct AppsCategoryRow {
    ActiveCategoryType type;
    std::string category;
    Button* button = nullptr;
  };
  // The mode buttons in the search line: Apps, Files, Clipboard, Emoji.
  struct ModeDrop {
    Flex* node = nullptr;
    Glyph* glyph = nullptr;
  };
  // Nodes of the tree create() builds. onClose drops the tree, so they reset together (m_ui = {}).
  struct Nodes {
    Flex* container = nullptr;
    Input* input = nullptr;
    Segmented* categoryFilter = nullptr;
    Flex* body = nullptr;
    Flex* resultsViewport = nullptr;
    Flex* appsCategoryList = nullptr;
    Flex* launcherToolbar = nullptr;
    Segmented* launcherNavigation = nullptr;
    Flex* startPinnedHead = nullptr;
    Button* startShowAll = nullptr;
    VirtualGridView* startPinnedGrid = nullptr;
    Flex* startAllHead = nullptr;
    Button* startViewButton = nullptr;
    Button* startBack = nullptr;
    Flex* startFooter = nullptr;
    Button* startFiles = nullptr;
    VirtualGridView* startCardGrid = nullptr;
    Label* startName = nullptr;
    Label* startInitials = nullptr;
    Image* launcherAvatar = nullptr;
    Node* launcherAvatarFallback = nullptr;
    Button* launcherUsageButton = nullptr;
    Button* launcherGridButton = nullptr;
    Button* launcherPowerButton = nullptr;
    VirtualGridView* grid = nullptr;
    Flex* pageDotsRow = nullptr;
    VirtualListView* launcherSections = nullptr;
    ScrollView* detailScroll = nullptr;
    Label* detailSubtitle = nullptr;
    Label* detailBody = nullptr;
    Flex* emptyState = nullptr;
    Glyph* emptyGlyph = nullptr;
    Label* emptyLabel = nullptr;
    Label* emptyHint = nullptr;
    Flex* results = nullptr;
    // Right end of the search line: the mode buttons while the field is empty, else the actions key or the way back.
    Flex* modeRow = nullptr;
    Flex* hint = nullptr;
    Label* hintText = nullptr;
    Label* hintKey = nullptr;
    Flex* actionsPane = nullptr;
    struct ActionRow {
      InputArea* area = nullptr;
      Flex* row = nullptr;
      Glyph* glyph = nullptr;
      Label* title = nullptr;
      Flex* keyBox = nullptr;
      Label* key = nullptr;
      Glyph* chevron = nullptr;
    };
    std::vector<ActionRow> actionRows;
    // Media modes (DESIGN.md "Launcher media modes"): the provider the tabs scope the search to; empty = search.
    Flex* modeTabs = nullptr;
    Flex* emojiStrip = nullptr;
    // Beside the list: a file's picture, name, size and age, or a clipboard entry's content.
    Flex* previewPane = nullptr;
    Image* previewImage = nullptr;
    Glyph* previewGlyph = nullptr;
    Label* previewTitle = nullptr;
    Flex* previewTextBox = nullptr;
    Label* previewText = nullptr;
    Label* previewKind = nullptr;
    Label* previewAge = nullptr;
    Label* previewBody = nullptr;
    Flex* previewBodyBox = nullptr;
    Image* previewShot = nullptr;
    Glyph* pillSearchGlyph = nullptr;
    // Files view ("Show all files"): a "Files" token in the field; every query goes to Files only (50 rows, newest first).
    Flex* filesToken = nullptr;
    Label* filesTokenLabel = nullptr;
    // Kind chips of the Files scope (DESIGN.md "Show all" B, kind filter A).
    Flex* kindTabs = nullptr;
    std::vector<AppsCategoryRow> appsCategoryRows;
    std::vector<Flex*> pageDots;
    std::array<ModeDrop, 4> modeDrops{};
    std::vector<std::pair<std::string, Flex*>> modeTabItems;
    std::vector<Flex*> kindTabItems;
  };
  Nodes m_ui;
  std::vector<LauncherResult> m_startPinned;
  std::unique_ptr<LauncherAppGridAdapter> m_startPinnedAdapter;
  std::vector<LauncherStartCard> m_startCards;
  std::unique_ptr<LauncherStartCardAdapter> m_startCardAdapter;
  bool m_startShowAllPins = false;
  bool m_pageDotsChanged = false;
  bool m_anyProviderLoading = false;
  std::unique_ptr<LauncherResultAdapter> m_listAdapter;
  std::unique_ptr<LauncherAppGridAdapter> m_gridAdapter;
  std::unique_ptr<LauncherSectionsAdapter> m_launcherSectionsAdapter;

  std::string m_query;
  std::string m_recalled; // the past search that recallSearch() put in the field
  std::size_t m_recallIndex = 0;
  std::string m_resultProviderId;
  std::string m_scopedProviderId;
  std::string m_scopedPlaceholder;
  ActiveCategoryType m_activeCategoryType = All;
  std::string m_activeCategory;
  std::vector<LauncherCategory> m_currentCategories;
  std::vector<CategoryFilterSlot> m_categoryFilterSlots;
  bool m_hasRecentlyUsed = false;
  bool m_hasPinnedApplications = false;
  bool m_categoryFilterRebuildPending = false;
  bool m_applyDefaultViewPending = false;
  bool m_syncingLauncherNavigation = false;
  std::size_t m_selectedIndex = 0;
  std::size_t m_activeCategorySlotIndex = 0;
  bool m_browserMode = false;
  std::string m_previewShotId;
  // The pane opens on the first file the user reaches and stays for that search, so the list changes width once.
  bool m_previewOpen = false;
  // The held thumbnail of the previewed file; empty = none.
  std::string m_previewThumb;
  int m_previewThumbPx = 0;
  ThumbnailService* m_thumbnails = nullptr;
  ThumbnailService::Subscription m_thumbnailUploads;
  void releasePreviewThumb();
  struct ActionsView {
    bool open = false;
    std::string providerId;
    std::string resultId;
    std::vector<LauncherAction> root;
    std::vector<LauncherAction> all;   // root, or the submenu entered
    std::vector<LauncherAction> shown; // `all` through the typed filter
    std::string submenu;               // its title; empty at the root
    bool choices = false;              // opened at a control's choices: Esc leaves, no root behind them
    std::size_t current = 0;
    std::size_t first = 0; // first drawn row
    std::string query;     // the search text to put back
    // The field asks for a nickname or the name of a quicklink or a snippet, or the next keys pressed (`chord`) become
    // the result's.
    enum class Asking : std::uint8_t { Nothing, Nickname, Key, Quicklink, Snippet };
    Asking asking = Asking::Nothing;
    std::string chord;
  };
  ActionsView m_actions;
  std::string m_previewIconPath;
  static constexpr int kPreviewTextLines = 4;
  bool m_previewTextShown = false; // the sheet keeps its room for that search
  std::size_t m_kindIndex = 0; // index into kFileKinds
  launcher_view::State<BrowserViewState> m_view;
  [[nodiscard]] bool filesScope() const noexcept { return m_view.is<launcher_view::Files>(); }
  [[nodiscard]] bool appsView() const noexcept { return m_view.is<launcher_view::Apps>(); }
  [[nodiscard]] bool previewSplit() const noexcept {
    const std::string_view mode = modeProviderId();
    return !m_results.empty() && (mode == "Clipboard" || (m_previewOpen && mode.empty()));
  }
  [[nodiscard]] std::string_view modeProviderId() const noexcept { return m_view.mediaProviderId(); }
  // A paste mode (clipboard, emoji, ...) shows the mode tabs and pastes; the power mode runs its rows.
  [[nodiscard]] bool pasteModeActive() const noexcept;
  [[nodiscard]] bool showingProviderOverview() const noexcept { return m_view.is<launcher_view::ProviderOverview>(); }
  // Leaves a provider view for plain search; the Files and overview views stay.
  void leaveProviderView();
  bool m_launcherShowIcons = true;
  bool m_launcherAppGrid = false;
  bool m_usingAppGrid = false;
  ResultsTransition m_pendingResultsTransition = ResultsTransition::None;
  float m_launcherRowHeight = 0.0F;
  std::uint64_t m_desktopEntriesVersion = 0;
  ConfigService* m_config = nullptr;
  AccountsService* m_accounts = nullptr;
  AsyncTextureCache* m_asyncTextures = nullptr;
  std::string m_launcherAvatarPath;
  std::unique_ptr<ContextMenuPopup> m_actionsMenu;
  Signal<>::ScopedConnection m_appIconColorizeConn;
  Signal<>::ScopedConnection m_togglePaletteConn;
  std::function<void(bool isImage)> m_onCopiedActivation;
  std::function<void()> m_onAppLaunch;
  std::function<std::optional<DefaultApp>()> m_defaultFiles;
  std::function<std::size_t(const std::string&)> m_windowCounter;
  std::function<void(const std::string&, bool)> m_quitApp;
  std::function<void(const std::filesystem::path&)> m_addToDesktop;
  launcher_actions::Confirm m_confirm;
  std::optional<LauncherResult> m_adjusting;
  std::function<SettingsControl*()> m_compositorKeys;
  launcher_detail::LauncherRowControls m_rowControls{
      .move = [this](std::size_t index, double value) { (void)moveControl(index, value); },
      .settle =
          [this](std::size_t index) {
            if (LauncherProvider* provider = index < m_results.size() ? providerOf(m_results[index]) : nullptr) {
              provider->endControl(m_results[index], true);
              selectResult(index, false);
            }
          },
  };
  std::string m_confirmTitle; // the asking row's own title
  // An app row pressed and dragged out of the launcher becomes a system drag of its .desktop file (text/uri-list),
  // so the desktop makes a shortcut where it is dropped.
  bool m_dragArmed = false;
  std::optional<std::size_t> m_dragIndex;
  std::uint32_t m_dragSerial = 0;
  std::unique_ptr<DragIconSurface> m_dragIcon;
  std::unique_ptr<Node> m_dragImage;
  // The file a result drags out as: a file or folder itself, an app its desktop entry; empty for the others.
  [[nodiscard]] static std::string dragPath(const LauncherResult& result);
  void startResultDrag(const LauncherResult& result);
};
