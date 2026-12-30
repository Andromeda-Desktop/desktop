#include "track_panel.h"

#include "core/input/key_symbols.h"
#include "core/input/keybind_matcher.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "tokens/menu.h"
#include "tokens/segmented.h"
#include "ui/builders.h"
#include "ui/controls/scroll_view.h"
#include "ui/style.h"

#include <algorithm>

namespace {
  // Rulebook 9.9: a menu column is the fixed menu width plus its padding on each side.
  float columnWidth() { return Tokens::componentMenuFixedWidth + 2.0F * Tokens::componentMenuPadding; }
  float listHeight(std::size_t rows) {
    return 2.0F * Tokens::componentMenuPadding + static_cast<float>(rows) * Tokens::componentMenuItem;
  }
  // Under the subtitle list: a separator, Add Subtitle File and Appearance.
  float actionsHeight() { return Tokens::componentMenuSeparator + 2.0F * Tokens::componentMenuItem; }
  float timingHeight(const TrackPanel::Lists& lists) { return lists.timing ? SubtitleTiming::blockHeight() : 0.0F; }
  float switchHeight() { return Tokens::componentMenuPadding + Tokens::componentSegmentedHeight; }
  constexpr std::size_t kAppearanceRow = 2; // under the separator and Add Subtitle File
  constexpr std::size_t kMostRows = 10;
  constexpr std::size_t kFewestRows = 3;

  std::size_t rowsIn(float space) {
    return std::clamp(static_cast<std::size_t>(std::max(0.0F, space) / Tokens::componentMenuItem), kFewestRows, kMostRows);
  }

  float appearanceHeight() {
    return 2.0F * Tokens::spaceP12 + 8.0F * Tokens::spaceP4 + 7.0F * Tokens::sizeControlM + 3.0F * Tokens::sizeControlS;
  }
} // namespace

TrackPanel::Layout TrackPanel::layoutFor(std::size_t audioTracks, float windowWidth) {
  if (audioTracks <= 1) {
    return Layout::SubtitlesOnly;
  }
  return windowWidth >= 2.0F * columnWidth() + 2.0F * Tokens::spaceP8 ? Layout::Columns : Layout::Switched;
}

void TrackPanel::fit(Lists& lists, float available) {
  const float pad = Tokens::componentMenuPadding;
  switch (lists.layout) {
  case Layout::Columns:
  case Layout::SubtitlesOnly: {
    const float top = Tokens::componentMenuHeader + 2.0F * pad;
    lists.subtitleRows = std::min(lists.subtitles.size(), rowsIn(available - top - timingHeight(lists) - actionsHeight()));
    lists.audioRows = std::min(lists.audio.size(), rowsIn(available - top));
    return;
  }
  case Layout::Switched: {
    const float top = switchHeight() + 2.0F * pad;
    lists.subtitleRows = std::min(lists.subtitles.size(), rowsIn(available - top - timingHeight(lists) - actionsHeight()));
    lists.audioRows = std::min(lists.audio.size(), rowsIn(available - top));
    return;
  }
  }
}

float TrackPanel::panelWidth(Layout layout, Page page) {
  const float tracks = layout == Layout::Columns ? 2.0F * columnWidth() : columnWidth();
  switch (page) {
  case Page::Tracks: return tracks;
  case Page::Appearance: return std::max(tracks, Tokens::componentMenuMaxWidth);
  }
  return tracks;
}

float TrackPanel::panelHeight(const Lists& lists, Page page) {
  if (page == Page::Appearance) {
    return appearanceHeight();
  }
  const float pad = Tokens::componentMenuPadding;
  const float subtitles = listHeight(lists.subtitleRows) + timingHeight(lists) + actionsHeight();
  const float audio = listHeight(lists.audioRows);
  switch (lists.layout) {
  case Layout::SubtitlesOnly: return Tokens::componentMenuHeader + subtitles;
  case Layout::Columns: return Tokens::componentMenuHeader + std::max(subtitles, audio);
  case Layout::Switched: return switchHeight() + std::max(subtitles, audio);
  }
  return subtitles;
}

TrackPanel::TrackPanel(float scale, Page page, int direction, const Lists& lists, Caption style, bool boxSupported,
                       Pick pick, Apply apply, SubtitleTiming::Host timing)
    : m_scale(scale), m_direction(direction), m_pageKind(page), m_layout(lists.layout), m_style(style),
      m_boxSupported(boxSupported), m_pick(std::move(pick)), m_apply(std::move(apply)), m_timingHost(std::move(timing)) {
  setClipChildren(true);
  switch (page) {
  case Page::Tracks: buildTracks(lists); return;
  case Page::Appearance: buildAppearance(); return;
  }
}

std::unique_ptr<ContextMenuControl> TrackPanel::menu(std::vector<ContextMenuControlEntry> entries) {
  auto control = std::make_unique<ContextMenuControl>();
  control->setContentScale(m_scale);
  control->setMenuWidth(columnWidth() * m_scale);
  control->setMaxVisible(entries.size());
  control->setReserveToggleSpace(true);
  control->setEntries(std::move(entries));
  control->setOnActivate([this](const ContextMenuControlEntry& entry) { m_pick(entry.id); });
  control->setOnSubmenuOpen([this](const ContextMenuControlEntry& entry, float) { m_pick(entry.id); });
  // One lens in the menu: the list that takes it clears the others.
  control->setRedrawCallback([this, self = control.get()] {
    if (self->highlightedIndex() == ContextMenuControl::kNoHighlight) {
      return;
    }
    for (List* other : {&m_audio, &m_subtitles, &m_actions}) {
      if (other->menu != nullptr && other->menu != self) {
        other->menu->setHighlightedIndex(ContextMenuControl::kNoHighlight);
      }
    }
  });
  return control;
}

std::unique_ptr<Node> TrackPanel::list(List& out, std::vector<ContextMenuControlEntry> entries, std::size_t rows) {
  const float s = m_scale;
  const bool scrolls = entries.size() > rows;
  const auto checked = std::ranges::find(entries, 1, &ContextMenuControlEntry::toggleState);
  if (scrolls && checked != entries.end()) {
    out.checked = static_cast<std::size_t>(checked - entries.begin());
  }
  auto control = menu(std::move(entries));
  out.menu = control.get();
  if (!scrolls) {
    return control;
  }
  auto scroll = ui::scrollView({.out = &out.scroll, .contentScale = s, .scrollbarVisible = true,
                                .viewportPaddingH = 0.0F, .viewportPaddingV = 0.0F, .radius = 0.0F});
  scroll->clearFill();
  scroll->clearBorder();
  scroll->setSize(columnWidth() * s, listHeight(rows) * s);
  scroll->content()->addChild(std::move(control));
  return scroll;
}

void TrackPanel::buildTracks(const Lists& lists) {
  const float s = m_scale;
  const float pad = Tokens::componentMenuPadding * s;
  const float column = columnWidth() * s;
  auto page = ui::node({.out = &m_page, .width = panelWidth(m_layout, Page::Tracks) * s,
                        .height = panelHeight(lists, Page::Tracks) * s});
  const auto header = [&](const char* key) {
    auto control = menu({{.label = i18n::tr(key), .header = true}});
    control->setSize(column, control->preferredHeight()); // place() mirrors by width before the first layout
    return control;
  };
  // A pane: its list, and for subtitles the actions under it. Menu paddings overlap so rows meet the separator.
  const auto pane = [&](Node** out, List& rows, std::vector<ContextMenuControlEntry> entries, std::size_t count,
                        bool actions) {
    auto node = ui::node({.out = out, .width = column});
    float y = 0.0F;
    node->addChild(list(rows, std::move(entries), count));
    y += listHeight(count) * s - 2.0F * pad;
    if (actions && lists.timing) {
      auto timing = std::make_unique<SubtitleTiming>(s, column, m_timingHost);
      m_timing = timing.get();
      timing->setPosition(0.0F, y + pad); // its line stands where the one of the actions would
      y += timing->height();
      node->addChild(std::move(timing));
    }
    if (actions) {
      auto more = menu({{.separator = true},
                        {.id = kAdd, .label = i18n::tr("player.tracks.add"), .glyph = "folder-plus"},
                        {.id = kAppearance, .label = i18n::tr("player.appearance.title"), .hasSubmenu = true,
                         .glyph = "typography"}});
      m_actions.menu = more.get();
      more->setPosition(0.0F, y);
      y += (actionsHeight() + 2.0F * pad);
      node->addChild(std::move(more));
    } else {
      y += 2.0F * pad;
    }
    node->setSize(column, y);
    return node;
  };
  const bool rtl = Style::rtl();
  const auto place = [&](std::unique_ptr<Node> node, float x, float y) {
    node->setPosition(rtl ? page->width() - x - node->width() : x, y);
    return page->addChild(std::move(node));
  };
  const float headerTop = Tokens::componentMenuHeader * s;
  switch (m_layout) {
  case Layout::Columns: {
    place(header("player.tracks.audio"), 0.0F, 0.0F);
    place(pane(&m_audioPane, m_audio, lists.audio, lists.audioRows, false), 0.0F, headerTop);
    place(ui::box({.fill = colorSpecFromRole(ColorRole::Separator), .width = std::max(1.0F, std::round(s)),
                   .height = page->height() - 4.0F * pad}), column - std::round(s * 0.5F), 2.0F * pad);
    place(header("player.tracks.subtitles"), column, 0.0F);
    place(pane(&m_subtitlePane, m_subtitles, lists.subtitles, lists.subtitleRows, true), column, headerTop);
    break;
  }
  case Layout::SubtitlesOnly:
    place(header("player.tracks.subtitles"), 0.0F, 0.0F);
    place(pane(&m_subtitlePane, m_subtitles, lists.subtitles, lists.subtitleRows, true), 0.0F, headerTop);
    break;
  case Layout::Switched: {
    auto tabs = ui::segmented({.out = &m_switch,
                               .options = std::vector<ui::SegmentedOption>{{i18n::tr("player.tracks.subtitles")},
                                                                           {i18n::tr("player.tracks.audio")}},
                               .selectedIndex = 0, .scale = s,
                               .equalSegmentWidths = true, .width = column - 2.0F * pad,
                               .height = Tokens::componentSegmentedHeight * s,
                               .onChange = [this](std::size_t index) {
                                 showTab(index == 0 ? Tab::Subtitles : Tab::Audio);
                               }});
    place(std::move(tabs), pad, pad);
    const float top = switchHeight() * s;
    place(pane(&m_subtitlePane, m_subtitles, lists.subtitles, lists.subtitleRows, true), 0.0F, top);
    place(pane(&m_audioPane, m_audio, lists.audio, lists.audioRows, false), 0.0F, top);
    showTab(Tab::Subtitles);
    break;
  }
  }
  if (m_direction < 0) {
    m_tab = Tab::Subtitles; // back from Appearance: the lens returns to the row that opened it
    m_actions.menu->setHighlightedIndex(kAppearanceRow);
  }
  addChild(std::move(page));
}

void TrackPanel::showTab(Tab tab) {
  m_tab = tab;
  if (m_layout != Layout::Switched) {
    return;
  }
  m_subtitlePane->setVisible(tab == Tab::Subtitles);
  m_audioPane->setVisible(tab == Tab::Audio);
  for (List* list : {&m_audio, &m_subtitles, &m_actions}) {
    list->menu->setHighlightedIndex(ContextMenuControl::kNoHighlight);
  }
  if (m_switch != nullptr) {
    m_switch->setSelectedIndex(tab == Tab::Subtitles ? 0 : 1);
  }
}

void TrackPanel::doLayout(Renderer& renderer) {
  if (m_pageKind == Page::Appearance) {
    m_page->setSize(width(), height());
  }
  m_page->layout(renderer);
  revealChecked(m_audio);
  revealChecked(m_subtitles);
  if (m_outline != nullptr && m_outline->visible()) {
    m_outline->arrange(renderer, {.x = m_text->x(), .y = m_text->y(), .width = m_text->width(), .height = m_text->height()});
  }
}

std::vector<TrackPanel::List*> TrackPanel::column(Tab tab) {
  switch (tab) {
  case Tab::Subtitles: return {&m_subtitles, &m_actions};
  case Tab::Audio: return m_audio.menu != nullptr ? std::vector<List*>{&m_audio} : std::vector<List*>{};
  }
  return {};
}

TrackPanel::List* TrackPanel::focused() {
  for (List* list : {&m_audio, &m_subtitles, &m_actions}) {
    if (list->menu != nullptr && list->menu->highlightedIndex() != ContextMenuControl::kNoHighlight) {
      return list;
    }
  }
  return nullptr;
}

void TrackPanel::reveal(const List& list) {
  const auto index = list.menu->highlightedIndex();
  if (list.scroll == nullptr || index == ContextMenuControl::kNoHighlight) {
    return;
  }
  const float pad = Tokens::componentMenuPadding * m_scale;
  const float top = list.menu->rowTop(index) - pad;
  const float bottom = list.menu->rowBottom(index) + pad;
  const float offset = list.scroll->scrollOffset();
  if (top < offset) {
    list.scroll->setScrollOffset(top);
  } else if (bottom > offset + list.scroll->contentViewportHeight()) {
    list.scroll->setScrollOffset(bottom - list.scroll->contentViewportHeight());
  }
}

// The first layout centres the checked row of a long list, once.
void TrackPanel::revealChecked(List& list) {
  if (!list.checked) {
    return;
  }
  const std::size_t index = *std::exchange(list.checked, std::nullopt);
  const float middle = (list.menu->rowTop(index) + list.menu->rowBottom(index)) * 0.5F;
  list.scroll->setScrollOffset(middle - list.scroll->contentViewportHeight() * 0.5F);
}

// The first (delta > 0) or last row of a column takes the focus.
void TrackPanel::focus(Tab tab, int delta) {
  auto lists = column(tab);
  if (lists.empty()) {
    return;
  }
  if (delta < 0) {
    std::ranges::reverse(lists);
  }
  for (List* list : lists) {
    list->menu->setHighlightedIndex(ContextMenuControl::kNoHighlight);
    if (list->menu->moveHighlight(delta)) {
      m_tab = tab;
      reveal(*list);
      return;
    }
  }
}

bool TrackPanel::moveFocus(int delta) {
  List* current = focused();
  if (current == nullptr) {
    focus(m_tab, delta);
    return true;
  }
  m_tab = current == &m_audio ? Tab::Audio : Tab::Subtitles; // the pointer may have moved the lens to another column
  const auto lists = column(m_tab);
  const auto here = std::ranges::find(lists, current);
  if (here == lists.end()) {
    focus(m_tab, delta);
    return true;
  }
  // The next row of this list; where the list would wrap round, the next list of the column instead.
  const std::size_t index = current->menu->highlightedIndex();
  if (current->menu->moveHighlight(delta)) {
    const std::size_t moved = current->menu->highlightedIndex();
    if (delta > 0 ? moved > index : moved < index) {
      reveal(*current);
      return true;
    }
    current->menu->setHighlightedIndex(index);
  }
  if (delta > 0 ? here + 1 == lists.end() : here == lists.begin()) {
    return true;
  }
  List* to = delta > 0 ? *(here + 1) : *(here - 1);
  to->menu->setHighlightedIndex(ContextMenuControl::kNoHighlight);
  if (to->menu->moveHighlight(delta)) {
    current->menu->setHighlightedIndex(ContextMenuControl::kNoHighlight);
    reveal(*to);
  }
  return true;
}

bool TrackPanel::handlePopoverKey(const KeyboardEvent& event) {
  if (!event.pressed || event.preedit) {
    return false;
  }
  const auto key = [&](KeybindAction action) { return KeybindMatcher::matches(action, event.sym, event.modifiers); };
  if (m_pageKind == Page::Appearance) {
    if (key(KeybindAction::Cancel)) {
      m_pick(kBack);
      return true;
    }
    return false;
  }
  if (m_timing != nullptr && m_timing->focused() && !key(KeybindAction::Up) && !key(KeybindAction::Down)) {
    return false; // Left and Right move its slider, Return presses its buttons
  }
  List* current = focused();
  const bool forward = Style::rtl() ? key(KeybindAction::Left) : key(KeybindAction::Right);
  const bool backward = Style::rtl() ? key(KeybindAction::Right) : key(KeybindAction::Left);
  if (key(KeybindAction::Validate)) {
    return current != nullptr && current->menu->activateHighlighted();
  }
  if (forward && current == &m_actions && m_actions.menu->highlightedIndex() == kAppearanceRow) {
    return m_actions.menu->activateHighlighted();
  }
  if (forward || backward) {
    const Tab here = current == &m_audio ? Tab::Audio : current != nullptr ? Tab::Subtitles : m_tab;
    const Tab to = m_layout == Layout::Switched ? (m_tab == Tab::Subtitles ? Tab::Audio : Tab::Subtitles)
                                                : (forward ? Tab::Subtitles : Tab::Audio);
    if (m_layout == Layout::SubtitlesOnly || (m_layout == Layout::Columns && to == here && current != nullptr)) {
      return true;
    }
    showTab(to);
    focus(to, 1);
    return true;
  }
  if (key(KeybindAction::Up) || key(KeybindAction::Down)) {
    return moveFocus(key(KeybindAction::Up) ? -1 : 1);
  }
  if (KeySymbol::isHome(event.sym) || KeySymbol::isEnd(event.sym)) {
    focus(m_tab, KeySymbol::isHome(event.sym) ? 1 : -1);
    return true;
  }
  return false;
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
  m_page = page.get();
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
    return ui::segmented({.out = target, .options = std::move(items), .selectedIndex = value,
                          .text = Segmented::Text::Footnote, .scale = s, .compact = true, .equalSegmentWidths = true, .height = row, .onChange = std::move(change)});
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
  page->addChild(step("player.appearance.size", &m_size, Caption::kSmallest, Caption::kLargest, 10, m_style.size,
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
