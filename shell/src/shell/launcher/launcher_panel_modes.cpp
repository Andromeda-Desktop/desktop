#include "shell/launcher/launcher_panel.h"

#include "shell/launcher/launcher_adapters.h"
#include "shell/launcher/launcher_panel_detail.h"
#include "tokens/launcher.h"

#include <gio/gio.h>

bool LauncherPanel::pasteModeActive() const noexcept {
  return std::ranges::find(kModeProviders, modeProviderId()) != kModeProviders.end();
}

void LauncherPanel::syncModeTabs() {
  if (m_ui.modeTabs == nullptr) {
    return;
  }
  const float scale = contentScale();
  if (m_ui.modeTabItems.empty()) {
    for (const std::string_view id : kModeProviders) {
      const auto provider = std::ranges::find(m_providers, id, [](const auto& p) { return p->id(); });
      if (provider == m_providers.end()) {
        continue;
      }
      auto tab = ui::row({
          .align = FlexAlign::Center,
          .paddingH = Tokens::spaceP12 * scale,
          .radius = Tokens::sizeControlS * 0.5F * scale,
          .minHeight = Tokens::sizeControlS * scale,
      });
      tab->addChild(ui::label({
          .text = (*provider)->displayName(),
          .fontSize = Style::fontSizeBody * scale,
          .color = colorSpecFromRole(ColorRole::Label2),
      }));
      auto area = std::make_unique<InputArea>();
      area->setParticipatesInLayout(false);
      area->setCursorShape(CursorShape::Pointer);
      area->setOnClick([this, modeId = std::string(id)](const InputArea::PointerData&) { setMode(modeId); });
      Flex* tabPtr = tab.get();
      tab->addChild(std::move(area));
      m_ui.modeTabs->addChild(std::move(tab));
      m_ui.modeTabItems.emplace_back(std::string(id), tabPtr);
    }
  }
  const bool show = m_browserMode && pasteModeActive();
  m_ui.modeTabs->setVisible(show);
  m_ui.modeTabs->setParticipatesInLayout(show);
  for (auto& [id, tab] : m_ui.modeTabItems) {
    const bool on = id == modeProviderId();
    tab->setFill(on ? colorSpecFromRole(ColorRole::Lens) : clearColorSpec());
    if (auto* label = dynamic_cast<Label*>(tab->children().front().get())) {
      label->setColor(colorSpecFromRole(on ? ColorRole::Label1 : ColorRole::Label2));
    }
    if (auto* area = dynamic_cast<InputArea*>(tab->children().back().get())) {
      area->setFrameSize(tab->width(), tab->height());
    }
  }
}

void LauncherPanel::syncEmojiStrip() {
  if (m_ui.emojiStrip == nullptr) {
    return;
  }
  const bool show = m_browserMode && modeProviderId() == "Emoji" && m_query.empty();
  m_ui.emojiStrip->setVisible(show);
  m_ui.emojiStrip->setParticipatesInLayout(show);
  if (!show || !m_ui.emojiStrip->children().empty()) {
    return;
  }
  const auto emoji = std::ranges::find(m_providers, "Emoji", [](const auto& p) { return p->id(); });
  if (emoji == m_providers.end()) {
    return;
  }
  const float scale = contentScale();
  std::vector<LauncherCategory> groups{{i18n::tr("launcher.pill.recent"), "clock"}};
  std::ranges::copy((*emoji)->categories(), std::back_inserter(groups));
  for (const LauncherCategory& group : groups) {
    m_ui.emojiStrip->addChild(ui::button({
        .glyph = group.glyphName,
        .glyphSize = Tokens::sizeSymbol * scale,
        .controlHeight = Tokens::sizeControlS * scale,
        .variant = ButtonVariant::Ghost,
        .tooltip = group.label,
        .minWidth = Tokens::sizeControlS * scale,
        .onClick =
            [this, label = group.label] {
              if (m_launcherSectionsAdapter == nullptr || m_ui.launcherSections == nullptr) {
                return;
              }
              if (const auto row = m_launcherSectionsAdapter->rowForHeader(label)) {
                m_ui.launcherSections->scrollToIndex(*row);
              }
            },
    }));
  }
}

namespace {
  // Mode drop order: Apps, Files, Clipboard, Emoji.
  constexpr std::array<std::string_view, 2> kDropModes{"Clipboard", "Emoji"};
} // namespace

bool LauncherPanel::modeDropOn(std::size_t index) const {
  switch (index) {
  case 0:
    return appsView();
  case 1:
    return filesScope();
  default:
    return modeProviderId() == kDropModes[index - 2];
  }
}

void LauncherPanel::syncModeDrops() {
  // Only while the field is empty and nothing else uses the line's end.
  const bool shown = m_query.empty() && !m_actions.open && m_view.quicklink().empty();
  if (m_ui.modeRow != nullptr) {
    m_ui.modeRow->setVisible(shown);
    m_ui.modeRow->setParticipatesInLayout(shown);
  }
  for (std::size_t i = 0; i < m_ui.modeDrops.size(); ++i) {
    auto& drop = m_ui.modeDrops[i];
    if (drop.node == nullptr) {
      continue;
    }
    const bool available = i < 2 || std::ranges::any_of(m_providers, [&](const auto& p) { return p->id() == kDropModes[i - 2]; });
    drop.node->setVisible(available);
    drop.node->setParticipatesInLayout(available);
    const bool on = modeDropOn(i);
    drop.node->setFill(on ? colorSpecFromRole(ColorRole::Fill2) : clearColorSpec());
    drop.glyph->setColor(colorSpecFromRole(on ? ColorRole::AccentText : ColorRole::Label2));
  }
  if (m_ui.input != nullptr && m_scopedPlaceholder.empty() && !m_actions.open) {
    constexpr std::array<std::string_view, 4> kModePlaceholders{
        "launcher.mode-placeholder.apps", "launcher.mode-placeholder.files", "launcher.mode-placeholder.clipboard",
        "launcher.mode-placeholder.emoji"
    };
    std::string_view key = "launcher.search-placeholder";
    for (std::size_t i = 0; i < m_ui.modeDrops.size() && i < kModePlaceholders.size(); ++i) {
      if (modeDropOn(i)) {
        key = kModePlaceholders[i];
      }
    }
    m_ui.input->setPlaceholder(i18n::tr(key));
  }
}

void LauncherPanel::toggleModeDrop(std::size_t index) {
  const bool on = modeDropOn(index);
  if (filesScope()) {
    setFilesScope(false);
  }
  if (index == 1 && !on) {
    setFilesScope(true);
    return;
  }
  if (on) {
    m_view.set(launcher_view::Default{});
  } else if (index == 0) {
    m_view.set(launcher_view::Apps{});
    m_applyDefaultViewPending = true;
  } else if (index > 1) {
    m_view.set(launcher_view::Media{.providerId = std::string(kDropModes[index - 2])});
  }
  m_selectedIndex = 0;
  syncModeTabs();
  if (m_ui.input != nullptr && !m_ui.input->value().empty()) {
    m_ui.input->setValue("");
  }
  onInputChanged("");
}

void LauncherPanel::setMode(std::string_view providerId) {
  m_view.set(launcher_view::Media{.providerId = std::string(providerId)});
  m_selectedIndex = 0;
  syncModeTabs();
  if (m_ui.input != nullptr && !m_ui.input->value().empty()) {
    m_ui.input->setValue("");
  }
  onInputChanged("");
}

void LauncherPanel::leaveProviderView() {
  if (m_view.is<launcher_view::Browser<BrowserViewState>>()) {
    m_view.set(launcher_view::Default{});
  }
}

void LauncherPanel::setFilesScope(bool on) {
  if (on) {
    m_view.set(launcher_view::Files{});
  } else if (filesScope()) {
    m_view.set(launcher_view::Default{});
  }
  m_selectedIndex = 0;
  if (!on) {
    m_kindIndex = 0;
    if (auto* files = filesProvider()) {
      files->setScopeKind({});
    }
    if (m_ui.filesTokenLabel != nullptr) {
      m_ui.filesTokenLabel->setText(i18n::tr("launcher.files.title"));
    }
  }
  syncKindTabs();
  syncFieldToken();
  if (m_ui.launcherSections != nullptr) {
    m_ui.launcherSections->scrollView().setScrollOffset(0.0F);
  }
  queueResultsTransition(on ? ResultsTransition::NavigationForward : ResultsTransition::NavigationBackward);
  onInputChanged(m_query);
}

void LauncherPanel::setFilesKind(std::size_t index) {
  m_kindIndex = index % kFileKinds.size();
  const auto& [word, key] = kFileKinds[m_kindIndex];
  if (auto* files = filesProvider()) {
    files->setScopeKind(std::string(word));
  }
  if (m_ui.filesTokenLabel != nullptr) {
    m_ui.filesTokenLabel->setText(
        word.empty() ? i18n::tr("launcher.files.title")
                     : i18n::tr("launcher.files.title") + " · " + i18n::tr(std::format("launcher.files.kinds.{}", key))
    );
  }
  m_selectedIndex = 0;
  syncKindTabs();
  onInputChanged(m_query);
}

void LauncherPanel::syncKindTabs() {
  if (m_ui.kindTabs == nullptr) {
    return;
  }
  const float scale = contentScale();
  if (m_ui.kindTabItems.empty()) {
    for (std::size_t i = 0; i < kFileKinds.size(); ++i) {
      auto tab = ui::row({
          .align = FlexAlign::Center,
          .paddingH = Tokens::spaceP12 * scale,
          .radius = Tokens::sizeControlS * 0.5F * scale,
          .minHeight = Tokens::sizeControlS * scale,
      });
      tab->addChild(ui::label({
          .text = i18n::tr(std::format("launcher.files.kinds.{}", kFileKinds[i].second)),
          .fontSize = Style::fontSizeBody * scale,
          .color = colorSpecFromRole(ColorRole::Label2),
      }));
      auto area = std::make_unique<InputArea>();
      area->setParticipatesInLayout(false);
      area->setCursorShape(CursorShape::Pointer);
      area->setOnClick([this, i](const InputArea::PointerData&) { setFilesKind(i); });
      Flex* tabPtr = tab.get();
      tab->addChild(std::move(area));
      m_ui.kindTabs->addChild(std::move(tab));
      m_ui.kindTabItems.push_back(tabPtr);
    }
  }
  const bool show = m_browserMode && filesScope();
  m_ui.kindTabs->setVisible(show);
  m_ui.kindTabs->setParticipatesInLayout(show);
  for (std::size_t i = 0; i < m_ui.kindTabItems.size(); ++i) {
    Flex* tab = m_ui.kindTabItems[i];
    const bool on = i == m_kindIndex;
    tab->setFill(on ? colorSpecFromRole(ColorRole::Lens) : clearColorSpec());
    if (auto* label = dynamic_cast<Label*>(tab->children().front().get())) {
      label->setColor(colorSpecFromRole(on ? ColorRole::Label1 : ColorRole::Label2));
    }
    if (auto* area = dynamic_cast<InputArea*>(tab->children().back().get())) {
      area->setFrameSize(tab->width(), tab->height());
    }
  }
}

void LauncherPanel::cycleMode(int direction) {
  if (m_ui.modeTabItems.empty() || modeProviderId().empty()) {
    return;
  }
  const auto it = std::ranges::find(m_ui.modeTabItems, modeProviderId(), &std::pair<std::string, Flex*>::first);
  const auto count = static_cast<int>(m_ui.modeTabItems.size());
  const int index = it == m_ui.modeTabItems.end() ? 0 : static_cast<int>(it - m_ui.modeTabItems.begin());
  setMode(m_ui.modeTabItems[static_cast<std::size_t>((index + direction + count) % count)].first);
}

std::unique_ptr<Flex> LauncherPanel::createModeRow() {
  const float scale = contentScale();
  const float side = Tokens::componentLauncherModeButton * scale;
  auto row = ui::row({.out = &m_ui.modeRow, .align = FlexAlign::Center, .gap = Tokens::spaceP4 * scale});
  const auto button = [&](std::string glyph, const char* tip, Glyph** out, std::function<void()> run) {
    auto node = ui::row({
        .align = FlexAlign::Center,
        .justify = FlexJustify::Center,
        .radius = Style::scaledRadius(Tokens::radiusR8, scale),
        .minHeight = side,
    });
    node->setMinWidth(side);
    node->setMaxWidth(side);
    node->addChild(ui::glyph({
        .out = out,
        .glyph = std::move(glyph),
        .glyphSize = Tokens::sizeSymbolL * scale,
        .color = colorSpecFromRole(ColorRole::Label2),
    }));
    auto area = std::make_unique<InputArea>();
    area->setParticipatesInLayout(false);
    area->setCursorShape(CursorShape::Pointer);
    area->setSize(side, side);
    area->setTooltip(i18n::tr(tip));
    area->setOnClick([run = std::move(run)](const InputArea::PointerData&) { run(); });
    node->addChild(std::move(area));
    return node;
  };
  constexpr std::array<const char*, 4> kGlyphs{"layout-grid", "folder", "clipboard", "mood-smile"};
  constexpr std::array<const char*, 4> kTips{
      "launcher.mode.apps", "launcher.mode.files", "launcher.mode.clipboard", "launcher.mode.emoji"
  };
  for (std::size_t i = 0; i < m_ui.modeDrops.size(); ++i) {
    auto node = button(kGlyphs[i], kTips[i], &m_ui.modeDrops[i].glyph, [this, i] { toggleModeDrop(i); });
    m_ui.modeDrops[i].node = node.get();
    row->addChild(std::move(node));
  }
  // Power: Lock, Log Out, Sleep, Restart, Shut Down, one click from the launcher as in a Start menu.
  row->addChild(button("power", "launcher.mode.power", nullptr, [this] { setMode(kSessionProviderId); }));
  return row;
}

std::unique_ptr<Flex> LauncherPanel::createPreviewPane() {
  const float scale = contentScale();
  // A new preview image holds no picture yet: the next selection decodes again.
  m_previewShotId.clear();
  auto pane = ui::column({
      .out = &m_ui.previewPane,
      .align = FlexAlign::Center,
      .paddingV = Tokens::spaceP8 * scale,
      .visible = false,
      .participatesInLayout = false,
  });
  const float media = Tokens::componentLauncherPreviewMedia * scale;
  auto shotArea = std::make_unique<InputArea>();
  m_ui.previewShotArea = shotArea.get();
  shotArea->setCursorShape(CursorShape::Pointer);
  shotArea->setVisible(false);
  shotArea->setParticipatesInLayout(false);
  shotArea->setOnClick([this](const InputArea::PointerData&) { openPreviewed(); });
  shotArea->addChild(ui::image({
      .out = &m_ui.previewShot,
      .width = Tokens::componentLauncherPreviewPane * scale,
      .height = media,
      .configure = [scale](Image& image) {
        image.setFit(ImageFit::Contain);
        image.setRadius(Style::scaledRadius(Tokens::radiusR8, scale));
      },
  }));
  const float badge = Tokens::sizeControlL * scale;
  auto badgeNode = ui::row({
      .out = &m_ui.previewBadge,
      .align = FlexAlign::Center,
      .justify = FlexJustify::Center,
      .fill = fixedColorSpec(rgba(0.0F, 0.0F, 0.0F, 0.55F)),
      .radius = badge / 2.0F,
      .minHeight = badge,
  });
  badgeNode->setMinWidth(badge);
  badgeNode->addChild(ui::glyph({
      .out = &m_ui.previewBadgeGlyph,
      .glyphSize = Tokens::sizeSymbolL * scale,
      .color = fixedColorSpec(rgba(1.0F, 1.0F, 1.0F, 1.0F)),
  }));
  badgeNode->setFrameSize(badge, badge);
  shotArea->addChild(std::move(badgeNode));
  // The clipboard's pane stretches its rows; the picture keeps its own width, in the middle.
  auto shotRow = ui::row({.justify = FlexJustify::Center});
  shotRow->addChild(std::move(shotArea));
  pane->addChild(std::move(shotRow));
  const float icon = Tokens::componentLauncherIcon * scale;
  pane->addChild(ui::image({.out = &m_ui.previewImage, .width = icon, .height = icon, .visible = false}));
  pane->addChild(ui::glyph({
      .out = &m_ui.previewGlyph,
      .glyphSize = icon * 0.75F,
      .color = colorSpecFromRole(ColorRole::Label2),
      .visible = false,
  }));
  // Clipboard text: monospace in a fill_1 box, down to the end of the pane.
  pane->addChild(ui::column(
      {
          .out = &m_ui.previewBodyBox,
          .align = FlexAlign::Start,
          .padding = Tokens::spaceP12 * scale,
          .fill = colorSpecFromRole(ColorRole::Fill1),
          .radius = Style::scaledRadius(Tokens::radiusR12, scale),
          .minHeight = media,
          .fillWidth = true,
          .visible = false,
          .participatesInLayout = false,
      },
      ui::label({
          .out = &m_ui.previewBody,
          .fontSize = Style::fontSizeCaption * scale,
          .fontFamily = std::string("monospace"),
          .color = colorSpecFromRole(ColorRole::Label1),
          .maxLines = 8,
          .ellipsize = TextEllipsize::End,
      })
  ));
  auto text = ui::column({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * scale, .fillWidth = true});
  text->setPadding(Tokens::spaceP16 * scale, 0.0F, 0.0F, 0.0F);
  text->addChild(ui::label({
      .out = &m_ui.previewTitle,
      .fontSize = Tokens::typeBody.size * scale,
      .fontWeight = FontWeight::SemiBold,
      .color = colorSpecFromRole(ColorRole::Label1),
      .maxLines = 2,
      .textAlign = TextAlign::Center,
      .ellipsize = TextEllipsize::End,
  }));
  for (Label** line : {&m_ui.previewKind, &m_ui.previewAge}) {
    text->addChild(ui::label({
        .out = line,
        .fontSize = Style::fontSizeCaption * scale,
        .color = colorSpecFromRole(ColorRole::Label2),
        .maxLines = 1,
        .ellipsize = TextEllipsize::End,
    }));
  }
  auto line = ui::column(
      {.out = &m_ui.previewTextBox, .align = FlexAlign::Center, .fillWidth = true, .visible = false, .participatesInLayout = false},
      ui::label({
          .out = &m_ui.previewText,
          .fontSize = Style::fontSizeCaption * scale,
          .color = colorSpecFromRole(ColorRole::Label1),
          .maxLines = kPreviewTextLines,
          .textAlign = TextAlign::Center,
          .ellipsize = TextEllipsize::End,
      })
  );
  line->setPadding(Tokens::spaceP8 * scale, 0.0F, 0.0F, 0.0F);
  text->addChild(std::move(line));
  pane->addChild(std::move(text));
  auto open = ui::row({.justify = FlexJustify::Center});
  open->setPadding(Tokens::spaceP12 * scale, 0.0F, 0.0F, 0.0F);
  open->addChild(ui::button({
      .out = &m_ui.previewOpen,
      .text = i18n::tr("launcher.clipboard.open"),
      .glyph = "external-link",
      .fontSize = Style::fontSizeCaption * scale,
      .glyphSize = Tokens::sizeSymbolInline * scale,
      .controlHeight = Tokens::sizeControlS * scale,
      .variant = ButtonVariant::Tonal,
      .paddingH = Tokens::spaceP12 * scale,
      .gap = Tokens::spaceP4 * scale,
      .radius = Style::scaledRadius(Tokens::radiusR12, scale),
      .onClick = [this] { openPreviewed(); },
  }));
  pane->addChild(std::move(open));
  return pane;
}

void LauncherPanel::setThumbnails(ThumbnailService& thumbnails) {
  m_thumbnails = &thumbnails;
  m_thumbnailUploads = thumbnails.subscribePendingUpload([this] {
    if (m_ui.previewPane != nullptr && !m_previewThumb.empty()) {
      PanelManager::instance().requestLayout();
    }
  });
}

void LauncherPanel::openPreviewed() {
  if (m_selectedIndex >= m_results.size()) {
    return;
  }
  // Open pastes a clipboard entry, so its viewer has an action of its own.
  const std::string& kind = m_results[m_selectedIndex].presentation;
  (void)runAction(
      m_selectedIndex,
      kind == "clipboard-image" ? "open-image" : kind == "clipboard-files" ? "open-file" : launcher_actions::kOpen
  );
}

void LauncherPanel::releasePreviewThumb() {
  if (m_thumbnails != nullptr && !m_previewThumb.empty()) {
    m_thumbnails->release(m_previewThumb, m_previewThumbPx);
  }
  std::string{}.swap(m_previewThumb);
}

void LauncherPanel::bindPreview(Renderer& renderer) {
  if (m_ui.previewPane == nullptr || !m_ui.previewPane->visible()) {
    return;
  }
  const LauncherResult& result = m_results[m_selectedIndex];
  const float scale = contentScale();
  const auto show = [](Node* node, bool visible) {
    node->setVisible(visible);
    node->setParticipatesInLayout(visible);
  };
  const bool clip = result.presentation.starts_with("clipboard");
  const bool file = result.providerId == "Files" && result.presentation.starts_with("file");
  const bool snippet = result.presentation == "snippet";
  LauncherClipboardRole* clipboard = nullptr;
  if (clip) {
    const auto provider = std::ranges::find(m_providers, "Clipboard", [](const auto& p) { return p->id(); });
    clipboard = provider == m_providers.end() ? nullptr : dynamic_cast<LauncherClipboardRole*>(provider->get());
  }

  bool shot = result.presentation == "clipboard-image";
  const bool copiedFiles = result.presentation == "clipboard-files";
  const std::string path = file ? result.id : copiedFiles && clipboard != nullptr ? clipboard->onlyFile(result) : std::string();
  TextureHandle picture;
  if (!path.empty() && m_thumbnails != nullptr) {
    const int px = static_cast<int>(std::round(m_ui.previewPane->minWidth()));
    if (m_previewThumb != path || m_previewThumbPx != px) {
      releasePreviewThumb();
      m_previewThumb = path;
      m_previewThumbPx = px;
      (void)m_thumbnails->acquire(m_previewThumb, px, ThumbnailService::Priority::Now);
    }
    (void)m_thumbnails->uploadPending(renderer.textureManager());
    picture = m_thumbnails->peek(m_previewThumb, px);
    shot = picture.id != 0;
    if (shot) {
      m_previewShotId.clear();
      m_ui.previewShot->setExternalTexture(renderer, picture);
    }
  } else {
    releasePreviewThumb();
  }
  // A clipboard image comes from the row's data URI (decrypted and encoded on the SharedWorker) and decodes in the
  // async texture cache; an image without one yet asks for it and shows when the results refresh.
  if (shot && !copiedFiles && clipboard != nullptr && m_previewShotId != result.id + result.iconPath) {
    m_previewShotId = result.id + result.iconPath;
    if (result.iconPath.empty()) {
      m_ui.previewShot->clear(renderer);
      clipboard->requestThumbnail(result);
    } else {
      m_ui.previewShot->load(
          renderer, result.iconPath,
          {.targetSize = static_cast<int>(std::round(Tokens::componentLauncherPreviewClip * scale))}
      );
    }
  }
  // A file's picture takes its own shape inside the box, so its rounded corners sit on the picture.
  const float boxWidth = m_ui.previewPane->minWidth();
  const float boxHeight = Tokens::componentLauncherPreviewMedia * scale;
  const float fit = picture.width > 0 && picture.height > 0
      ? std::min(boxWidth / static_cast<float>(picture.width), boxHeight / static_cast<float>(picture.height))
      : 0.0F;
  m_ui.previewShot->setSize(
      fit > 0.0F ? std::round(static_cast<float>(picture.width) * fit) : boxWidth,
      fit > 0.0F ? std::round(static_cast<float>(picture.height) * fit) : boxHeight
  );
  m_ui.previewShotArea->setSize(m_ui.previewShot->width(), m_ui.previewShot->height());
  show(m_ui.previewShotArea, shot);
  gchar* type = g_content_type_guess(path.c_str(), nullptr, 0, nullptr);
  const bool video = !path.empty() && type != nullptr && std::string_view(type).starts_with("video/");
  g_free(type);
  const std::string open = i18n::tr(video ? "launcher.clipboard.play" : "launcher.clipboard.open");
  m_ui.previewShotArea->setTooltip(open);
  m_ui.previewBadgeGlyph->setGlyph(video ? "media-play" : "maximize");
  m_ui.previewBadge->setPosition(
      std::round((m_ui.previewShot->width() - m_ui.previewBadge->width()) / 2.0F),
      std::round((m_ui.previewShot->height() - m_ui.previewBadge->height()) / 2.0F)
  );
  m_ui.previewOpen->setText(open);
  m_ui.previewOpen->setGlyph(video ? "player-play" : "external-link");
  show(m_ui.previewOpen, result.presentation == "clipboard-image" || (copiedFiles && !path.empty()));
  // Several copied files, or one without a picture, list their paths.
  const bool body = snippet || result.presentation == "clipboard-text" || (copiedFiles && !shot);

  bool icon = false;
  if (!shot && !body && !result.iconPath.empty()) {
    if (result.iconPath != m_previewIconPath) {
      m_ui.previewImage->clear(renderer);
      m_previewIconPath = result.iconPath;
    }
    icon = m_ui.previewImage->load(
               renderer, result.iconPath,
               {.targetSize = static_cast<int>(std::round(Tokens::componentLauncherIcon * scale)), .mipmap = true}
           ) == ImageLoad::Ready;
  }
  show(m_ui.previewImage, icon);
  m_ui.previewGlyph->setGlyph(result.glyphName.empty() ? "app-window" : result.glyphName);
  show(m_ui.previewGlyph, !icon && !shot && !body);

  show(m_ui.previewBodyBox, body);
  const float width = m_ui.previewPane->minWidth();
  if (body) {
    std::string text = snippet ? providerOf(result)->previewText(result)
        : clipboard == nullptr ? result.title
                               : clipboard->text(result);
    m_ui.previewBody->setText(std::move(text));
    m_ui.previewBody->setFontFamily(snippet ? std::string() : std::string("monospace")); // a snippet is prose
    m_ui.previewBody->setMaxWidth(width - 2.0F * Tokens::spaceP12 * scale);
  }
  show(m_ui.previewTitle, !body);
  m_ui.previewTitle->setText(singleLinePreview(result.title));
  m_ui.previewTitle->setMaxWidth(width);

  std::string kind = snippet ? std::string() : result.subtitle; // its first line, and the box shows them all
  std::string age;
  if (clip) {
    // "Text, 21 characters"; the source and time are in the row.
    if (result.presentation == "clipboard-files") {
      kind = i18n::tr("clipboard.preview.files-title");
    } else if (result.presentation == "clipboard-text") {
      const std::string text = clipboard == nullptr ? result.title : clipboard->text(result);
      kind = i18n::trp("launcher.clipboard.meta-text", std::ranges::count_if(text, [](char c) { return (c & 0xC0) != 0x80; }));
    } else {
      const std::size_t bytes = clipboard == nullptr ? 0 : clipboard->byteSize(result);
      kind = bytes > 0 ? formatByteSize(bytes) : i18n::tr("launcher.clipboard.image");
    }
  } else if (file) {
    // One stat on selection: the index answer carries no sizes, and the file may have changed since.
    kind.clear();
    std::error_code ec;
    if (const auto size = std::filesystem::file_size(result.id, ec); !ec) {
      kind = formatByteSize(size);
    }
    if (const auto written = std::filesystem::last_write_time(result.id, ec); !ec) {
      age = i18n::tr(
          "launcher.files.changed", "time",
          formatTimeAgo(std::chrono::clock_cast<std::chrono::system_clock>(written))
      );
    }
  }
  m_ui.previewKind->setText(singleLinePreview(kind));
  m_ui.previewKind->setMaxWidth(width);
  show(m_ui.previewKind, !kind.empty());
  m_ui.previewAge->setText(age);
  m_ui.previewAge->setMaxWidth(width);
  show(m_ui.previewAge, !age.empty());
  const auto provider = std::ranges::find(m_providers, std::string_view(result.providerId), [](const auto& p) { return p->id(); });
  // A snippet's text fills the box above.
  const std::string line = provider == m_providers.end() || snippet ? std::string() : (*provider)->previewText(result);
  m_ui.previewText->setText(line);
  m_ui.previewText->setMaxWidth(width);
  show(m_ui.previewTextBox, !line.empty());
  // The line takes the title's second one.
  m_ui.previewTitle->setMaxLines(line.empty() ? 2 : 1);
  m_previewTextShown = m_previewTextShown || !line.empty();
}

LauncherFilesRole* LauncherPanel::filesProvider() const {
  const auto provider = std::ranges::find(m_providers, "Files", [](const auto& p) { return p->id(); });
  return provider == m_providers.end() ? nullptr : dynamic_cast<LauncherFilesRole*>(provider->get());
}

bool LauncherPanel::shouldUseDetailPresentation() const {
  return m_results.size() == 1 && isDetailPresentation(m_results.front());
}

void LauncherPanel::bindDetailResult() {
  if (!shouldUseDetailPresentation()
      || m_ui.detailScroll == nullptr
      || m_ui.detailSubtitle == nullptr
      || m_ui.detailBody == nullptr) {
    return;
  }

  const LauncherResult& result = m_results.front();
  const bool hasSubtitle = !result.subtitle.empty();
  m_ui.detailSubtitle->setVisible(hasSubtitle);
  m_ui.detailSubtitle->setParticipatesInLayout(hasSubtitle);
  m_ui.detailSubtitle->setText(singleLinePreview(result.subtitle));
  m_ui.detailBody->setText(result.title.empty() ? result.id : result.title);
  m_ui.detailScroll->setScrollOffset(0.0F);
}
