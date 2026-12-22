#include "shell/launcher/launcher_panel.h"
#include "launcher/klipy_provider.h"
#include "shell/panel/glass_piece.h"
#include "wayland/drag_icon_surface.h"

#include "shell/launcher/launcher_adapters.h"
#include "shell/launcher/launcher_panel_detail.h"
#include "shell/launcher/launcher_start.h"

#include "core/scoped_timer.h"
#include "core/shared_worker.h"
#include "platform/surface.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "shell/panel/panel_surface_style.h"
#include "ui/palette.h"

LauncherPanel::LauncherPanel(ConfigService* config, AccountsService* accounts, AsyncTextureCache* asyncTextures)
    : m_iconResolver(true), m_config(config), m_accounts(accounts), m_asyncTextures(asyncTextures) {}

LauncherPanel::~LauncherPanel() = default;

bool LauncherPanel::usesBrowserLayout() const {
  return m_scopedProviderId.empty()
      && (m_config == nullptr || m_config->config().shell.launcher.layout == ShellConfig::LauncherLayout::Full);
}

float LauncherPanel::preferredWidth() const {
  return scaled(usesStartLayout() ? Tokens::componentLauncherStartWidth : Tokens::componentLauncherWidth);
}

float LauncherPanel::preferredHeight() const {
  if (usesStartLayout()) {
    return scaled(Tokens::componentLauncherStartMaxHeight);
  }
  return scaled(usesBrowserLayout() ? std::max(launcherSheetHeight(), launcherListSheetHeight()) : 500.0F);
}

float LauncherPanel::measureContentHeight(Renderer& /*renderer*/, float /*contentWidth*/) {
  if (usesStartLayout()) {
    return startHomeHeight();
  }
  const float scale = contentScale();
  const float field = Tokens::componentLauncherSearch * scale;
  if (!pillExpanded()) {
    return field;
  }
  if (m_browserMode && m_results.empty() && m_ui.emptyState && m_ui.emptyGlyph && m_ui.emptyGlyph->visible()) {
    const float strip = m_ui.emojiStrip && m_ui.emojiStrip->visible() ? Tokens::componentLauncherTabs : 0.0F;
    return field + (Tokens::spaceP8 + 2.0F * Tokens::componentLauncherResultsPadding
        + Tokens::componentLauncherTabs + strip + Tokens::componentLauncherFooter
        + 2.0F * Tokens::spaceP24 + Tokens::componentLauncherRowIcon + 2.0F * Tokens::spaceP8
        + Tokens::typeBody.line + Tokens::typeFootnote.line) * scale;
  }
  if (!shouldUseLauncherSections() || m_launcherSectionsAdapter == nullptr || m_results.empty()) {
    return usesBrowserLayout() ? scaled(launcherSheetHeight()) : preferredHeight();
  }
  // Field, the taller of the list (p 8, 8 rows visible) and the preview, footer (rulebook 9.14, direction C).
  const bool strip = (m_ui.emojiStrip != nullptr && m_ui.emojiStrip->visible()) || (m_ui.packStrip != nullptr && m_ui.packStrip->visible());
  const bool split = previewSplit();
  const float list = m_launcherSectionsAdapter->pillContentHeight(8)
      + (strip ? Tokens::componentLauncherTabs * scale : 0.0F);
  // A clipboard image replaces the 64 icon with a 160 high picture.
  const bool picture = m_selectedIndex < m_results.size()
      && (m_results[m_selectedIndex].presentation == "clipboard-image" || isMediaPresentation(m_results[m_selectedIndex]));
  const float previewHeight = !split ? 0.0F : (Tokens::componentLauncherPreviewMin
                               + (picture ? Tokens::componentLauncherPreviewMedia - Tokens::componentLauncherIcon : 0.0F))
      * scale;
  // Mode tabs and the chip row (file kinds, sticker packs) each add a row inside the results piece.
  const float rows = (pasteModeActive() ? 1.0F : 0.0F) + (m_ui.kindTabs != nullptr && m_ui.kindTabs->visible() ? 1.0F : 0.0F);
  return field + Tokens::spaceP8 * scale + 2.0F * Tokens::componentLauncherResultsPadding * scale
      + rows * Tokens::componentLauncherTabs * scale + std::max(list, previewHeight)
      + (split ? 0.0F : Tokens::componentLauncherFooter * scale);
}

PanelPlacement LauncherPanel::panelPlacement() const noexcept {
  return m_config != nullptr ? m_config->config().shell.panel.launcherPlacement : PanelPlacement::Floating;
}

void LauncherPanel::applyProviderConfig(LauncherProvider& provider) const {
  std::string triggerWord = std::string(provider.defaultPrefix());
  std::string prefix = "/";
  std::optional<bool> global;
  if (m_config != nullptr) {
    const auto& launcherCfg = m_config->config().shell.launcher;
    prefix = launcherCfg.providerPrefix;
    if (provider.allowCustomPrefix()) {
      const std::string key = StringUtils::toLower(provider.id());
      auto it = std::ranges::find(launcherCfg.providers, key, &LauncherProviderConfig::name);
      if (it != launcherCfg.providers.end()) {
        if (!it->prefix.empty()) {
          triggerWord = it->prefix;
        }
        global = it->global;
      }
    }
  }

  if (provider.allowCustomPrefix()) {
    provider.setCustomPrefix(triggerWord.empty() ? std::string() : prefix + triggerWord);
    provider.setCustomIncludeInGlobalSearch(global);
  }
}

void LauncherPanel::finishActivation(
    LauncherProvider& provider, const std::string& resultId, bool copied, bool appLaunch
) {
  const bool trackUsage = m_config == nullptr || m_config->config().shell.launcher.trackUsage;
  if (trackUsage && provider.trackUsage()) {
    m_usageTracker.record(provider.id(), resultId);
  }
  const auto activated = std::ranges::find(m_results, resultId, &LauncherResult::id);
  const bool isImage = activated != m_results.end()
      && (activated->presentation == "clipboard-image" || isMediaPresentation(*activated));
  PanelManager::instance().closePanel(false);
  if (copied && provider.supportsAutoPaste() && m_onCopiedActivation) {
    m_onCopiedActivation(isImage);
  }
  if (appLaunch && m_onAppLaunch) {
    m_onAppLaunch();
  }
}

void LauncherPanel::addProvider(std::unique_ptr<LauncherProvider> provider) {
  applyProviderConfig(*provider);
  provider->initialize();
  LauncherProvider* providerPtr = provider.get();
  provider->setResultsChangedCallback([this, providerPtr] { onProviderResultsChanged(*providerPtr); });
  provider->setQueryRequestedCallback([this](const std::string& query) { setQuery(query); });
  provider->setActivationDoneCallback([this, providerPtr](const std::string& resultId, bool copied) {
    finishActivation(*providerPtr, resultId, copied);
  });
  m_providers.push_back(std::move(provider));
  if (providerPtr->id() == kApplicationsProviderId) {
    m_iconPrefetchTimer.start(std::chrono::seconds(3), [this] { prefetchAppIcons(); });
  }
}

void LauncherPanel::prefetchAppIcons() {
  const auto apps =
      std::ranges::find(m_providers, kApplicationsProviderId, [](const auto& provider) { return provider->id(); });
  if (m_iconPrefetching || apps == m_providers.end()) {
    return;
  }
  // The size the next open resolves at: create() sets the layout mode and the panel scale only on open.
  const int size = static_cast<int>(std::round(launcherIconSize(launcherListStyleFrom(
      usesBrowserLayout(), usesStartLayout(), m_config, shell::panel_surface::contentScale(m_config), panelCardOpacity()
  ))));
  const std::uint64_t key = (desktopEntriesVersion() << 32U) ^ (IconResolver::themeGeneration() << 16U)
      ^ static_cast<std::uint64_t>(size);
  if (key == m_iconPrefetchKey) {
    return;
  }
  std::vector<std::string> names{"application-x-executable"};
  for (const auto& result : (*apps)->query("")) {
    if (!result.iconName.empty() && result.iconPath.empty()) {
      names.push_back(result.iconName);
    }
  }
  struct Prefetch {
    std::uint64_t generation = 0;
    std::vector<std::pair<std::string, std::string>> paths;
  };
  m_iconPrefetching = true;
  SharedWorker::instance().post<Prefetch>(
      m_alive,
      [names = std::move(names), size] {
        IconResolver resolver;
        Prefetch out{.generation = IconResolver::themeGeneration(), .paths = {}};
        for (const auto& name : names) {
          out.paths.emplace_back(name, resolver.resolve(name, size));
        }
        return out;
      },
      [this, size, key](Prefetch prefetch) {
        m_iconPrefetching = false;
        const bool first = m_iconPrefetchKey == 0;
        m_iconPrefetchKey = key;
        for (auto& [name, path] : prefetch.paths) {
          m_iconResolver.prime(name, size, std::move(path), prefetch.generation);
        }
        if (first) {
          warmModeText();
        }
      }
  );
}

void LauncherPanel::warmModeText() {
  const float scale = shell::panel_surface::contentScale(m_config);
  const auto firstPage = [this](std::string_view id) {
    const auto provider = std::ranges::find(m_providers, id, [](const auto& p) { return p->id(); });
    return provider != m_providers.end() ? (*provider)->query("") : std::vector<LauncherResult>{};
  };
  constexpr std::size_t kRows = 8;
  const auto emoji = firstPage("Emoji");
  for (std::size_t i = 0; i < std::min(emoji.size(), kRows * kEmojiColumns); ++i) {
    m_textWarmup.emplace_back(emoji[i].badge, Tokens::componentLauncherEmoji * scale);
  }
  if (!emoji.empty()) {
    m_textWarmup.emplace_back(emoji.front().badge, Tokens::componentLauncherEmojiPreview * scale);
  }
  const auto symbols = firstPage("Symbols");
  for (std::size_t i = 0; i < std::min<std::size_t>(symbols.size(), 3 * kRows); ++i) {
    m_textWarmup.emplace_back(symbols[i].title, Style::fontSizeCaption * scale);
    m_textWarmup.emplace_back(symbols[i].title, Style::fontSizeBody * scale);
  }
  struct Progress {
    std::size_t items = 0;
    std::size_t waited = 0;
    noctalia::profiling::StopWatch watch;
  };
  const auto step = [this, progress = std::make_shared<Progress>(Progress{.items = m_textWarmup.size()})](
                        const auto& self
                    ) -> void {
    RenderContext* context = PanelManager::instance().renderContext();
    if (m_textWarmup.empty() || context == nullptr) {
      kLog.info(
          "text warm-up done: {} layouts in {:.0f} ms, {} ticks waited for a frame", progress->items,
          progress->watch.elapsedMs(), progress->waited
      );
      m_textWarmup.clear();
      return;
    }
    // One layout per tick, and none while a frame waits: a fallback-font layout takes 5-11 ms and cannot be split.
    if (!Surface::hasPendingFrameWork() && !Surface::hasPendingRenders()) {
      ScaledRenderer renderer(*context, 1.0F);
      const auto [text, size] = std::move(m_textWarmup.back());
      m_textWarmup.pop_back();
      (void)renderer.measureText(text, size);
    } else {
      ++progress->waited;
    }
    m_textWarmupTimer.start(std::chrono::milliseconds(16), [self] { self(self); });
  };
  step(step);
}

void LauncherPanel::clearDynamicProviders() {
  std::erase_if(m_providers, [](const std::unique_ptr<LauncherProvider>& provider) { return provider->isDynamic(); });
}

void LauncherPanel::clearProvidersWithIdPrefix(std::string_view prefix) {
  std::erase_if(m_providers, [&](const std::unique_ptr<LauncherProvider>& provider) {
    return provider->id().starts_with(prefix);
  });
}

void LauncherPanel::setScopedProvider(std::string_view providerId, std::string_view placeholder) {
  m_scopedProviderId = providerId;
  m_scopedPlaceholder = placeholder;
  if (m_ui.input != nullptr) {
    m_ui.input->setPlaceholder(launcherPlaceholder());
  }
}

void LauncherPanel::create() {
  m_launcherRowHeight = 0.0F;
  m_browserMode = usesBrowserLayout();
  const bool start = usesStartLayout();
  const bool bareField = m_browserMode || start;
  const float scale = contentScale();

  auto input = ui::input({
      .out = &m_ui.input,
      .placeholder = launcherPlaceholder(),
      .fontSize = (m_browserMode ? Tokens::componentLauncherFieldText
                       : start   ? Tokens::componentLauncherStartFieldText
                                 : Style::fontSizeBody)
          * scale,
      .controlHeight = (m_browserMode ? Tokens::componentLauncherSearch
                            : start   ? Tokens::componentLauncherStartField
                                      : Style::controlHeight)
          * scale,
      .horizontalPadding = bareField ? 0.0F : Style::spaceMd * scale,
      .clearButtonEnabled = !bareField,
      .frameVisible = !bareField,
      .surfaceOpacity = panelCardOpacity(),
      .onChange =
          [this](const std::string& text) {
            leaveProviderView();
            onInputChanged(text);
            if (m_ui.input == nullptr) {
              return;
            }
            const std::string preview = singleLinePreview(text);
            if (preview != text) {
              m_ui.input->setValue(preview);
            }
          },
      .onSubmit =
          [this](const std::string& /*text*/) {
            // The Start home with category cards has no current result: Enter waits for a query.
            if (m_ui.startCardGrid == nullptr || !m_ui.startCardGrid->visible()) {
              activateSelected();
            }
          },
      .onKeyEvent = [this](std::uint32_t sym, std::uint32_t modifiers) { return handleKeyEvent(sym, modifiers); },
  });
  if (m_ui.input != nullptr && m_ui.input->inputArea() != nullptr) {
    m_ui.input->inputArea()->setTabFocusKey("launcher.search");
    // The field keeps focus during key navigation, so it hears the ring show and hide; the current item redraws it.
    m_ui.input->inputArea()->setOnFocusVisibleChange([this] {
      if (m_ui.grid != nullptr) {
        m_ui.grid->notifyDataChanged();
      }
      if (m_ui.launcherSections != nullptr) {
        m_ui.launcherSections->notifyDataChanged();
      }
    });
  }

  auto categoryFilter = ui::segmented({
      .out = &m_ui.categoryFilter,
      .scale = scale,
      .compact = true,
      .surfaceOpacity = panelCardOpacity(),
      .equalSegmentWidths = true,
      .visible = false,
      .participatesInLayout = false,
      .configure = [](Segmented& segmented) { segmented.setAlign(FlexAlign::Center); },
  });

  auto body = ui::column({
      .out = &m_ui.body,
      .align = FlexAlign::Stretch,
      .fillWidth = true,
      .flexGrow = 1.0F,
  });
  if (m_browserMode) {
    body->setGap(Style::spaceSm * scale);
  }

  auto resultsViewport = ui::column({
      .out = &m_ui.resultsViewport,
      .align = FlexAlign::Stretch,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
      .flexGrow = 1.0F,
  });

  const LauncherListStyle initialStyle = launcherListStyleFrom(m_browserMode, usesStartLayout(), m_config, scale, panelCardOpacity());
  m_listAdapter = std::make_unique<LauncherResultAdapter>(initialStyle);
  m_gridAdapter = std::make_unique<LauncherAppGridAdapter>(initialStyle);
  m_listAdapter->setResults(&m_results);
  m_gridAdapter->setResults(&m_results);
  const auto onActivate = [this](std::size_t index) { activateAt(index); };
  const auto onSecondaryActivate = [this](std::size_t index, float ax, float ay) {
    (void)openAppActionsMenu(index, ax, ay);
  };
  m_launcherSectionsAdapter = std::make_unique<LauncherSectionsAdapter>(
      initialStyle, [this](std::size_t index) { selectResult(index, false); }, onActivate,
      onSecondaryActivate
  );
  m_launcherSectionsAdapter->setResults(&m_results);
  m_launcherSectionsAdapter->setOnNewWindow([this](std::size_t index) { activateNewWindow(index); });
  m_listAdapter->setOnActivate(onActivate);
  m_listAdapter->setOnSecondaryActivate(onSecondaryActivate);
  m_listAdapter->setOnReorder([this](std::size_t sourceIndex, std::size_t targetIndex) {
    if (sourceIndex >= m_results.size() || targetIndex >= m_results.size()) {
      return;
    }
    reorderPinnedApplication(m_results[sourceIndex].desktopEntryPath, m_results[targetIndex].desktopEntryPath);
  });
  m_gridAdapter->setOnActivate(onActivate);
  m_gridAdapter->setOnSecondaryActivate(onSecondaryActivate);
  m_gridAdapter->setOnReorder([this](std::size_t sourceIndex, std::size_t targetIndex) {
    if (sourceIndex >= m_results.size() || targetIndex >= m_results.size()) {
      return;
    }
    reorderPinnedApplication(m_results[sourceIndex].desktopEntryPath, m_results[targetIndex].desktopEntryPath);
  });

  resultsViewport->addChild(
      ui::virtualListView({
          .out = &m_ui.launcherSections,
          .contentScale = scale,
          .itemGap = Style::spaceXs * scale,
          .overscanItems = kRowOverscan,
          .adapter = m_launcherSectionsAdapter.get(),
          .flexGrow = 1.0F,
          .visible = false,
          .participatesInLayout = false,
          .configure = [pill = m_browserMode](VirtualListView& list) {
            list.setFillWidth(true);
            list.scrollView().setReserveScrollbarGutter(!pill);
          },
      })
  );

  // Stickers mode: pack chips under the grid; a click filters to that pack (DESIGN.md media modes).
  resultsViewport->addChild(ui::row({
      .out = &m_ui.packStrip,
      .align = FlexAlign::Center,
      .gap = Tokens::spaceP4 * scale,
      .paddingH = Tokens::spaceP4 * scale,
      .minHeight = Tokens::componentLauncherTabs * scale,
      .fillWidth = true,
      .visible = false,
      .participatesInLayout = false,
  }));

  // Emoji mode: one button per group under the grid; a click scrolls to that group (DESIGN.md media modes).
  resultsViewport->addChild(ui::row({
      .out = &m_ui.emojiStrip,
      .align = FlexAlign::Center,
      .justify = FlexJustify::SpaceBetween,
      .paddingH = Tokens::spaceP4 * scale,
      .minHeight = Tokens::componentLauncherTabs * scale,
      .fillWidth = true,
      .visible = false,
      .participatesInLayout = false,
  }));

  resultsViewport->addChild(
      ui::virtualGridView({
          .out = &m_ui.grid,
          .columns = 1,
          .cellHeight = launcherRowHeightEstimate(initialStyle),
          .squareCells = false,
          .columnGap = 0.0F,
          .rowGap = Style::spaceXs * scale,
          .overscanRows = kRowOverscan,
          .itemCursorShape = CursorShape::Pointer,
          .adapter = m_listAdapter.get(),
          .flexGrow = 1.0F,
          .onSelectionChanged =
              [this](std::optional<std::size_t> idx) {
                if (idx.has_value() && *idx < m_results.size()) {
                  m_selectedIndex = *idx;
                }
              },
          .configure = [](VirtualGridView& grid) { grid.setFillWidth(true); },
      })
  );
  m_ui.grid->setOnPageChanged([this](std::size_t page, std::size_t pages) { updatePageDots(page, pages); });

  resultsViewport->addChild(
      ui::row({
          .out = &m_ui.pageDotsRow,
          .align = FlexAlign::Center,
          .justify = FlexJustify::Center,
          .gap = Tokens::componentPageDotsGap * scale,
          .minHeight = Tokens::componentPageDotsRow * scale,
          .fillWidth = true,
          .visible = false,
          .participatesInLayout = false,
      })
  );

  auto detailScroll = ui::scrollView({
      .out = &m_ui.detailScroll,
      .contentScale = scale,
      .scrollbarVisible = true,
      .viewportPaddingH = Style::spaceSm * scale,
      .viewportPaddingV = Style::spaceSm * scale,
      .flexGrow = 1.0F,
      .visible = false,
      .participatesInLayout = false,
      .configure = [scale, opacity = panelCardOpacity()](ScrollView& scrollView) {
        scrollView.setCardStyle(scale, opacity);
      },
  });
  auto* detailContent = detailScroll->content();
  detailContent->setDirection(FlexDirection::Vertical);
  detailContent->setAlign(FlexAlign::Stretch);
  detailContent->setGap(Style::spaceSm * scale);
  detailContent->addChild(
      ui::label({
          .out = &m_ui.detailSubtitle,
          .fontSize = Style::fontSizeCaption * scale,
          .color = colorSpecFromRole(ColorRole::Label2),
          .maxLines = 1,
          .ellipsize = TextEllipsize::End,
          .visible = false,
          .participatesInLayout = false,
      })
  );
  detailContent->addChild(
      ui::label({
          .out = &m_ui.detailBody,
          .fontSize = Style::fontSizeBody * scale,
          .color = colorSpecFromRole(ColorRole::Label1),
          .maxLines = 0,
          .flexGrow = 1.0F,
      })
  );
  resultsViewport->addChild(std::move(detailScroll));

  resultsViewport->addChild(ui::column(
      {.out = &m_ui.emptyState, .align = FlexAlign::Center, .justify = FlexJustify::Center,
       .gap = Tokens::spaceP8 * scale, .fillWidth = true, .flexGrow = 1.0F,
       .visible = false, .participatesInLayout = false},
      ui::glyph({.out = &m_ui.emptyGlyph, .glyphSize = Tokens::componentLauncherRowIcon * scale,
                 .color = colorSpecFromRole(ColorRole::Label2)}),
      ui::label({.out = &m_ui.emptyLabel, .fontSize = Tokens::typeBody.size * scale,
                 .color = colorSpecFromRole(ColorRole::Label1)}),
      ui::label({.out = &m_ui.emptyHint, .fontSize = Tokens::typeFootnote.size * scale,
                 .color = colorSpecFromRole(ColorRole::Label2)})
  ));
  if (m_browserMode) {
    auto appsRow = ui::row({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceSm * scale,
        .fillWidth = true,
        .flexGrow = 1.0F,
    });
    appsRow->addChild(ui::column({
        .out = &m_ui.appsCategoryList,
        .align = FlexAlign::Stretch,
        .width = Tokens::componentLauncherCategoryList * scale,
        .visible = false,
        .participatesInLayout = false,
    }));
    appsRow->addChild(std::move(resultsViewport));
    body->addChild(std::move(appsRow));
  } else {
    body->addChild(std::move(resultsViewport));
  }

  if (start) {
    createStartSheet(std::move(input), std::move(body));
    m_ui.categoryFilter = nullptr;
  } else if (m_browserMode) {
    // The panel does not pad this content (padsContent): the field fills the 56 pill edge to edge.
    auto container = ui::column({
        .out = &m_ui.container,
        .align = FlexAlign::Stretch,
        .gap = Tokens::spaceP8 * scale,
        .fillWidth = true,
        .fillHeight = true,
    });

    // Rulebook 9.14: pill h 56, symbol 20 label_2 at inset 20, g 12, title-3 field.
    input->setFlexGrow(1.0F);
    // DESIGN.md "Show all" B: fill_1 capsule h 24, footnote label_1, x symbol; a click leaves the scope.
    const auto filesToken = [this, scale] {
      auto token = ui::row({
          .out = &m_ui.filesToken,
          .align = FlexAlign::Center,
          .gap = Tokens::spaceP4 * scale,
          .paddingH = Tokens::spaceP8 * scale,
          .fill = colorSpecFromRole(ColorRole::Fill1),
          .radius = Tokens::sizeControlS * 0.5F * scale,
          .minHeight = Tokens::sizeControlS * scale,
          .visible = filesScope(),
          .participatesInLayout = filesScope(),
      });
      token->addChild(ui::label({
          .out = &m_ui.filesTokenLabel,
          .text = i18n::tr("launcher.files.title"),
          .fontSize = Style::fontSizeCaption * scale,
          .color = colorSpecFromRole(ColorRole::Label1),
      }));
      token->addChild(ui::glyph({.glyph = "x", .glyphSize = Tokens::sizeSymbolInline * scale, .color = colorSpecFromRole(ColorRole::Label2)}));
      auto area = std::make_unique<InputArea>();
      area->setParticipatesInLayout(false);
      area->setCursorShape(CursorShape::Pointer);
      area->setOnClick([this](const InputArea::PointerData&) { setFilesScope(false); });
      token->addChild(std::move(area));
      return token;
    };
    // Concept C search row: the capsule (h 56, symbol 20 label_2 at inset 20, g 12) and four round mode drops, each its own glass.
    auto capsule = ui::row(
        {.align = FlexAlign::Center,
         .gap = Tokens::spaceP12 * scale,
         .paddingH = Tokens::spaceP20 * scale,
         .minHeight = Tokens::componentLauncherSearch * scale},
        ui::glyph(
            {.out = &m_ui.pillSearchGlyph,
             .glyph = "search",
             .glyphSize = Tokens::sizeSymbolL * scale,
             .color = colorSpecFromRole(ColorRole::Label2)}
        ),
        filesToken(),
        std::move(input)
    );
    capsule->setFlexGrow(1.0F);
    styleGlassPiece(*capsule, Style::scaledRadius(Tokens::componentLauncherSearchRadius, scale), scale, panelCardOpacity());
    auto searchRow = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
    searchRow->addChild(std::move(capsule));
    constexpr std::array<std::string_view, 4> kDropGlyphs{"layout-grid", "folder", "clipboard", "mood-smile"};
    constexpr std::array<std::string_view, 4> kDropTips{"launcher.mode.apps", "launcher.mode.files", "launcher.mode.clipboard", "launcher.mode.emoji"};
    const float drop = Tokens::componentLauncherModeDrop * scale;
    for (std::size_t i = 0; i < m_ui.modeDrops.size(); ++i) {
      auto node = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .minHeight = drop});
      node->setMinWidth(drop);
      node->setMaxWidth(drop);
      styleGlassPiece(*node, drop * 0.5F, scale, panelCardOpacity());
      node->addChild(ui::glyph({
          .out = &m_ui.modeDrops[i].glyph,
          .glyph = std::string(kDropGlyphs[i]),
          .glyphSize = Tokens::sizeSymbolL * scale,
          .color = colorSpecFromRole(ColorRole::Label1),
      }));
      auto area = std::make_unique<InputArea>();
      area->setParticipatesInLayout(false);
      area->setCursorShape(CursorShape::Pointer);
      area->setSize(drop, drop);
      area->setTooltip(i18n::tr(std::string(kDropTips[i])));
      area->setOnClick([this, i](const InputArea::PointerData&) { toggleModeDrop(i); });
      node->addChild(std::move(area));
      m_ui.modeDrops[i].node = node.get();
      searchRow->addChild(std::move(node));
    }
    if (m_config == nullptr || m_config->config().shell.launcher.showSessionButton) {
      // Power: Lock, Log Out, Sleep, Restart, Shut Down, one click from the launcher as in a Start menu.
      auto node = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .minHeight = drop});
      node->setMinWidth(drop);
      node->setMaxWidth(drop);
      styleGlassPiece(*node, drop * 0.5F, scale, panelCardOpacity());
      node->addChild(ui::glyph({
          .glyph = "power",
          .glyphSize = Tokens::sizeSymbolL * scale,
          .color = colorSpecFromRole(ColorRole::Label1),
      }));
      auto area = std::make_unique<InputArea>();
      area->setParticipatesInLayout(false);
      area->setCursorShape(CursorShape::Pointer);
      area->setSize(drop, drop);
      area->setTooltip(i18n::tr("launcher.mode.power"));
      area->setOnClick([this](const InputArea::PointerData&) { setMode(kSessionProviderId); });
      node->addChild(std::move(area));
      searchRow->addChild(std::move(node));
    }
    container->addChild(std::move(searchRow));

    // The results: one glass piece under the search row (r 28, p 8); it shows only once the pill expands.
    auto results = ui::column({
        .out = &m_ui.resultsPiece,
        .align = FlexAlign::Stretch,
        .padding = Tokens::componentLauncherResultsPadding * scale,
        .fillWidth = true,
        .visible = false,
        .participatesInLayout = false,
    });
    styleGlassPiece(*results, Style::scaledRadius(Tokens::componentLauncherResultsRadius, scale), scale, panelCardOpacity());
    results->setFlexGrow(1.0F);
    results->addChild(ui::row({
        .out = &m_ui.modeTabs,
        .align = FlexAlign::Center,
        .gap = Tokens::spaceP4 * scale,
        .paddingH = Tokens::spaceP12 * scale,
        .minHeight = Tokens::componentLauncherTabs * scale,
        .fillWidth = true,
        .visible = false,
        .participatesInLayout = false,
    }));
    m_ui.modeTabItems.clear();
    results->addChild(ui::row({
        .out = &m_ui.kindTabs,
        .align = FlexAlign::Center,
        .gap = Tokens::spaceP4 * scale,
        .paddingH = Tokens::spaceP12 * scale,
        .minHeight = Tokens::componentLauncherTabs * scale,
        .fillWidth = true,
        .visible = false,
        .participatesInLayout = false,
    }));
    m_ui.kindTabItems.clear();
    body->setPadding(0.0F);
    body->setVisible(false);
    body->setParticipatesInLayout(false);

    // Direction C: list | preview. The preview shows the current row: icon 64, title-3, kind, actions, details.
    body->setDirection(FlexDirection::Horizontal);
    body->setAlign(FlexAlign::Stretch);
    body->setGap(0.0F);
    // Clipboard: the preview is its own glass piece beside the list card (proto surfaces.css .s-clip, .s-prev).
    auto preview = ui::column({
        .out = &m_ui.previewPane,
        .align = FlexAlign::Stretch,
        .gap = Tokens::spaceP8 * scale,
        .padding = Tokens::spaceP16 * scale,
        .flexGrow = 1.0F,
        .visible = false,
        .participatesInLayout = false,
    });
    styleGlassPiece(*preview, Style::scaledRadius(Tokens::componentLauncherResultsRadius, scale), scale, panelCardOpacity());
    const float previewIcon = Tokens::componentLauncherIcon * scale;
    preview->addChild(ui::image({.out = &m_ui.previewImage, .width = previewIcon, .height = previewIcon, .visible = false}));
    preview->addChild(ui::glyph({
        .out = &m_ui.previewGlyph,
        .glyphSize = previewIcon * 0.75F,
        .color = colorSpecFromRole(ColorRole::Label1),
        .visible = false,
    }));
    preview->addChild(ui::label({
        .out = &m_ui.previewEmoji,
        .fontSize = Tokens::componentLauncherEmojiPreview * scale,
        .color = colorSpecFromRole(ColorRole::Label1),
        .maxLines = 1,
        .visible = false,
        .participatesInLayout = false,
    }));
    preview->addChild(ui::label({
        .out = &m_ui.previewTitle,
        .fontSize = Tokens::typeTitle3.size * scale,
        .fontWeight = FontWeight::SemiBold,
        .color = colorSpecFromRole(ColorRole::Label1),
        .maxLines = 2,
        .ellipsize = TextEllipsize::End,
    }));
    preview->addChild(ui::label({
        .out = &m_ui.previewKind,
        .fontSize = Style::fontSizeCaption * scale,
        .color = colorSpecFromRole(ColorRole::Label2),
        .maxLines = 1,
        .ellipsize = TextEllipsize::End,
    }));
    // A new preview image holds no picture yet: the next selection decodes again.
    m_previewShotId.clear();
    preview->addChild(ui::image({
        .out = &m_ui.previewShot,
        .width = Tokens::componentLauncherPreviewMedia * scale * 1.75F,
        .height = Tokens::componentLauncherPreviewMedia * scale,
        .visible = false,
        .participatesInLayout = false,
        .configure = [scale](Image& image) {
          image.setFit(ImageFit::Contain);
          image.setRadius(Style::scaledRadius(Tokens::radiusR12, scale));
        },
    }));
    // Clipboard text: monospace in a fill_1 box (.agent/mockups/launcher-media.html clipboard).
    preview->addChild(ui::column(
        {
            .out = &m_ui.previewBodyBox,
            .align = FlexAlign::Start,
            .padding = Tokens::spaceP12 * scale,
            .fill = colorSpecFromRole(ColorRole::Fill1),
            .radius = Style::scaledRadius(Tokens::radiusR8, scale),
            .minHeight = Tokens::componentLauncherPreviewMedia * 0.75F * scale,
            .fillWidth = true,
            .visible = false,
            .participatesInLayout = false,
        },
        ui::label({
            .out = &m_ui.previewBody,
            .fontSize = Style::fontSizeCaption * scale,
            .fontFamily = std::string("monospace"),
            .color = colorSpecFromRole(ColorRole::Label1),
            .maxLines = 6,
            .ellipsize = TextEllipsize::End,
        })
    ));
    // The text box fills the card down to the actions (proto .s-prev pre flex 1).
    m_ui.previewBodyBox->setFlexGrow(1.0F);
    auto tones = ui::row({
        .out = &m_ui.previewTones,
        .align = FlexAlign::Center,
        .gap = Tokens::spaceP4 * scale,
        .visible = false,
        .participatesInLayout = false,
    });
    for (std::size_t i = 0; i < m_ui.previewToneLabels.size(); ++i) {
      auto cell = ui::row({
          .align = FlexAlign::Center,
          .justify = FlexJustify::Center,
          .radius = Style::scaledRadius(Tokens::radiusR8, scale),
          .minWidth = Tokens::sizeControlM * scale,
          .minHeight = Tokens::sizeControlM * scale,
      });
      cell->addChild(ui::label({.out = &m_ui.previewToneLabels[i], .fontSize = Tokens::componentLauncherEmoji * scale, .maxLines = 1}));
      auto area = std::make_unique<InputArea>();
      area->setParticipatesInLayout(false);
      area->setCursorShape(CursorShape::Pointer);
      area->setFrameSize(Tokens::sizeControlM * scale, Tokens::sizeControlM * scale);
      area->setOnClick([this, i](const InputArea::PointerData&) { activateEmojiVariant(i); });
      cell->addChild(std::move(area));
      tones->addChild(std::move(cell));
    }
    preview->addChild(std::move(tones));
    auto actions = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
    actions->setPadding(Tokens::spaceP12 * scale, 0.0F, 0.0F, 0.0F);
    actions->addChild(ui::button({
        .out = &m_ui.previewOpen,
        .text = i18n::tr("launcher.pill.open-hint"),
        .controlHeight = Tokens::sizeControlM * scale,
        .variant = ButtonVariant::Primary,
        .onClick = [this] { activateSelected(); },
    }));
    actions->addChild(ui::button({
        .out = &m_ui.previewOpenImage,
        .text = i18n::tr("launcher.clipboard.open"),
        .controlHeight = Tokens::sizeControlM * scale,
        .variant = ButtonVariant::Default,
        .visible = false,
        .participatesInLayout = false,
        .onClick = [this] { openSelectedClipboardImage(); },
    }));
    actions->addChild(ui::button({
        .out = &m_ui.previewCopyPath,
        .text = i18n::tr("launcher.files.copy-path"),
        .controlHeight = Tokens::sizeControlM * scale,
        .variant = ButtonVariant::Default,
        .visible = false,
        .participatesInLayout = false,
        .onClick = [this] { copySelectedClipboardPaths(); },
    }));
    actions->addChild(ui::button({
        .out = &m_ui.previewAction,
        .controlHeight = Tokens::sizeControlM * scale,
        .variant = ButtonVariant::Default,
        .visible = false,
        .participatesInLayout = false,
        .onClick = [this] { activatePreviewAction(); },
    }));
    actions->addChild(ui::button({
        .out = &m_ui.previewDelete,
        .text = i18n::tr("launcher.clipboard.delete"),
        .controlHeight = Tokens::sizeControlM * scale,
        .variant = ButtonVariant::Default,
        .visible = false,
        .participatesInLayout = false,
        .onClick = [this] { deleteSelectedClipboardEntry(); },
    }));
    preview->addChild(std::move(actions));
    auto meta = ui::column({.align = FlexAlign::Stretch, .fillWidth = true});
    meta->setPadding(Tokens::spaceP12 * scale, 0.0F, 0.0F, 0.0F);
    for (std::size_t i = 0; i < m_ui.previewMetaRows.size(); ++i) {
      auto metaRow = ui::row({
          .out = &m_ui.previewMetaRows[i],
          .align = FlexAlign::Center,
          .justify = FlexJustify::SpaceBetween,
          .minHeight = Tokens::sizeControlM * scale,
          .fillWidth = true,
          .visible = false,
          .participatesInLayout = false,
      });
      metaRow->addChild(ui::label({.out = &m_ui.previewMetaKeys[i], .fontSize = Style::fontSizeCaption * scale, .color = colorSpecFromRole(ColorRole::Label2)}));
      metaRow->addChild(ui::label({.out = &m_ui.previewMetaValues[i], .fontSize = Style::fontSizeCaption * scale, .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1, .ellipsize = TextEllipsize::End}));
      meta->addChild(std::move(metaRow));
    }
    preview->addChild(std::move(meta));
    results->addChild(std::move(body));

    // Rulebook 9.14 footer: hairline, h 36, count leading, key hints trailing.
    const auto keyHint = [scale](std::string text, std::string key, Label** out = nullptr) {
      return ui::row(
          {.align = FlexAlign::Center, .gap = Tokens::spaceP4 * scale},
          ui::label({.out = out, .text = std::move(text), .fontSize = Style::fontSizeCaption * scale, .color = colorSpecFromRole(ColorRole::Label2)}),
          ui::row(
              {.align = FlexAlign::Center,
               .paddingH = Tokens::spaceP4 * scale,
               .fill = colorSpecFromRole(ColorRole::Fill1),
               .radius = Style::scaledRadius(Tokens::radiusR4, scale)},
              ui::label({.text = std::move(key), .fontSize = Style::fontSizeCaption * scale, .color = colorSpecFromRole(ColorRole::Label2)})
          )
      );
    };
    auto footer = ui::column({.out = &m_ui.pillFooter, .align = FlexAlign::Stretch, .visible = false, .participatesInLayout = false});
    // The hairline is part of the footer's height.
    constexpr float kHairline = 1.0F;
    footer->addChild(ui::separator({.color = colorSpecFromRole(ColorRole::Separator), .thickness = kHairline, .spacing = 0.0F}));
    auto footerRow = ui::row({
        .align = FlexAlign::Center,
        .gap = Tokens::spaceP12 * scale,
        .paddingH = Tokens::spaceP12 * scale,
        .minHeight = Tokens::componentLauncherFooter * scale - kHairline,
        .fillWidth = true,
    });
    footerRow->addChild(ui::label({
        .out = &m_ui.pillCount,
        .fontSize = Style::fontSizeCaption * scale,
        .color = colorSpecFromRole(ColorRole::Label3),
        .flexGrow = 1.0F,
    }));
    footerRow->addChild(keyHint(i18n::tr("launcher.pill.open"), "↩", &m_ui.pillOpenHint));
    footerRow->addChild(keyHint(i18n::tr("launcher.pill.actions-hint"), "Ctrl K"));
    auto kindHint = keyHint(i18n::tr("launcher.pill.kind-hint"), "⇥");
    m_ui.pillKindHint = kindHint.get();
    footerRow->addChild(std::move(kindHint));
    auto backHint = keyHint(i18n::tr("launcher.pill.back-hint"), "⌫");
    m_ui.pillBackHint = backHint.get();
    footerRow->addChild(std::move(backHint));
    footerRow->addChild(keyHint(i18n::tr("launcher.pill.close-hint"), "Esc"));
    footer->addChild(std::move(footerRow));
    results->addChild(std::move(footer));
    auto stage = ui::row({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
    stage->setFlexGrow(1.0F);
    stage->addChild(std::move(results));
    stage->addChild(std::move(preview));
    container->addChild(std::move(stage));
    setRoot(std::move(container));
    // The rulebook 9.14 sheet has no category tabs: the filter is not in the tree and dies with this scope.
    m_ui.categoryFilter = nullptr;
  } else {
    auto container = ui::column({
        .out = &m_ui.container,
        .align = FlexAlign::Stretch,
        .gap = Style::spaceSm * scale,
    });
    container->addChild(std::move(input));
    container->addChild(std::move(categoryFilter));
    container->addChild(std::move(body));
    setRoot(std::move(container));
  }

  if (m_animations != nullptr) {
    root()->setAnimationManager(m_animations);
  }

  m_appIconColorizeConn = shellAppIconColorizationChanged().connect([this] { refreshLauncherAppIconColorization(); });
  m_togglePaletteConn = paletteChanged().connect([this] {
    if (m_ui.input != nullptr && std::ranges::contains(m_results, "quick-toggle", &LauncherResult::presentation)) {
      reapplyCurrentQuery();
    }
  });

  syncLauncherListStyle();
}

void LauncherPanel::refreshLauncherAppIconColorization() {
  if (m_listAdapter == nullptr || m_gridAdapter == nullptr || m_ui.grid == nullptr) {
    return;
  }
  const LauncherListStyle style = launcherListStyleFrom(m_browserMode, usesStartLayout(), m_config, contentScale(), panelCardOpacity());
  m_listAdapter->setListStyle(style);
  m_gridAdapter->setListStyle(style);
  if (m_launcherSectionsAdapter != nullptr) {
    m_launcherSectionsAdapter->setListStyle(style);
  }
  m_ui.grid->notifyDataChanged();
  if (m_ui.launcherSections != nullptr) {
    m_ui.launcherSections->notifyDataChanged();
  }
}

void LauncherPanel::updatePageDots(std::size_t page, std::size_t pages) {
  if (m_ui.pageDotsRow == nullptr || m_ui.grid == nullptr) {
    return;
  }
  const bool show = m_usingAppGrid && pages > 1;
  // Called from inside the grid's layout pass, where these changes do not mark the panel dirty.
  m_pageDotsChanged = true;
  m_ui.pageDotsRow->setVisible(show);
  m_ui.pageDotsRow->setParticipatesInLayout(show);
  const float s = contentScale();
  const float dot = Tokens::componentPageDotsDot * s;
  if (m_ui.pageDots.size() != pages) {
    while (!m_ui.pageDotsRow->children().empty()) {
      m_ui.pageDotsRow->removeChild(m_ui.pageDotsRow->children().back().get());
    }
    m_ui.pageDots.clear();
    for (std::size_t i = 0; i < pages; ++i) {
      auto pill = std::make_unique<Flex>();
      pill->setMinHeight(dot);
      pill->setRadius(dot * 0.5F);
      auto area = std::make_unique<InputArea>();
      area->setParticipatesInLayout(false);
      area->setHitTestOutset({.left = dot * 0.5F, .top = dot, .right = dot * 0.5F, .bottom = dot});
      area->setOnClick([this, i](const InputArea::PointerData&) { m_ui.grid->scrollToPage(i); });
      m_ui.pageDots.push_back(pill.get());
      pill->addChild(std::move(area));
      m_ui.pageDotsRow->addChild(std::move(pill));
    }
  }
  for (std::size_t i = 0; i < m_ui.pageDots.size(); ++i) {
    const bool current = i == page;
    const float width = dot;
    m_ui.pageDots[i]->setMinWidth(width);
    m_ui.pageDots[i]->setMaxWidth(width);
    m_ui.pageDots[i]->setFill(colorSpecFromRole(current ? ColorRole::Label1 : ColorRole::Label3));
    auto* area = static_cast<InputArea*>(m_ui.pageDots[i]->children().front().get());
    area->setFrameSize(width, dot);
  }
}

bool LauncherPanel::shouldUseAppGrid() const {
  if (usesStartLayout()) {
    return m_query.empty() && m_view.providerViewId().empty() && startView() == ShellConfig::LauncherStartView::Grid
        && !m_results.empty();
  }
  if (m_browserMode) {
    return appsView() && !m_results.empty() && supportsResultGrid();
  }
  return m_config != nullptr && m_config->config().shell.launcher.appGrid && !m_results.empty() && supportsResultGrid();
}

bool LauncherPanel::supportsResultGrid() const {
  if (!m_launcherShowIcons || shouldUseDetailPresentation()) {
    return false;
  }
  if (showingProviderOverview()) {
    return true;
  }
  const auto providerSupportsGrid = [this](std::string_view id) {
    const auto provider = std::ranges::find(m_providers, id, [](const auto& candidate) { return candidate->id(); });
    return provider != m_providers.end() && (*provider)->supportsGrid();
  };
  if (!m_resultProviderId.empty()) {
    return providerSupportsGrid(m_resultProviderId);
  }
  return std::ranges::all_of(m_results, [&](const LauncherResult& result) {
    return providerSupportsGrid(result.providerId);
  });
}

void LauncherPanel::queueResultsTransition(ResultsTransition transition) {
  if (!m_browserMode || transition == ResultsTransition::None) {
    return;
  }
  m_pendingResultsTransition = transition;
}

void LauncherPanel::animateResultsTransition() {
  const ResultsTransition transition = std::exchange(m_pendingResultsTransition, ResultsTransition::None);
  if (transition == ResultsTransition::None || m_ui.resultsViewport == nullptr) {
    return;
  }

  AnimationManager* animations = m_ui.resultsViewport->animationManager();
  if (animations == nullptr) {
    m_ui.resultsViewport->setOpacity(1.0F);
    m_ui.resultsViewport->setScale(1.0F);
    m_ui.resultsViewport->setTranslation(0.0F, 0.0F);
    return;
  }

  animations->cancelForOwner(m_ui.resultsViewport);
  constexpr float startOpacity = 0.78F;
  Flex* const viewport = m_ui.resultsViewport;
  const float visualDirection = transition == ResultsTransition::NavigationForward ? 1.0F : -1.0F;
  const float direction = Style::rtl() ? -visualDirection : visualDirection;
  const float travel = std::min(viewport->width() * 0.12F, 72.0F * contentScale());
  viewport->setOpacity(startOpacity);
  viewport->setScale(1.0F);
  // The slide is a translation over the laid-out place: a mode change mid-slide moves the place (the Apps category
  // list comes and goes), and the slide must end where layout puts the list now.
  viewport->setTranslation(direction * travel, 0.0F);
  animations->animateSpring(
      0.0F, 1.0F, Style::spring(Tokens::springPage),
      [viewport, direction, travel](float progress) {
        viewport->setOpacity(startOpacity + (1.0F - startOpacity) * progress);
        viewport->setTranslation(direction * travel * (1.0F - progress), 0.0F);
      },
      [viewport] {
        viewport->setOpacity(1.0F);
        viewport->setScale(1.0F);
        viewport->setTranslation(0.0F, 0.0F);
      },
      viewport
  , 0.0F, Unit::Progress);
}

void LauncherPanel::doLayout(Renderer& renderer, float width, float height) {
  if (m_ui.container == nullptr || m_ui.input == nullptr) {
    return;
  }

  if (m_categoryFilterRebuildPending) {
    rebuildCategoryFilter();
  }
  updateLauncherOptionButtons();
  syncLauncherListStyle();
  syncLauncherViewLayout(&renderer);
  if (m_browserMode) {
    bindPreview(renderer);
  }
  if (m_ui.startFooter != nullptr) {
    const Radii body = PanelManager::instance().bodyRadii();
    m_ui.startFooter->setRadii(Radii{0.0F, 0.0F, body.br, body.bl});
  }

  m_ui.container->setSize(width, height);
  m_ui.container->layout(renderer);
  const float previousRowHeight = m_launcherRowHeight;
  updateLauncherGridMetrics(renderer);
  if (std::abs(previousRowHeight - m_launcherRowHeight) >= 0.5F || m_pageDotsChanged) {
    m_pageDotsChanged = false;
    m_ui.container->layout(renderer);
  }
}

void LauncherPanel::doUpdate(Renderer& renderer) {
  if (m_browserMode || usesStartLayout()) {
    syncLauncherAvatar(renderer);
  }
}

void LauncherPanel::syncLauncherAvatar(Renderer& renderer) {
  if (m_ui.launcherAvatar == nullptr || m_ui.launcherAvatarFallback == nullptr || m_config == nullptr) {
    return;
  }

  const std::string displayPath = shell::avatarDisplayPath(m_accounts, m_config->config());
  if (displayPath.empty()) {
    m_launcherAvatarPath.clear();
    m_ui.launcherAvatar->clear(renderer);
    m_ui.launcherAvatar->setVisible(false);
    m_ui.launcherAvatar->setParticipatesInLayout(false);
    m_ui.launcherAvatarFallback->setVisible(true);
    m_ui.launcherAvatarFallback->setParticipatesInLayout(true);
    return;
  }

  if (displayPath != m_launcherAvatarPath) {
    m_launcherAvatarPath = displayPath;
    m_ui.launcherAvatar->clear(renderer);
    m_ui.launcherAvatar->setVisible(false);
    m_ui.launcherAvatar->setParticipatesInLayout(false);
    m_ui.launcherAvatarFallback->setVisible(true);
    m_ui.launcherAvatarFallback->setParticipatesInLayout(true);
  }

  const int targetSize = static_cast<int>(std::round(Tokens::componentLauncherStartAvatar * contentScale()));
  const bool ready =
      m_ui.launcherAvatar->load(renderer, displayPath, {.targetSize = targetSize, .decode = {.centerSquareCrop = true}})
      == ImageLoad::Ready;
  if (ready) {
    m_ui.launcherAvatar->setVisible(true);
    m_ui.launcherAvatar->setParticipatesInLayout(true);
    m_ui.launcherAvatarFallback->setVisible(false);
    m_ui.launcherAvatarFallback->setParticipatesInLayout(false);
  }
}

std::string LauncherPanel::handoffContext() const {
  if (appsView()) {
    return std::string(kAppsContext);
  }
  return modeProviderId().empty() ? m_query : std::string(kModeContextPrefix) + std::string(modeProviderId());
}

void LauncherPanel::onOpen(std::string_view context) {
  for (auto& provider : m_providers) {
    applyProviderConfig(*provider);
    provider->onLauncherOpened();
  }

  // Pick up apps installed since the last scan (notably Nix profile swaps that
  // inotify cannot observe). Cheap stat-only check; only rescans on real change.
  refreshDesktopEntriesIfSourcesChanged();

  m_activeCategoryType = All;
  m_activeCategorySlotIndex = 0;
  m_activeCategory.clear();
  m_currentCategories.clear();
  m_categoryFilterSlots.clear();
  m_hasRecentlyUsed = false;
  m_hasPinnedApplications = false;
  m_categoryFilterRebuildPending = true;
  m_applyDefaultViewPending = m_browserMode;
  m_startShowAllPins = false;
  if (filesScope()) {
    setFilesScope(false);
  }
  m_view.set(launcher_view::Default{});

  // "mode:<provider>" or a mode provider's prefix (Mod+Alt+Period sends "/emo") opens that mode with an empty field.
  std::string initialValue(context);
  bool openFiles = false;
  if (m_browserMode) {
    std::string_view requested;
    const bool modeContext = initialValue.starts_with(kModeContextPrefix);
    if (modeContext) {
      requested = std::string_view(initialValue).substr(kModeContextPrefix.size());
    } else {
      for (const std::string_view id : kModeProviders) {
        const auto provider = std::ranges::find(m_providers, id, [](const auto& p) { return p->id(); });
        if (provider != m_providers.end() && !(*provider)->prefix().empty()
            && StringUtils::trim(initialValue) == (*provider)->prefix()) {
          requested = id;
        }
      }
    }
    const auto known = std::ranges::find(kModeProviders, requested);
    if (!requested.empty() && known != kModeProviders.end()
        && std::ranges::any_of(m_providers, [&](const auto& p) { return p->id() == requested; })) {
      m_view.set(launcher_view::Media{.providerId = std::string(requested)});
    }
    openFiles = requested == "Files";
    if (isAppsQuery(initialValue)) {
      m_view.set(launcher_view::Apps{});
      initialValue.clear();
    }
    if (modeContext || !modeProviderId().empty()) {
      initialValue.clear(); // an unknown mode opens plain search, never a search for "mode:..."
    }
    syncModeTabs();
  } else if (isAppsQuery(initialValue)) {
    initialValue.clear(); // the Start and plain layouts open on their app list
  }
  if (m_ui.input != nullptr) {
    m_ui.input->setPlaceholder(launcherPlaceholder());
    m_ui.input->setValue(singleLinePreview(initialValue));
  }
  if (m_ui.grid != nullptr) {
    m_ui.grid->scrollView().setScrollOffset(0.0F);
  }
  if (m_ui.launcherSections != nullptr) {
    m_ui.launcherSections->scrollView().setScrollOffset(0.0F);
  }
  if (openFiles) {
    setFilesScope(true);
  } else {
    onInputChanged(initialValue);
  }
}

void LauncherPanel::onClose() {
  stopPreviewGif();
  m_iconPrefetchTimer.start(std::chrono::seconds(1), [this] { prefetchAppIcons(); });
  if (m_actionsMenu != nullptr && m_actionsMenu->isOpen()) {
    m_actionsMenu->close();
  }
  if (m_asyncTextures != nullptr) {
    // About one screen of row icons stays resident, so the next open draws them in its first frame.
    DeferredCall::callLater([asyncTextures = m_asyncTextures] { asyncTextures->trimUnused(32); });
  }

  for (auto& provider : m_providers) {
    provider->reset();
  }

  m_query.clear();
  m_results.clear();
  m_allResults.clear();
  m_scopedProviderId.clear();
  m_scopedPlaceholder.clear();
  m_view.set(launcher_view::Default{});
  m_kindIndex = 0;
  m_packIndex = 0;
  if (auto* stickers = stickersProvider()) {
    stickers->setPack({});
  }
  if (auto* files = filesProvider()) {
    files->setScopeKind({});
  }
  m_activeCategoryType = All;
  m_activeCategorySlotIndex = 0;
  m_activeCategory.clear();
  m_currentCategories.clear();
  m_categoryFilterSlots.clear();
  m_hasRecentlyUsed = false;
  m_hasPinnedApplications = false;
  m_categoryFilterRebuildPending = false;
  m_applyDefaultViewPending = false;
  m_syncingLauncherNavigation = false;
  m_pendingResultsTransition = ResultsTransition::None;
  m_selectedIndex = 0;
  m_usingAppGrid = false;
  m_launcherRowHeight = 0.0F;

  if (m_ui.resultsViewport != nullptr) {
    m_ui.resultsViewport->setTranslation(0.0F, 0.0F);
    m_ui.resultsViewport->setOpacity(1.0F);
  }
  if (m_ui.grid != nullptr) {
    m_ui.grid->setAdapter(nullptr);
  }
  if (m_ui.launcherSections != nullptr) {
    m_ui.launcherSections->setAdapter(nullptr);
  }
  m_listAdapter.reset();
  m_gridAdapter.reset();
  m_launcherSectionsAdapter.reset();

  // The scene tree (and all nodes) is destroyed by PanelManager after onClose().
  m_ui = {};
  m_launcherAvatarPath.clear();
  clearReleasedRoot();
}

void LauncherPanel::onIconThemeChanged() { reapplyCurrentQuery(); }

void LauncherPanel::clearUsage() {
  m_usageTracker.clear();
  if (m_ui.input != nullptr) {
    reapplyCurrentQuery();
  }
}

void LauncherPanel::syncUsageOrderingState() {
  if (m_ui.input != nullptr) {
    reapplyCurrentQuery();
  }
}

void LauncherPanel::reapplyCurrentQuery() {
  std::string selectedProvider;
  std::string selectedId;
  // A row the user moved to stays selected; the default first row follows the new first row (a late answer would
  // otherwise leave the web row, which answers first, selected above it).
  if (m_selectedIndex > 0 && m_selectedIndex < m_results.size()) {
    selectedProvider = m_results[m_selectedIndex].providerId;
    selectedId = m_results[m_selectedIndex].id;
  }

  onInputChanged(m_query);

  if (!selectedId.empty()) {
    for (std::size_t i = 0; i < m_results.size(); ++i) {
      if (m_results[i].providerId == selectedProvider && m_results[i].id == selectedId) {
        m_selectedIndex = i;
        break;
      }
    }
  }
  refreshResults();
}

void LauncherPanel::setQuery(const std::string& query) {
  if (m_ui.input == nullptr) {
    return;
  }
  leaveProviderView();
  m_ui.input->setValue(singleLinePreview(query));
  if (m_ui.grid != nullptr) {
    m_ui.grid->scrollView().setScrollOffset(0.0F);
  }
  if (m_ui.launcherSections != nullptr) {
    m_ui.launcherSections->scrollView().setScrollOffset(0.0F);
  }
  onInputChanged(query);
}

void LauncherPanel::onProviderResultsChanged(const LauncherProvider& provider) {
  // Only re-gather while the panel is open and built; after onClose the scene
  // nodes are gone and a refresh would touch null grid/label pointers.
  if (m_ui.input == nullptr || !m_searchBroker.acceptsAnswer(provider)) {
    return;
  }
  reapplyCurrentQuery();
}

InputArea* LauncherPanel::initialFocusArea() const { return m_ui.input != nullptr ? m_ui.input->inputArea() : nullptr; }

bool LauncherPanel::ignorePointerEvent() const {
  return m_config != nullptr && m_config->config().shell.launcher.ignoreMouse;
}

void LauncherPanel::onInputChanged(const std::string& text) {
  const auto desktopVersion = desktopEntriesVersion();
  if (desktopVersion != m_desktopEntriesVersion) {
    m_iconResolver.invalidateMissingCache();
    m_desktopEntriesVersion = desktopVersion;
  }

  m_query = text;
  m_resultProviderId.clear();
  if (showingProviderOverview()) {
    m_view.set(launcher_view::Default{});
  }
  if ((m_browserMode || usesStartLayout()) && !text.empty() && m_activeCategoryType != All) {
    m_activeCategoryType = All;
    const auto allSlot = std::ranges::find(m_categoryFilterSlots, All, &CategoryFilterSlot::type);
    m_activeCategorySlotIndex =
        allSlot == m_categoryFilterSlots.end() ? 0 : static_cast<std::size_t>(allSlot - m_categoryFilterSlots.begin());
  }
  static const ShellConfig::LauncherConfig kDefaultLauncher{};
  const auto& launcher = m_config != nullptr ? m_config->config().shell.launcher : kDefaultLauncher;
  const bool trackUsage = m_config == nullptr || launcher.trackUsage;
  m_searchBroker.setOverviewPrefix(m_config != nullptr ? launcher.providerPrefix : "/");
  auto outcome = m_searchBroker.search({
      .text = text,
      .scopedProviderId = m_scopedProviderId,
      .providerViewId = filesScope() ? std::string("Files")
          : !modeProviderId().empty()
          ? std::string(modeProviderId())
          : (m_scopedProviderId.empty() ? std::string(m_view.providerViewId()) : std::string()),
      .applicationsOnly = (m_browserMode && modeProviderId().empty() && (text.empty() || appsView()))
          || (usesStartLayout() && text.empty()),
      .trackUsage = trackUsage,
      .sortByUsage = trackUsage && m_config != nullptr && launcher.sortByUsage,
  });
  if (outcome.providerViewMissing) {
    leaveProviderView();
  }
  m_allResults = std::move(outcome.results);
  m_resultProviderId = std::move(outcome.resultProviderId);
  std::vector<LauncherCategory> newCategories = std::move(outcome.categories);
  bool hasRecentlyUsed = outcome.hasRecentlyUsed;
  const bool anyProviderLoading = outcome.loading;
  if (outcome.providerOverview) {
    m_allResults = providerOverviewResults(text);
    m_view.set(launcher_view::ProviderOverview{});
  }

  if (m_browserMode || usesStartLayout()) {
    const auto applications =
        std::ranges::find(m_providers, kApplicationsProviderId, [](const auto& provider) { return provider->id(); });
    if (applications != m_providers.end()) {
      newCategories = (*applications)->categories();
      hasRecentlyUsed = trackUsage && m_usageTracker.getRecentlyUsedCount((*applications)->id()) > 0;
    }
  }

  const int iconTargetSize = static_cast<int>(
      std::round(launcherIconSize(launcherListStyleFrom(m_browserMode, usesStartLayout(), m_config, contentScale(), panelCardOpacity())))
  );
  for (auto& result : m_allResults) {
    if (result.iconPath.empty() && !result.iconName.empty()) {
      const std::string& resolved = m_iconResolver.resolve(result.iconName, iconTargetSize);
      if (!resolved.empty()) {
        result.iconPath = resolved;
      } else if (result.iconName != "application-x-executable") {
        const std::string& fallback = m_iconResolver.resolve("application-x-executable", iconTargetSize);
        if (!fallback.empty()) {
          result.iconPath = fallback;
        }
      }
      result.iconName.clear();
    }
  }

  updatePinnedApplicationState();
  const bool hasPinnedApplications = m_config != nullptr
      && !shell::dock::pinned_apps::resolveEntries(m_config->config().shell.launcher.pinned).empty();

  bool categoriesChanged =
      (m_browserMode && m_categoryFilterSlots.empty()) || newCategories.size() != m_currentCategories.size();
  if (!categoriesChanged) {
    for (std::size_t i = 0; i < newCategories.size(); ++i) {
      if (newCategories[i].label != m_currentCategories[i].label) {
        categoriesChanged = true;
        break;
      }
    }
  }

  if (hasRecentlyUsed != m_hasRecentlyUsed) {
    m_hasRecentlyUsed = hasRecentlyUsed;
    categoriesChanged = true;
  }
  if (m_browserMode && hasPinnedApplications != m_hasPinnedApplications) {
    m_hasPinnedApplications = hasPinnedApplications;
    categoriesChanged = true;
  }

  if (categoriesChanged) {
    updateCategoryFilterModel(newCategories);
  }

  if (m_applyDefaultViewPending) {
    applyDefaultView();
  }

  m_anyProviderLoading = anyProviderLoading;

  if (usesStartLayout() && text.empty()) {
    rebuildStartHome();
  }
  applyActiveCategory();
}

void LauncherPanel::refreshResults() {
  uiAssertNotRendering("LauncherPanel::refreshResults");
  if (m_ui.grid == nullptr || m_ui.emptyLabel == nullptr) {
    return;
  }

  if (m_browserMode && modeProviderId().empty() && !m_query.empty()) {
    // Rulebook 9.14 / docs/search.md §1: the web search row closes every query, so the sheet is never empty, also
    // while a slow provider answers.
    std::erase_if(m_results, [](const LauncherResult& result) { return result.providerId == "Web"; });
    const auto web = std::ranges::find(m_providers, "Web", [](const auto& provider) { return provider->id(); });
    if (web != m_providers.end()) {
      for (auto& result : (*web)->query(m_query)) {
        result.providerId = (*web)->id();
        result.presentation = "action";
        m_results.push_back(std::move(result));
      }
    }
  }
  syncLauncherViewLayout(nullptr);
  rebuildLauncherSections();
  m_ui.grid->notifyDataChanged();
  if (m_results.empty()) {
    m_ui.grid->setSelectedIndex(std::nullopt);
    m_ui.grid->scrollView().setScrollOffset(0.0F);
    if (m_ui.launcherSections != nullptr) {
      m_ui.launcherSections->scrollView().setScrollOffset(0.0F);
    }
  } else {
    selectResult(std::min(m_selectedIndex, m_results.size() - 1), false);
  }
  bindDetailResult();
  applyEmptyState();
  animateResultsTransition();
}

void LauncherPanel::selectResult(std::size_t index, bool scrollToSelection) {
  if (index >= m_results.size()) {
    return;
  }
  m_selectedIndex = index;
  if (shouldUseLauncherSections() && m_launcherSectionsAdapter != nullptr && m_ui.launcherSections != nullptr) {
    m_ui.grid->setSelectedIndex(std::nullopt);
    m_launcherSectionsAdapter->setSelectedResultIndex(index);
    m_ui.launcherSections->notifyDataChanged();
    if (scrollToSelection) {
      if (const auto row = m_launcherSectionsAdapter->rowForResult(index)) {
        m_ui.launcherSections->scrollToIndex(*row);
      }
    }
    return;
  }
  if (m_ui.grid != nullptr) {
    m_ui.grid->setSelectedIndex(index);
  }
}

void LauncherPanel::applyEmptyState() {
  if (m_ui.grid == nullptr || m_ui.emptyLabel == nullptr) {
    return;
  }
  const bool empty = m_results.empty();
  const bool detail = !empty && shouldUseDetailPresentation();
  const bool sections = !empty && !detail && shouldUseLauncherSections();
  m_ui.grid->setVisible(!empty && !detail && !sections);
  m_ui.grid->setParticipatesInLayout(!empty && !detail && !sections);
  if (m_ui.launcherSections != nullptr) {
    m_ui.launcherSections->setVisible(sections);
    m_ui.launcherSections->setParticipatesInLayout(sections);
  }
  if (m_ui.detailScroll != nullptr) {
    m_ui.detailScroll->setVisible(detail);
    m_ui.detailScroll->setParticipatesInLayout(detail);
  }
  m_ui.emptyState->setVisible(empty);
  m_ui.emptyState->setParticipatesInLayout(empty);
  syncEmojiStrip();
  syncPackStrip();
  if (m_browserMode && m_ui.body != nullptr && m_ui.resultsPiece != nullptr && m_ui.pillFooter != nullptr) {
    const bool expanded = pillExpanded();
    m_ui.body->setVisible(expanded);
    m_ui.body->setParticipatesInLayout(expanded);
    m_ui.resultsPiece->setVisible(expanded);
    m_ui.resultsPiece->setParticipatesInLayout(expanded);
    syncModeDrops();
    const bool footer = expanded && !previewSplit();
    m_ui.pillFooter->setVisible(footer);
    m_ui.pillFooter->setParticipatesInLayout(footer);
    m_ui.pillCount->setText(
        filesScope() ? i18n::trp("launcher.files.count", static_cast<long>(m_results.size()))
                     : i18n::trp("launcher.pill.result-count",
                                 static_cast<long>(std::ranges::count_if(m_results, [](const LauncherResult& r) {
                                   return r.id != FilesProvider::kShowAllId;
                                 })))
    );
    m_ui.pillBackHint->setVisible(filesScope());
    m_ui.pillBackHint->setParticipatesInLayout(filesScope());
    m_ui.pillKindHint->setVisible(filesScope());
    m_ui.pillKindHint->setParticipatesInLayout(filesScope());
    syncKindTabs();
    if (m_ui.filesToken != nullptr) {
      if (auto* area = dynamic_cast<InputArea*>(m_ui.filesToken->children().back().get())) {
        area->setFrameSize(m_ui.filesToken->width(), m_ui.filesToken->height());
      }
    }
    const bool pasteMode = pasteModeActive();
    const bool toggle = m_selectedIndex < m_results.size() && m_results[m_selectedIndex].presentation == "quick-toggle";
    m_ui.pillOpenHint->setText(i18n::tr(toggle ? "launcher.pill.toggle" : pasteMode ? "launcher.pill.paste" : "launcher.pill.open"));
  }
  if (empty) {
    std::string glyph;
    std::string hint;
    const auto mode = modeProviderId();
    std::string title = i18n::tr(m_query.empty() ? "launcher.empty.type-to-search" : "launcher.empty.no-results");
    if (m_anyProviderLoading) {
      title = i18n::tr("launcher.empty.loading");
    } else if (mode == "Clipboard" && m_query.empty()) {
      glyph = "clipboard";
      title = i18n::tr("launcher.empty.clipboard");
      hint = i18n::tr("launcher.empty.clipboard-hint");
    } else if (mode == "Emoji" && m_query.empty()) {
      glyph = "mood-smile";
      title = i18n::tr("launcher.empty.emoji");
    } else if (mode == "Gifs") {
      const auto it = std::ranges::find(m_providers, "Gifs", [](const auto& p) { return p->id(); });
      const auto* gifs = it == m_providers.end() ? nullptr : dynamic_cast<const KlipyProvider*>(it->get());
      if (gifs != nullptr && !gifs->failure().empty()) {
        glyph = "gif";
        title = i18n::tr("launcher.empty.gifs");
        hint = gifs->failure();
      }
    }
    m_ui.emptyLabel->setText(title);
    m_ui.emptyGlyph->setGlyph(glyph);
    m_ui.emptyGlyph->setVisible(!glyph.empty());
    m_ui.emptyGlyph->setParticipatesInLayout(!glyph.empty());
    m_ui.emptyHint->setText(hint);
    m_ui.emptyHint->setVisible(!hint.empty());
    m_ui.emptyHint->setParticipatesInLayout(!hint.empty());
  }
  if (usesStartLayout()) {
    syncStartSheet();
  }
}
