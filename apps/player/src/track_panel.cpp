#include "track_panel.h"

#include "core/input/key_symbols.h"
#include "core/input/keybind_matcher.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "ui/builders.h"
#include "ui/style.h"

#include <algorithm>

float TrackPanel::pageHeight() {
  return 2.0F * Tokens::spaceP12 + 8.0F * Tokens::spaceP4
      + 7.0F * Tokens::sizeControlM + 3.0F * Tokens::sizeControlS;
}

TrackPanel::TrackPanel(float scale, int direction, const std::vector<ContextMenuControlEntry>& entries,
                       Caption style, bool boxSupported, Pick pick, Apply apply)
    : m_scale(scale), m_direction(direction), m_style(style), m_boxSupported(boxSupported), m_pick(std::move(pick)),
      m_apply(std::move(apply)) {
  setClipChildren(true);
  if (direction > 0) {
    buildAppearance();
    return;
  }
  const auto row = std::ranges::find(entries, kAppearance, &ContextMenuControlEntry::id);
  m_appearanceIndex = static_cast<std::size_t>(row - entries.begin());
  auto scroll = ui::scrollView({.out = &m_scroll, .contentScale = scale, .scrollbarVisible = true,
                                .viewportPaddingH = 0.0F, .viewportPaddingV = 0.0F, .radius = 0.0F});
  scroll->clearFill();
  scroll->clearBorder();
  scroll->setReserveScrollbarGutter(false);
  scroll->setScrollbarInsetV(Style::scaledMenuRadius(scale));
  auto menu = std::make_unique<ContextMenuControl>();
  m_menu = menu.get();
  menu->setContentScale(scale);
  menu->setMenuWidth(Tokens::componentMenuMaxWidth * scale);
  menu->setMaxVisible(entries.size());
  menu->setEntries(entries);
  if (direction < 0) {
    menu->setHighlightedIndex(m_appearanceIndex);
  }
  menu->setOnActivate([this](const auto& entry) { m_pick(entry.id); });
  scroll->content()->addChild(std::move(menu));
  addChild(std::move(scroll));
}

void TrackPanel::doLayout(Renderer& renderer) {
  Node* page = children().front().get();
  page->setSize(width(), height());
  page->layout(renderer);
  if (m_outline != nullptr && m_outline->visible()) {
    m_outline->arrange(renderer, {.x = m_text->x(), .y = m_text->y(), .width = m_text->width(), .height = m_text->height()});
  }
  if (m_direction != 0 && animationManager() != nullptr) {
    const float offset = Tokens::spaceP16 * m_scale * static_cast<float>(Style::rtl() ? -m_direction : m_direction);
    m_direction = 0;
    animationManager()->animateSpatial(0.0F, 1.0F, Style::spring(Tokens::springPage),
        [page, offset](float progress) { page->setTranslation((1.0F - progress) * offset, 0.0F); }, {}, this);
  }
}

bool TrackPanel::handlePopoverKey(const KeyboardEvent& event) {
  if (!event.pressed || event.preedit) {
    return false;
  }
  const auto key = [&](KeybindAction action) { return KeybindMatcher::matches(action, event.sym, event.modifiers); };
  if (m_menu == nullptr) {
    if (key(KeybindAction::Cancel)) {
      m_pick(kBack);
      return true;
    }
    return false;
  }
  if (key(KeybindAction::Validate) || (key(KeybindAction::Right) && m_menu->highlightedIndex() == m_appearanceIndex)) {
    return m_menu->activateHighlighted();
  }
  if (key(KeybindAction::Up) || key(KeybindAction::Down)) {
    (void)m_menu->moveHighlight(key(KeybindAction::Up) ? -1 : 1);
  } else if (KeySymbol::isHome(event.sym) || KeySymbol::isEnd(event.sym)) {
    const bool first = KeySymbol::isHome(event.sym);
    m_menu->setHighlightedIndex(ContextMenuControl::kNoHighlight);
    (void)m_menu->moveHighlight(first ? 1 : -1);
  } else {
    return false;
  }
  const auto index = m_menu->highlightedIndex();
  if (m_scroll->scrollable() && index != ContextMenuControl::kNoHighlight) {
    const float top = m_menu->rowTop(index);
    const float bottom = m_menu->rowBottom(index);
    const float offset = m_scroll->scrollOffset();
    if (top < offset) {
      m_scroll->setScrollOffset(top);
    } else if (bottom > offset + m_scroll->contentViewportHeight()) {
      m_scroll->setScrollOffset(bottom - m_scroll->contentViewportHeight());
    }
  }
  return true;
}

void TrackPanel::buildAppearance() {
  const float s = m_scale;
  const float row = Tokens::sizeControlM * s;
  const float inset = Tokens::spaceP12 * s;
  const float body = Tokens::typeBody.size * s;
  const float small = Tokens::typeFootnote.size * s;
  const auto label = [&](const char* key) {
    return ui::label({.text = i18n::tr(key), .fontSize = small, .color = colorSpecFromRole(ColorRole::Label2),
                      .height = Tokens::sizeControlS * s, .maxLines = 1});
  };
  auto page = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s, .padding = inset,
                          .fillWidth = true, .fillHeight = true});
  page->addChild(ui::row({.align = FlexAlign::Center, .justify = FlexJustify::SpaceBetween, .height = row},
      ui::button({.text = i18n::tr("player.transport.tracks"), .glyph = "chevron-left", .fontSize = small,
                  .controlHeight = row, .variant = ButtonVariant::Ghost, .paddingH = Tokens::spaceP4 * s,
                  .onClick = [this] { m_pick(kBack); }}),
      ui::label({.text = i18n::tr("player.appearance.title"), .fontSize = body, .fontWeight = FontWeight::SemiBold}),
      ui::button({.text = i18n::tr("player.appearance.reset"), .fontSize = small, .controlHeight = row,
                  .variant = ButtonVariant::Ghost, .paddingH = Tokens::spaceP4 * s, .onClick = [this] { edit({}); }})));
  auto preview = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center,
                          .fill = colorSpecFromRole(ColorRole::SolidRegular),
                          .radius = Style::scaledRadius(Tokens::radiusR16, s), .height = 2.0F * row},
      ui::row({.out = &m_sample, .paddingV = Tokens::spaceP4 * s, .paddingH = Tokens::spaceP8 * s},
          ui::label({.out = &m_text, .text = i18n::tr("player.appearance.sample"), .fontSize = body,
                     .color = colorSpecFromRole(ColorRole::Label1), .maxWidth = (Tokens::componentMenuMaxWidth - 4.0F * Tokens::spaceP12) * s,
                     .maxLines = 1, .ellipsize = TextEllipsize::End})));
  auto outline = ui::label({.out = &m_outline, .text = i18n::tr("player.appearance.sample"), .fontSize = body,
                            .color = colorSpecFromRole(ColorRole::Shadow), .maxLines = 1,
                            .ellipsize = TextEllipsize::End, .participatesInLayout = false});
  outline->setZIndex(-1);
  m_sample->addChild(std::move(outline));
  preview->setPaletteTone(PaletteTone::Dark);
  page->addChild(std::move(preview));
  const auto options = [&](Segmented** target, std::size_t value, std::vector<ui::SegmentedOption> items,
                           std::function<void(std::size_t)> change) {
    return ui::segmented({.out = target, .options = std::move(items), .selectedIndex = value, .fontSize = small,
                          .scale = s, .compact = true, .equalSegmentWidths = true, .height = row, .onChange = std::move(change)});
  };
  page->addChild(label("player.appearance.font"));
  page->addChild(options(&m_font, static_cast<std::size_t>(m_style.font),
      {{i18n::tr("player.appearance.auto")}, {i18n::tr("player.appearance.sans")},
       {i18n::tr("player.appearance.serif")}, {i18n::tr("player.appearance.mono")}},
      [this](std::size_t index) { auto next = m_style; next.font = static_cast<Caption::Font>(index); edit(next); }));
  const auto step = [&](const char* key, Stepper** target, int min, int max, int increment, int value,
                        std::function<void(int)> change) {
    return ui::row({.align = FlexAlign::Center, .justify = FlexJustify::SpaceBetween, .height = row},
        ui::label({.text = i18n::tr(key), .fontSize = body}),
        ui::stepper({.out = target, .minValue = min, .maxValue = max, .step = increment, .value = value,
                     .scale = s, .valueSuffix = "%", .onValueChanged = std::move(change)}));
  };
  page->addChild(step("player.appearance.size", &m_size, 70, 160, 10, m_style.size,
      [this](int size) { auto next = m_style; next.size = size; edit(next); }));
  page->addChild(label("player.appearance.edge"));
  std::vector<ui::SegmentedOption> edges{{i18n::tr("player.appearance.auto")}, {i18n::tr("player.appearance.plain")},
                                         {i18n::tr("player.appearance.outline")}};
  if (m_boxSupported) {
    edges.push_back({i18n::tr("player.appearance.box")});
  }
  page->addChild(options(&m_edge, static_cast<std::size_t>(m_style.edge), std::move(edges),
      [this](std::size_t index) { auto next = m_style; next.edge = static_cast<Caption::Edge>(index); edit(next); }));
  page->addChild(step("player.appearance.lift", &m_lift, Caption::kLowest, Caption::kHighest, 5, m_style.lift,
      [this](int lift) { auto next = m_style; next.lift = lift; edit(next); }));
  page->addChild(ui::label({.out = &m_hint, .text = i18n::tr("player.appearance.hint"), .fontSize = small,
                            .color = colorSpecFromRole(ColorRole::Label2), .height = Tokens::sizeControlS * s, .maxLines = 1}));
  addChild(std::move(page));
  sync();
}

void TrackPanel::edit(Caption next) {
  if (m_syncing) {
    return;
  }
  const bool ok = m_apply(next);
  if (ok) {
    m_style = next;
  }
  m_hint->setText(i18n::tr(ok ? "player.appearance.hint" : "player.appearance.failed"));
  sync();
}

void TrackPanel::sync() {
  m_syncing = true;
  m_font->setSelectedIndex(static_cast<std::size_t>(m_style.font));
  m_edge->setSelectedIndex(static_cast<std::size_t>(m_style.edge));
  m_size->setValue(m_style.size);
  m_lift->setValue(m_style.lift);
  m_syncing = false;
  for (Label* line : {m_text, m_outline}) {
    line->setFontFamily(m_style.family());
    line->setFontSize(Tokens::typeBody.size * m_scale * static_cast<float>(m_style.size) / 100.0F);
  }
  m_outline->setVisible(m_style.edge == Caption::Edge::Outline || m_style.edge == Caption::Edge::Default);
  m_outline->setStroke(m_style.edge == Caption::Edge::Outline ? 0.13F : 0.08F);
  if (m_style.edge == Caption::Edge::Background) {
    m_sample->setFill(colorSpecFromRole(ColorRole::Shadow));
  } else {
    m_sample->clearFill();
  }
  // The lift range spans the preview: lowest at the bottom edge, highest at the top.
  const float middle = static_cast<float>(Caption::kLowest + Caption::kHighest) / 2.0F;
  const float half = static_cast<float>(Caption::kHighest - Caption::kLowest) / 2.0F;
  m_sample->setTranslation(0.0F, Tokens::spaceP12 * m_scale * (middle - static_cast<float>(m_style.lift)) / half);
}
