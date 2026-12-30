#include "shell/launcher/launcher_panel.h"

#include "shell/launcher/launcher_adapters.h"
#include "shell/launcher/launcher_panel_detail.h"
#include "shell/launcher/launcher_start.h"
#include "i18n/i18n.h"
#include "tokens/launcher.h"
#include "tokens/launcher_start.h"
#include <numeric>
#include <unordered_map>


bool LauncherPanel::shouldUseLauncherSections() const {
  return m_browserMode && pillExpanded() && !shouldUseAppGrid();
}

namespace {

  // A search is one list, best match first and no headings; "Show All Files" and the web row close it.
  std::vector<LauncherSectionsAdapter::Section> rankedList(const std::vector<LauncherResult>& results) {
    LauncherSectionsAdapter::Section all;
    all.resultIndices.resize(results.size());
    std::ranges::iota(all.resultIndices, std::size_t{0});
    std::ranges::stable_sort(all.resultIndices, {}, [&](std::size_t i) {
      return results[i].providerId == "Web" ? 2 : results[i].id == LauncherFilesRole::kShowAllId ? 1 : 0;
    });
    return {std::move(all)};
  }

  // One section per result category, in the order the provider returns them (clipboard: Pinned, Today, ...).
  std::vector<LauncherSectionsAdapter::Section> categorySections(const std::vector<LauncherResult>& results) {
    std::vector<LauncherSectionsAdapter::Section> sections;
    for (std::size_t i = 0; i < results.size(); ++i) {
      auto it = std::ranges::find(sections, results[i].category, &LauncherSectionsAdapter::Section::label);
      if (it == sections.end()) {
        sections.push_back({.label = results[i].category, .glyphName = {}, .resultIndices = {}});
        it = std::prev(sections.end());
      }
      it->resultIndices.push_back(i);
    }
    return sections;
  }

  // Emoji mode: "Recent" first (no query), then the Unicode groups in order; a query shows one "Results" section.
  std::vector<LauncherSectionsAdapter::Section> emojiSections(
      const std::vector<LauncherResult>& results, const std::vector<std::unique_ptr<LauncherProvider>>& providers,
      bool searching
  ) {
    std::vector<LauncherSectionsAdapter::Section> sections;
    if (searching) {
      LauncherSectionsAdapter::Section all{.label = i18n::tr("launcher.pill.results"), .glyphName = {}, .resultIndices = {}};
      for (std::size_t i = 0; i < results.size(); ++i) {
        all.resultIndices.push_back(i);
      }
      sections.push_back(std::move(all));
      return sections;
    }
    std::vector<std::size_t> recent;
    for (std::size_t i = 0; i < results.size(); ++i) {
      if (results[i].recentlyUsedIndex > 0) {
        recent.push_back(i);
      }
    }
    std::ranges::sort(recent, std::ranges::greater{}, [&](std::size_t i) { return results[i].recentlyUsedIndex; });
    if (recent.size() > kEmojiColumns * 2) {
      recent.resize(kEmojiColumns * 2);
    }
    sections.push_back({.label = i18n::tr("launcher.pill.recent"), .glyphName = {}, .resultIndices = std::move(recent),
                        .emptyMessage = i18n::tr("launcher.empty.emoji")});
    const auto emoji = std::ranges::find(providers, "Emoji", [](const auto& p) { return p->id(); });
    if (emoji == providers.end()) {
      return sections;
    }
    for (const LauncherCategory& category : (*emoji)->categories()) {
      LauncherSectionsAdapter::Section section{.label = category.label, .glyphName = {}, .resultIndices = {}};
      for (std::size_t i = 0; i < results.size(); ++i) {
        if (results[i].category == category.label) {
          section.resultIndices.push_back(i);
        }
      }
      sections.push_back(std::move(section));
    }
    return sections;
  }

} // namespace

void LauncherPanel::rebuildLauncherSections() {
  if (m_launcherSectionsAdapter == nullptr || m_ui.launcherSections == nullptr) {
    return;
  }
  m_launcherSectionsAdapter->setPillStyle(m_browserMode);
  const bool emojiMode = modeProviderId() == "Emoji";
  const auto thumbs = [this](std::string_view presentation) {
    return std::ranges::any_of(m_results, [&](const LauncherResult& r) { return r.presentation == presentation; });
  };
  m_launcherSectionsAdapter->setCellGrid(
      emojiMode                                          ? CellGrid::Emoji
          : modeProviderId() == "Stickers" && thumbs("sticker") ? CellGrid::Sticker
                                                                : CellGrid::None
  );
  if (m_browserMode && shouldUseLauncherSections() && emojiMode) {
    (void)m_launcherSectionsAdapter->setGridView(false);
    m_launcherSectionsAdapter->rebuildSections(emojiSections(m_results, m_providers, !m_query.empty()));
    m_launcherSectionsAdapter->setSelectedResultIndex(m_selectedIndex);
  } else if (m_browserMode && shouldUseLauncherSections() && !modeProviderId().empty()) {
    (void)m_launcherSectionsAdapter->setGridView(false);
    m_launcherSectionsAdapter->rebuildSections(categorySections(m_results));
    m_launcherSectionsAdapter->setSelectedResultIndex(m_selectedIndex);
  } else if (m_browserMode && shouldUseLauncherSections()) {
    (void)m_launcherSectionsAdapter->setGridView(false);
    m_launcherSectionsAdapter->rebuildSections(rankedList(m_results));
    m_launcherSectionsAdapter->setSelectedResultIndex(m_selectedIndex);
  } else if (shouldUseLauncherSections()) {
    (void)m_launcherSectionsAdapter->setGridView(
        m_config != nullptr && launcherSettings(m_config->config()).appGrid && m_launcherShowIcons
    );
    m_launcherSectionsAdapter->rebuild(m_currentCategories, i18n::tr("launcher.browser.sections.other-apps"));
    m_launcherSectionsAdapter->setSelectedResultIndex(m_selectedIndex);
  } else {
    m_launcherSectionsAdapter->rebuild({}, "");
    m_launcherSectionsAdapter->setSelectedResultIndex(std::nullopt);
  }
  m_ui.launcherSections->notifyDataChanged();
}

void LauncherPanel::syncLauncherViewLayout(Renderer* renderer) {
  if (m_ui.grid == nullptr || m_listAdapter == nullptr || m_gridAdapter == nullptr) {
    return;
  }

  const bool useGrid = shouldUseAppGrid();
  const float scale = contentScale();
  const LauncherListStyle style = rowStyle();
  m_ui.grid->setScale(scale);
  m_listAdapter->setListStyle(style);
  m_gridAdapter->setListStyle(style);
  if (m_launcherSectionsAdapter != nullptr) {
    m_launcherSectionsAdapter->setListStyle(style);
  }
  if (m_ui.launcherSections != nullptr) {
    m_ui.launcherSections->setContentScale(scale);
  }
  const bool reorderEnabled = m_query.empty() && m_scopedProviderId.empty() && m_activeCategoryType == Pinned;
  const bool listReorderEnabledChanged = m_listAdapter->setReorderEnabled(reorderEnabled);
  const bool gridReorderEnabledChanged = m_gridAdapter->setReorderEnabled(reorderEnabled);
  const bool reorderEnabledChanged = listReorderEnabledChanged || gridReorderEnabledChanged;
  if (renderer != nullptr) {
    m_listAdapter->setRenderer(renderer);
    m_gridAdapter->setRenderer(renderer);
    if (m_startPinnedAdapter != nullptr) {
      m_startPinnedAdapter->setRenderer(renderer);
    }
    if (m_startCardAdapter != nullptr) {
      m_startCardAdapter->setRenderer(renderer);
    }
  }

  const bool modeChanged = useGrid != m_usingAppGrid;
  m_usingAppGrid = useGrid;
  if (modeChanged) {
    m_launcherRowHeight = 0.0F;
  }

  const bool categoryList = showAppsCategoryList();
  if (m_browserMode && m_ui.body != nullptr && m_ui.resultsViewport != nullptr && m_ui.previewPane != nullptr) {
    // The grid keeps a wider margin than the list, unless the category list stands beside it.
    const bool actions = m_actions.open;
    const bool split = !actions && !useGrid && pillExpanded() && previewSplit();
    const bool clip = modeProviderId() == "Clipboard";
    m_ui.body->setPadding(useGrid ? Tokens::spaceP8 * scale : 0.0F, useGrid && !categoryList ? Tokens::spaceP12 * scale : 0.0F);
    const float pane = (clip ? Tokens::componentLauncherPreviewClip : Tokens::componentLauncherPreviewPane) * scale;
    m_ui.previewPane->setMinWidth(pane);
    m_ui.previewPane->setMaxWidth(pane);
    m_ui.previewPane->setAlign(clip ? FlexAlign::Stretch : FlexAlign::Center);
    m_ui.previewPane->setVisible(split && m_selectedIndex < m_results.size());
    m_ui.previewPane->setParticipatesInLayout(split);
    m_ui.actionsPane->setVisible(actions);
    m_ui.actionsPane->setParticipatesInLayout(actions);
    // Over the grid only a nickname or a key is asked, in the grid's place.
    fitActionsPane((askingOverGrid() ? Tokens::componentLauncherWidth - 2.0F * Tokens::componentLauncherResultsPadding
                                     : Tokens::componentLauncherActionsPane) * scale);
    if (m_ui.launcherSections != nullptr) {
      m_ui.launcherSections->setItemGap(0.0F);
    }
  }
  if (m_ui.appsCategoryList != nullptr) {
    m_ui.appsCategoryList->setVisible(categoryList);
    m_ui.appsCategoryList->setParticipatesInLayout(categoryList);
  }
  if (useGrid && usesStartLayout()) {
    // The Start sheet's All grid: the Pinned tiles, scrolled, not paged.
    m_ui.grid->setColumns(static_cast<std::size_t>(Tokens::componentLauncherStartColumns));
    m_ui.grid->setSquareCells(false);
    m_ui.grid->setColumnGap(Tokens::spaceP4 * scale);
    m_ui.grid->setRowGap(Tokens::spaceP4 * scale);
    m_ui.grid->setCellHeight(Tokens::componentLauncherStartTile * scale);
    m_ui.grid->setPaged(0, 0.0F);
    m_ui.grid->setSelectionFollowsHover(false);
    if (modeChanged) {
      m_ui.grid->setAdapter(m_gridAdapter.get());
    }
  } else if (useGrid) {
    m_ui.grid->setColumns(categoryList ? kAppGridColumnsBesideCategories : kAppGridColumns);
    m_ui.grid->setSquareCells(false);
    m_ui.grid->setColumnGap(Style::spaceXs * scale);
    m_ui.grid->setRowGap(Style::spaceXs * scale);
    m_ui.grid->setCellHeight(Tokens::componentLauncherCellHeight * scale);
    m_ui.grid->setPaged(static_cast<std::size_t>(Tokens::componentLauncherRows), Tokens::spaceP32 * scale);
    m_ui.grid->setSelectionFollowsHover(true);
    if (modeChanged) {
      m_ui.grid->setAdapter(m_gridAdapter.get());
    }
  } else {
    m_ui.grid->setPaged(0, 0.0F);
    m_ui.grid->setSelectionFollowsHover(false);
    if (m_ui.pageDotsRow != nullptr) {
      m_ui.pageDotsRow->setVisible(false);
      m_ui.pageDotsRow->setParticipatesInLayout(false);
    }
    m_ui.grid->setColumns(1);
    m_ui.grid->setColumnGap(0.0F);
    m_ui.grid->setRowGap(Style::spaceXs * scale);
    const float listCellHeight = m_launcherRowHeight > 0.0F ? m_launcherRowHeight
        : renderer != nullptr                               ? launcherRowHeight(*renderer, style)
                                                            : launcherRowHeightEstimate(style);
    m_ui.grid->setCellHeight(listCellHeight);
    if (modeChanged) {
      m_ui.grid->setAdapter(m_listAdapter.get());
    }
  }

  if (modeChanged || reorderEnabledChanged) {
    m_ui.grid->notifyDataChanged();
  }
}

void LauncherPanel::syncLauncherListStyle() {
  const bool showIcons = m_config == nullptr || launcherSettings(m_config->config()).showIcons;
  const bool appGrid = m_config != nullptr && launcherSettings(m_config->config()).appGrid;
  if (showIcons == m_launcherShowIcons && appGrid == m_launcherAppGrid && m_listAdapter != nullptr) {
    return;
  }
  m_launcherShowIcons = showIcons;
  m_launcherAppGrid = appGrid;
  m_launcherRowHeight = 0.0F;
  syncLauncherViewLayout(nullptr);
  rebuildLauncherSections();
  if (m_ui.grid != nullptr) {
    m_ui.grid->notifyDataChanged();
  }
  if (m_ui.launcherSections != nullptr) {
    m_ui.launcherSections->notifyDataChanged();
  }
}

void LauncherPanel::updateLauncherGridMetrics(Renderer& renderer) {
  if (m_ui.grid == nullptr) {
    return;
  }

  const LauncherListStyle style = rowStyle();
  float cellHeight = launcherRowHeight(renderer, style);
  if (m_usingAppGrid) {
    cellHeight = Tokens::componentLauncherCellHeight * contentScale();
  }
  if (std::abs(cellHeight - m_launcherRowHeight) < 0.5F) {
    return;
  }

  m_launcherRowHeight = cellHeight;
  m_ui.grid->setCellHeight(cellHeight);
  if (m_launcherSectionsAdapter != nullptr) {
    m_launcherSectionsAdapter->setApplicationRowHeight(cellHeight);
  }
  if (m_ui.launcherSections != nullptr) {
    m_ui.launcherSections->notifyDataChanged();
  }
}

void LauncherPanel::onPanelCardOpacityChanged(float opacity) {
  if (m_ui.input != nullptr) {
    m_ui.input->setSurfaceOpacity(opacity);
  }
  if (m_ui.categoryFilter != nullptr) {
    m_ui.categoryFilter->setSurfaceOpacity(opacity);
  }
  if (m_ui.launcherNavigation != nullptr) {
    m_ui.launcherNavigation->setSurfaceOpacity(opacity);
  }
  if (m_ui.launcherToolbar != nullptr) {
    m_ui.launcherToolbar->setCardStyle(contentScale(), opacity);
  }
  if (m_ui.launcherSections != nullptr) {
    m_ui.launcherSections->notifyDataChanged();
  }
  for (Button* button : {
           m_ui.launcherUsageButton,
           m_ui.launcherGridButton,
           m_ui.launcherPowerButton,
       }) {
    if (button != nullptr) {
      button->setSurfaceOpacity(opacity);
    }
  }
  if (m_ui.detailScroll != nullptr) {
    m_ui.detailScroll->setCardStyle(contentScale(), opacity);
  }
}

bool LauncherPanel::isContextActive(std::string_view context) const {
  if (modeProviderId().empty()) {
    // "apps" opens the apps grid; another plain context opens as the field text and stays active until the user edits it.
    if (isAppsQuery(context)) {
      return m_browserMode ? appsView() : m_query.empty();
    }
    return !context.starts_with(kModeContextPrefix) && m_query == context;
  }
  if (context.starts_with(kModeContextPrefix)) {
    return context.substr(kModeContextPrefix.size()) == modeProviderId();
  }
  const auto provider = std::ranges::find(m_providers, std::string_view(modeProviderId()), [](const auto& p) { return p->id(); });
  return provider != m_providers.end() && StringUtils::trim(context) == (*provider)->prefix();
}

bool LauncherPanel::pillExpanded() const {
  return !m_query.empty() || !modeProviderId().empty() || filesScope() || appsView() || suggesting()
      || !m_view.quicklink().empty();
}

void LauncherPanel::showProviderOverview() {
  const std::string prefix = "/";
  if (!prefix.empty()) {
    queueResultsTransition(ResultsTransition::NavigationForward);
    setQuery(prefix);
  }
}

void LauncherPanel::showSessionActions() {
  std::optional<BrowserViewState> returnView;
  if (m_view.providerViewId() == kSessionProviderId) {
    returnView = m_view.takeReturnView();
  }
  if (returnView.has_value()) {
    BrowserViewState previous = std::move(*returnView);
    m_activeCategoryType = previous.categoryType;
    m_activeCategorySlotIndex = previous.categorySlotIndex;
    m_activeCategory = std::move(previous.category);
    if (previous.providerViewId.empty()) {
      m_view.set(launcher_view::Default{});
    } else {
      m_view.set(launcher_view::Browser<BrowserViewState>{.providerViewId = std::move(previous.providerViewId)});
    }
    queueResultsTransition(ResultsTransition::NavigationBackward);
    if (m_ui.input != nullptr) {
      m_ui.input->setValue(singleLinePreview(previous.query));
    }
    if (m_ui.grid != nullptr) {
      m_ui.grid->scrollView().setScrollOffset(0.0F);
    }
    if (m_ui.launcherSections != nullptr) {
      m_ui.launcherSections->scrollView().setScrollOffset(0.0F);
    }
    onInputChanged(previous.query);
    return;
  }

  const auto provider =
      std::ranges::find(m_providers, kSessionProviderId, [](const auto& candidate) { return candidate->id(); });
  if (provider == m_providers.end() || (*provider)->prefix().empty()) {
    return;
  }
  const bool entered = m_view.set(launcher_view::Browser<BrowserViewState>{
      .providerViewId = std::string((*provider)->id()),
      .returnView =
          BrowserViewState{
              .categoryType = m_activeCategoryType,
              .categorySlotIndex = m_activeCategorySlotIndex,
              .category = m_activeCategory,
              .query = m_query,
              .providerViewId = std::string(m_view.providerViewId()),
          },
  });
  if (!entered) {
    return;
  }
  queueResultsTransition(ResultsTransition::NavigationForward);
  if (m_ui.input != nullptr) {
    m_ui.input->setValue("");
  }
  if (m_ui.grid != nullptr) {
    m_ui.grid->scrollView().setScrollOffset(0.0F);
  }
  if (m_ui.launcherSections != nullptr) {
    m_ui.launcherSections->scrollView().setScrollOffset(0.0F);
  }
  onInputChanged("");
}

void LauncherPanel::applyPinnedApplicationOrder() {
  if (m_config == nullptr || launcherSettings(m_config->config()).pinned.empty()) {
    return;
  }

  const auto pinnedEntries = shell::dock::pinned_apps::resolveEntries(launcherSettings(m_config->config()).pinned);
  if (pinnedEntries.empty()) {
    return;
  }

  std::vector<std::string> pinnedPaths;
  pinnedPaths.reserve(pinnedEntries.size());
  for (const DesktopEntry& entry : pinnedEntries) {
    if (!entry.path.empty()) {
      pinnedPaths.push_back(entry.path);
    }
  }

  std::ranges::stable_sort(m_results, [&pinnedPaths](const LauncherResult& a, const LauncherResult& b) {
    const auto rank = [&pinnedPaths](const LauncherResult& result) {
      if (result.providerId != kApplicationsProviderId) {
        return pinnedPaths.size();
      }
      const auto it = std::ranges::find(pinnedPaths, result.desktopEntryPath);
      return it == pinnedPaths.end() ? pinnedPaths.size() : static_cast<std::size_t>(it - pinnedPaths.begin());
    };
    return rank(a) < rank(b);
  });
}

void LauncherPanel::updatePinnedApplicationState() {
  for (LauncherResult& result : m_allResults) {
    result.pinned = false;
  }
  if (m_config == nullptr || launcherSettings(m_config->config()).pinned.empty()) {
    return;
  }

  const auto pinnedEntries = shell::dock::pinned_apps::resolveEntries(launcherSettings(m_config->config()).pinned);
  for (LauncherResult& result : m_allResults) {
    if (result.providerId != kApplicationsProviderId) {
      continue;
    }
    result.pinned = std::ranges::any_of(pinnedEntries, [&result](const DesktopEntry& entry) {
      return entry.path == result.desktopEntryPath;
    });
  }
}

void LauncherPanel::reorderPinnedApplication(std::string_view sourcePath, std::string_view targetPath) {
  if (m_config == nullptr || sourcePath.empty() || targetPath.empty() || sourcePath == targetPath) {
    return;
  }

  std::vector<std::string> pinned = launcherSettings(m_config->config()).pinned;
  const auto entries = shell::dock::pinned_apps::resolveEntries(pinned);
  const auto indexForPath = [&entries](std::string_view path) -> std::optional<std::size_t> {
    const auto it = std::ranges::find(entries, path, &DesktopEntry::path);
    if (it == entries.end()) {
      return std::nullopt;
    }
    return static_cast<std::size_t>(it - entries.begin());
  };

  const auto sourceIndex = indexForPath(sourcePath);
  const auto targetIndex = indexForPath(targetPath);
  if (!sourceIndex.has_value() || !targetIndex.has_value() || *sourceIndex == *targetIndex) {
    return;
  }

  std::string moved = std::move(pinned[*sourceIndex]);
  pinned.erase(pinned.begin() + static_cast<std::ptrdiff_t>(*sourceIndex));
  pinned.insert(pinned.begin() + static_cast<std::ptrdiff_t>(*targetIndex), std::move(moved));

  if (m_config->setOverride({"shell", "launcher", "pinned"}, std::move(pinned))) {
    reapplyCurrentQuery();
  }
}

void LauncherPanel::updateCategoryFilterModel(const std::vector<LauncherCategory>& categories) {
  m_currentCategories = categories;
  m_categoryFilterSlots.clear();
  if (!m_browserMode && categories.empty() && !m_hasRecentlyUsed) {
    m_categoryFilterRebuildPending = true;
    PanelManager::instance().requestLayout();
    return;
  }

  if (m_browserMode) {
    if (m_hasRecentlyUsed) {
      m_categoryFilterSlots.push_back({RecentlyUsed, 0});
    }
    if (m_hasPinnedApplications) {
      m_categoryFilterSlots.push_back({Pinned, 0});
    }
    m_categoryFilterSlots.push_back({All, 0});
    if (!categories.empty()) {
      m_categoryFilterSlots.push_back({Category, 0});
    }
    m_categoryFilterSlots.push_back({Other, 0});
    const auto defaultSlot = std::ranges::find(m_categoryFilterSlots, defaultCategoryType(), &CategoryFilterSlot::type);
    if (defaultSlot != m_categoryFilterSlots.end()) {
      std::ranges::rotate(m_categoryFilterSlots.begin(), defaultSlot, defaultSlot + 1);
    }
  } else {
    m_categoryFilterSlots.push_back({All, 0});
    if (m_hasRecentlyUsed) {
      m_categoryFilterSlots.push_back({RecentlyUsed, 0});
    }
    for (std::size_t i = 0; i < categories.size(); ++i) {
      m_categoryFilterSlots.push_back({Category, i});
    }
  }

  auto activeSlot = m_categoryFilterSlots.end();
  if (m_activeCategoryType == Category) {
    const auto activeCategory = std::ranges::find(categories, m_activeCategory, &LauncherCategory::label);
    if (activeCategory != categories.end()) {
      if (m_browserMode) {
        activeSlot = std::ranges::find(m_categoryFilterSlots, Category, &CategoryFilterSlot::type);
      } else {
        const std::size_t categoryIndex = static_cast<std::size_t>(activeCategory - categories.begin());
        activeSlot = std::ranges::find_if(m_categoryFilterSlots, [categoryIndex](const CategoryFilterSlot& slot) {
          return slot.type == Category && slot.categoryIndex == categoryIndex;
        });
      }
    }
  } else {
    activeSlot = std::ranges::find(m_categoryFilterSlots, m_activeCategoryType, &CategoryFilterSlot::type);
  }

  if (activeSlot == m_categoryFilterSlots.end()) {
    m_activeCategoryType = All;
    m_activeCategory.clear();
    activeSlot = std::ranges::find(m_categoryFilterSlots, All, &CategoryFilterSlot::type);
  }
  m_activeCategorySlotIndex = activeSlot == m_categoryFilterSlots.end()
      ? 0
      : static_cast<std::size_t>(activeSlot - m_categoryFilterSlots.begin());

  m_categoryFilterRebuildPending = true;
  PanelManager::instance().requestLayout();
}

void LauncherPanel::rebuildCategoryFilter() {
  uiAssertNotRendering("LauncherPanel::rebuildCategoryFilter");
  m_categoryFilterRebuildPending = false;
  rebuildAppsCategoryList();

  if (m_ui.categoryFilter == nullptr) {
    rebuildLauncherNavigation();
    return;
  }

  m_ui.categoryFilter->setOnChange({});
  m_ui.categoryFilter->clearOptions();
  const bool categoryIconsOnly = m_config != nullptr && launcherSettings(m_config->config()).categoryIconsOnly;
  if (m_browserMode) {
    std::size_t selectedCategory = 0;
    for (std::size_t i = 0; i < m_currentCategories.size(); ++i) {
      const LauncherCategory& category = m_currentCategories[i];
      m_ui.categoryFilter->addOption(categoryIconsOnly ? "" : category.label, category.glyphName);
      m_ui.categoryFilter->setOptionTooltip(i, category.label);
      if (category.label == m_activeCategory) {
        selectedCategory = i;
      }
    }
    m_ui.categoryFilter->setSelectedIndex(selectedCategory);
    m_ui.categoryFilter->setOnChange([this](std::size_t idx) { setActiveBrowserCategory(idx); });
  } else {
    for (std::size_t i = 0; i < m_categoryFilterSlots.size(); ++i) {
      const auto& slot = m_categoryFilterSlots[i];
      switch (slot.type) {
      case All:
        m_ui.categoryFilter->addOption("", "layout-grid");
        m_ui.categoryFilter->setOptionTooltip(i, i18n::tr("launcher.categories.all"));
        break;
      case Pinned:
        m_ui.categoryFilter->addOption("", "pin-filled");
        m_ui.categoryFilter->setOptionTooltip(i, i18n::tr("launcher.browser.navigation.pinned"));
        break;
      case RecentlyUsed:
        m_ui.categoryFilter->addOption("", "history");
        m_ui.categoryFilter->setOptionTooltip(i, i18n::tr("launcher.categories.recently-used"));
        break;
      case Category: {
        const LauncherCategory& category = m_currentCategories[slot.categoryIndex];
        m_ui.categoryFilter->addOption(categoryIconsOnly ? "" : category.label, category.glyphName);
        m_ui.categoryFilter->setOptionTooltip(i, m_currentCategories[slot.categoryIndex].label);
        break;
      }
      }
    }
    m_ui.categoryFilter->setSelectedIndex(m_activeCategorySlotIndex);
    m_ui.categoryFilter->setOnChange([this](std::size_t idx) { setActiveCategorySlot(idx); });
  }
  setCategoryFilterVisible(true);
  rebuildLauncherNavigation();
  updateCategorySelectionChrome();
}

void LauncherPanel::rebuildLauncherNavigation() {
  uiAssertNotRendering("LauncherPanel::rebuildLauncherNavigation");
  if (!m_browserMode || m_ui.launcherNavigation == nullptr) {
    return;
  }

  m_ui.launcherNavigation->setOnChange({});
  m_ui.launcherNavigation->clearOptions();
  const bool iconOnly = m_config != nullptr
      && static_cast<float>(launcherSettings(m_config->config()).width)
          < static_cast<float>(kCompactNavigationWidth);

  std::size_t navigationIndex = 0;
  for (const CategoryFilterSlot& slot : m_categoryFilterSlots) {
    std::string label;
    std::string glyph;
    switch (slot.type) {
    case All:
      label = i18n::tr("launcher.browser.navigation.all");
      glyph = "apps";
      break;
    case Pinned:
      label = i18n::tr("launcher.browser.navigation.pinned");
      glyph = "pin-filled";
      break;
    case RecentlyUsed:
      label = i18n::tr("launcher.browser.navigation.recent");
      glyph = "history";
      break;
    case Category:
      label = i18n::tr("launcher.browser.navigation.categories");
      glyph = "tag";
      break;
    }
    m_ui.launcherNavigation->addOption(iconOnly ? "" : label, glyph);
    m_ui.launcherNavigation->setOptionTooltip(navigationIndex, label);
    ++navigationIndex;
  }
  const std::string providersLabel = i18n::tr("launcher.browser.navigation.providers");
  m_ui.launcherNavigation->addOption(iconOnly ? "" : providersLabel, "sparkles");
  m_ui.launcherNavigation->setOptionTooltip(navigationIndex, providersLabel);
  const std::size_t selectedIndex =
      showingProviderOverview() ? m_categoryFilterSlots.size() : m_activeCategorySlotIndex;
  m_ui.launcherNavigation->setSelectedIndex(selectedIndex);
  m_ui.launcherNavigation->setOnChange([this](std::size_t index) {
    if (m_syncingLauncherNavigation) {
      return;
    }
    DeferredCall::callLaterIfAlive(m_alive, [this, index] {
      if (index < m_categoryFilterSlots.size()) {
        setActiveCategorySlot(index);
      } else {
        showProviderOverview();
      }
    });
  });

  updateCategorySelectionChrome();
}

LauncherPanel::ActiveCategoryType LauncherPanel::defaultCategoryType() const {
  if (m_config != nullptr) {
    switch (launcherSettings(m_config->config()).defaultView) {
    case LauncherDefaultView::Recent:
      return RecentlyUsed;
    case LauncherDefaultView::Pinned:
      return Pinned;
    case LauncherDefaultView::All:
      return All;
    case LauncherDefaultView::Categories:
      return Category;
    }
  }
  return All;
}

void LauncherPanel::applyDefaultView() {
  m_applyDefaultViewPending = false;
  if (!m_browserMode || !m_query.empty()) {
    return;
  }

  // The chosen one while it has anything to show; the bare field and its suggestions know no views.
  auto slot = m_categoryFilterSlots.end();
  if (appsView()) {
    slot = std::ranges::find(m_categoryFilterSlots, defaultCategoryType(), &CategoryFilterSlot::type);
  }
  if (slot == m_categoryFilterSlots.end()) {
    slot = std::ranges::find(m_categoryFilterSlots, All, &CategoryFilterSlot::type);
  }
  if (slot == m_categoryFilterSlots.end()) {
    return;
  }

  m_activeCategorySlotIndex = static_cast<std::size_t>(slot - m_categoryFilterSlots.begin());
  m_activeCategoryType = slot->type;
  if (m_activeCategoryType == Category && !m_currentCategories.empty()) {
    // The first of the list beside the apps, which goes from A to Z.
    m_activeCategory = std::ranges::min(m_currentCategories, {}, &LauncherCategory::label).label;
  } else {
    m_activeCategory.clear();
  }
}

void LauncherPanel::setActiveCategorySlot(std::size_t slotIndex) {
  m_view.takeReturnView();
  const bool leavingProvider = m_browserMode && (!m_query.empty() || !m_view.providerViewId().empty());
  const std::size_t previousSlotIndex = m_activeCategorySlotIndex;
  if (leavingProvider) {
    setQuery("");
  }
  if (slotIndex >= m_categoryFilterSlots.size()) {
    return;
  }

  const auto& slot = m_categoryFilterSlots[slotIndex];
  m_activeCategorySlotIndex = slotIndex;
  m_activeCategoryType = slot.type;
  if (slot.type == Category && !m_currentCategories.empty()) {
    if (!m_browserMode && slot.categoryIndex < m_currentCategories.size()) {
      m_activeCategory = m_currentCategories[slot.categoryIndex].label;
    } else if (
        std::ranges::find(m_currentCategories, m_activeCategory, &LauncherCategory::label) == m_currentCategories.end()
    ) {
      m_activeCategory = m_currentCategories.front().label;
    }
  } else if (!m_browserMode) {
    m_activeCategory.clear();
  }
  if (!m_browserMode && m_ui.categoryFilter != nullptr && m_ui.categoryFilter->selectedIndex() != slotIndex) {
    m_ui.categoryFilter->setSelectedIndex(slotIndex);
  }
  updateCategorySelectionChrome();
  if (leavingProvider || slotIndex < previousSlotIndex) {
    queueResultsTransition(ResultsTransition::NavigationBackward);
  } else if (slotIndex > previousSlotIndex) {
    queueResultsTransition(ResultsTransition::NavigationForward);
  }
  applyActiveCategory();
}

void LauncherPanel::setActiveBrowserCategory(std::size_t categoryIndex) {
  if (!m_browserMode || categoryIndex >= m_currentCategories.size()) {
    return;
  }
  const auto previousCategory = std::ranges::find(m_currentCategories, m_activeCategory, &LauncherCategory::label);
  const std::size_t previousCategoryIndex = previousCategory == m_currentCategories.end()
      ? categoryIndex
      : static_cast<std::size_t>(previousCategory - m_currentCategories.begin());
  m_activeCategoryType = Category;
  m_activeCategory = m_currentCategories[categoryIndex].label;
  const auto slot = std::ranges::find(m_categoryFilterSlots, Category, &CategoryFilterSlot::type);
  if (slot != m_categoryFilterSlots.end()) {
    m_activeCategorySlotIndex = static_cast<std::size_t>(slot - m_categoryFilterSlots.begin());
  }
  updateCategorySelectionChrome();
  if (categoryIndex < previousCategoryIndex) {
    queueResultsTransition(ResultsTransition::NavigationBackward);
  } else if (categoryIndex > previousCategoryIndex) {
    queueResultsTransition(ResultsTransition::NavigationForward);
  }
  applyActiveCategory();
}

void LauncherPanel::updateCategorySelectionChrome() {
  if (m_ui.launcherNavigation != nullptr && !m_categoryFilterSlots.empty()) {
    const std::size_t selectedIndex =
        showingProviderOverview() ? m_categoryFilterSlots.size() : m_activeCategorySlotIndex;
    if (m_ui.launcherNavigation->selectedIndex() != selectedIndex) {
      m_syncingLauncherNavigation = true;
      m_ui.launcherNavigation->setSelectedIndex(selectedIndex);
      m_syncingLauncherNavigation = false;
    }
  }
  if (m_ui.launcherPowerButton != nullptr) {
    m_ui.launcherPowerButton->setSelected(m_view.providerViewId() == kSessionProviderId);
  }
  for (const auto& row : m_ui.appsCategoryRows) {
    row.button->setSelected(
        row.type == m_activeCategoryType && (row.type != Category || row.category == m_activeCategory)
    );
  }
  setCategoryFilterVisible(true);
}

bool LauncherPanel::showAppsCategoryList() const {
  return m_browserMode && m_ui.appsCategoryList != nullptr && m_query.empty() && shouldUseAppGrid();
}

// Rows: All, Pinned, the categories A to Z, Other; each with its app count. Empty rows other than All are left out.
// Recent has a row for who opens the list with it.
void LauncherPanel::rebuildAppsCategoryList() {
  if (m_ui.appsCategoryList == nullptr) {
    return;
  }
  while (!m_ui.appsCategoryList->children().empty()) {
    (void)m_ui.appsCategoryList->removeChild(m_ui.appsCategoryList->children().back().get());
  }
  m_ui.appsCategoryRows.clear();

  std::unordered_map<std::string, std::size_t> counts;
  std::size_t recent = 0;
  std::size_t pinned = 0;
  std::size_t other = 0;
  for (const auto& result : m_allResults) {
    recent += result.recentlyUsedIndex > 0 ? 1 : 0;
    pinned += result.pinned ? 1 : 0;
    if (result.category.empty()) {
      ++other;
    } else {
      ++counts[result.category];
    }
  }

  const float scale = contentScale();
  const auto addRow = [&](ActiveCategoryType type, const std::string& category, std::string text, std::string glyph,
                          std::size_t count) {
    Button* button = nullptr;
    m_ui.appsCategoryList->addChild(ui::button({
        .out = &button,
        .text = std::move(text),
        .glyph = std::move(glyph),
        .fontSize = Style::fontSizeBody * scale,
        .contentAlign = ButtonContentAlign::Start,
        .variant = ButtonVariant::Tab,
        .minHeight = Style::controlHeight * scale,
        .paddingV = 0.0F,
        .paddingH = Style::spaceSm * scale,
        .gap = Style::spaceSm * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick = [this, type, category]() { selectAppsCategory(type, category); },
        .configure = [count, scale](Button& row) {
          if (row.label() != nullptr) {
            row.label()->setFlexGrow(1.0F);
          }
          row.addChild(ui::label({
              .text = std::to_string(count),
              .fontSize = Style::fontSizeCaption * scale,
              .color = colorSpecFromRole(ColorRole::Label3),
          }));
          row.setTabStop(false);
        },
    }));
    m_ui.appsCategoryRows.push_back({type, category, button});
  };

  addRow(All, {}, i18n::tr("launcher.categories.all"), "layout-grid", m_allResults.size());
  if (recent > 0 && defaultCategoryType() == RecentlyUsed) {
    addRow(RecentlyUsed, {}, i18n::tr("launcher.browser.navigation.recent"), "history", recent);
  }
  if (pinned > 0) {
    addRow(Pinned, {}, i18n::tr("launcher.browser.navigation.pinned"), "pin", pinned);
  }
  std::vector<const LauncherCategory*> sorted;
  for (const auto& category : m_currentCategories) {
    sorted.push_back(&category);
  }
  std::ranges::sort(sorted, [](const LauncherCategory* a, const LauncherCategory* b) { return a->label < b->label; });
  for (const LauncherCategory* category : sorted) {
    addRow(Category, category->label, category->label, category->glyphName, counts[category->label]);
  }
  if (other > 0) {
    addRow(Other, {}, i18n::tr("launcher.categories.applications.other"), "dots", other);
  }
  updateCategorySelectionChrome();
}

void LauncherPanel::selectAppsCategory(ActiveCategoryType type, const std::string& category) {
  if (type == Category) {
    const auto it = std::ranges::find(m_currentCategories, category, &LauncherCategory::label);
    if (it != m_currentCategories.end()) {
      setActiveBrowserCategory(static_cast<std::size_t>(it - m_currentCategories.begin()));
    }
    return;
  }
  const auto slot = std::ranges::find(m_categoryFilterSlots, type, &CategoryFilterSlot::type);
  if (slot != m_categoryFilterSlots.end()) {
    setActiveCategorySlot(static_cast<std::size_t>(slot - m_categoryFilterSlots.begin()));
  }
}

void LauncherPanel::updateLauncherOptionButtons() {
  if (m_config == nullptr) {
    return;
  }
  const auto& launcher = launcherSettings(m_config->config());
  if (m_ui.launcherUsageButton != nullptr) {
    const bool orderingAvailable = launcher.trackUsage
        && !showingProviderOverview()
        && m_view.providerViewId().empty()
        && (m_activeCategoryType == All || m_activeCategoryType == Category);
    m_ui.launcherUsageButton->setVisible(orderingAvailable);
    m_ui.launcherUsageButton->setParticipatesInLayout(orderingAvailable);
    m_ui.launcherUsageButton->setEnabled(orderingAvailable);
    m_ui.launcherUsageButton->setSelected(false);
    m_ui.launcherUsageButton->setGlyph(launcher.sortByUsage ? "sort-ascending-letters" : "sort-descending-small-big");
    m_ui.launcherUsageButton->setTooltip(
        i18n::tr(
            launcher.sortByUsage ? "launcher.browser.options.use-default-order"
                                 : "launcher.browser.options.sort-by-frequency"
        )
    );
  }
  if (m_ui.launcherGridButton != nullptr) {
    const bool available = supportsResultGrid();
    m_ui.launcherGridButton->setVisible(available);
    m_ui.launcherGridButton->setParticipatesInLayout(available);
    m_ui.launcherGridButton->setEnabled(available);
    m_ui.launcherGridButton->setSelected(false);
    m_ui.launcherGridButton->setGlyph(launcher.appGrid ? "list" : "layout-grid");
    m_ui.launcherGridButton->setTooltip(
        i18n::tr(launcher.appGrid ? "launcher.browser.options.show-list" : "launcher.browser.options.show-grid")
    );
  }
}

void LauncherPanel::setCategoryFilterVisible(bool visible) {
  if (m_ui.categoryFilter == nullptr) {
    return;
  }
  const bool show = m_browserMode ? visible
          && !showAppsCategoryList()
          && m_activeCategoryType == Category
          && m_query.empty()
          && m_view.providerViewId().empty()
          && !m_currentCategories.empty()
                                  : visible
          && !m_categoryFilterSlots.empty()
          && (!m_scopedProviderId.empty() || m_config == nullptr || launcherSettings(m_config->config()).categories);
  m_ui.categoryFilter->setVisible(show);
  m_ui.categoryFilter->setParticipatesInLayout(show);
  if (m_ui.container != nullptr) {
    m_ui.container->markLayoutDirty();
  }
}

bool LauncherPanel::startsWithLauncherPrefix(std::string_view text) const {
  return text.starts_with("/");
}

std::vector<LauncherResult> LauncherPanel::providerOverviewResults(std::string_view text) const {
  std::string filter;
  if (startsWithLauncherPrefix(text)) {
    filter = StringUtils::toLower(StringUtils::trim(text.substr(1)));
  }

  std::vector<LauncherResult> results;
  results.reserve(m_providers.size());
  for (const auto& provider : m_providers) {
    const std::string_view prefix = provider->prefix();
    if (prefix.empty()) {
      continue;
    }

    const std::string title(provider->displayName());
    const std::string prefixText(prefix);
    const std::string searchable = StringUtils::toLower(std::format("{} {}", title, prefixText));
    const double score = filter.empty() ? 0.0 : FuzzyMatch::score(filter, searchable);
    if (!filter.empty() && !FuzzyMatch::isMatch(score)) {
      continue;
    }

    LauncherResult result;
    result.id = providerOverviewId(prefix);
    result.providerId = std::string(kProviderOverviewProviderId);
    result.title = title;
    result.subtitle = prefixText;
    result.glyphName = std::string(provider->defaultGlyphName());
    result.score = score;
    results.push_back(std::move(result));
  }

  if (!filter.empty()) {
    search_ranker::sort(results);
  }
  return results;
}

void LauncherPanel::applyActiveCategory() {
  m_confirm.clear(); // the rows are rebuilt, the asking one too
  m_results.clear();
  if (m_browserMode && !pillExpanded()) {
    // The bare field lists nothing, so Enter must not open the first app of a list nobody sees.
    m_selectedIndex = 0;
    refreshResults();
    return;
  }
  if (m_view.providerViewId() == kSessionProviderId || suggesting()) {
    m_results = m_allResults;
    m_selectedIndex = 0;
    updateCategorySelectionChrome();
    refreshResults();
    return;
  }
  switch (m_activeCategoryType) {
  case All:
    m_results = m_allResults;
    if (m_scopedProviderId.empty() && m_query.empty()) {
      applyPinnedApplicationOrder();
    }
    break;
  case Pinned:
    std::ranges::copy_if(m_allResults, std::back_inserter(m_results), [](const LauncherResult& result) {
      return result.pinned;
    });
    applyPinnedApplicationOrder();
    break;
  case RecentlyUsed:
    std::ranges::copy_if(m_allResults, std::back_inserter(m_results), [](const LauncherResult& r) {
      return r.recentlyUsedIndex > 0;
    });
    std::ranges::sort(m_results, [](const LauncherResult& a, const LauncherResult& b) {
      return a.recentlyUsedIndex > b.recentlyUsedIndex
          || (a.recentlyUsedIndex == b.recentlyUsedIndex
              && std::tie(a.providerId, a.id) < std::tie(b.providerId, b.id));
    });
    break;
  case Category:
    for (const auto& r : m_allResults) {
      if (r.category == m_activeCategory) {
        m_results.push_back(r);
      }
    }
    break;
  case Other:
    std::ranges::copy_if(m_allResults, std::back_inserter(m_results), [](const LauncherResult& r) {
      return r.category.empty();
    });
    break;
  }
  m_selectedIndex = 0;
  updateCategorySelectionChrome();
  refreshResults();
}
