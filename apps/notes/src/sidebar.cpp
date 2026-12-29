#include "sidebar.h"

#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "tokens/sidebar.h"
#include "ui/builders.h"
#include "ui/controls/selection_list.h"
#include "ui/style.h"

#include <algorithm>

namespace notes {

  std::unique_ptr<Flex> searchRow(float scale, float padding, const std::string& query, SearchActions actions,
                                  Input** out) {
    auto row = ui::row({.align = FlexAlign::Center, .paddingH = padding});
    Input* input = nullptr;
    row->addChild(ui::searchCapsule({.out = &input,
                                     .placeholder = i18n::tr("notes.search.placeholder"),
                                     .keycap = {},
                                     .scale = scale,
                                     .value = query,
                                     .flexGrow = 1.0F,
                                     .clearButton = true,
                                     .onChange = std::move(actions.changed),
                                     .onKeyEvent = std::move(actions.key)}));
    input->inputArea()->setTabFocusKey("notes.search");
    *out = input;
    return row;
  }

  Sidebar::Sidebar(float scale, bool strip, const std::vector<std::string>& notebooks, const Counts& counts,
                   const Selection& selection, const std::string& query, Actions actions)
      : m_scale(scale), m_strip(strip), m_actions(std::move(actions)), m_selection(selection) {
    const float s = scale;
    setDirection(FlexDirection::Vertical);
    setAlign(FlexAlign::Stretch);
    setPadding(Tokens::componentSidebarPadding * s, Tokens::componentSidebarPadding * s, Tokens::spaceP16 * s,
               Tokens::componentSidebarPadding * s);

    if (m_actions.search.has_value()) {
      addChild(searchRow(s, 0.0F, query, *m_actions.search, &m_search));
      addChild(ui::box({.height = Tokens::spaceP16 * s}));
    }

    auto places = std::make_unique<SelectionList>(s);
    addRow(*places, {.place = Place::Today, .notebook = {}}, i18n::tr("notes.places.today"), "calendar");
    addRow(*places, {.place = Place::KeyPoints, .notebook = {}}, i18n::tr("notes.places.key-points"), "align-left-2");
    addRow(*places, {.place = Place::OnDesktop, .notebook = {}}, i18n::tr("notes.places.on-desktop"), "device-desktop");
    addRow(*places, {.place = Place::All, .notebook = {}}, i18n::tr("notes.places.all"), "notes");
    m_lists.push_back(static_cast<SelectionList*>(addChild(std::move(places))));

    auto header = ui::row({.align = FlexAlign::Center,
                           .paddingH = Tokens::componentSidebarRowInset * s,
                           .minHeight = Tokens::sizeControlS * s});
    header->addChild(ui::label({.text = i18n::tr("notes.places.notebooks"),
                                .fontSize = Tokens::typeFootnote.size * s,
                                .fontWeight = FontWeight::SemiBold,
                                .color = colorSpecFromRole(ColorRole::Label2),
                                .maxLines = 1,
                                .flexGrow = 1.0F}));
    header->addChild(ui::button({.glyph = std::string("plus"),
                                 .glyphSize = Tokens::sizeSymbolInline * s,
                                 .variant = ButtonVariant::Ghost,
                                 .tooltip = i18n::tr("notes.commands.new-notebook"),
                                 .minHeight = Tokens::sizeControlS * s,
                                 .padding = 0.0F,
                                 .radius = Style::scaledRadiusMd(s),
                                 .width = Tokens::sizeControlS * s,
                                 .height = Tokens::sizeControlS * s,
                                 .onClick = [this] { m_actions.newNotebook(); }}));
    addChild(ui::box({.height = Tokens::componentSidebarGroupTop * s}));
    if (strip) { // its room stays
      header->setOpacity(0.0F);
      header->setHitTestVisible(false);
    }
    addChild(std::move(header));
    addChild(ui::box({.height = Tokens::componentSidebarGroupBottom * s}));

    auto scroll = ui::scrollView();
    scroll->setFlexGrow(1.0F);
    scroll->setViewportPaddingH(0.0F);
    scroll->setViewportPaddingV(0.0F);
    scroll->content()->setAlign(FlexAlign::Stretch);
    auto list = std::make_unique<SelectionList>(s);
    for (const std::string& notebook : notebooks) {
      addRow(*list, {.place = Place::Notebook, .notebook = notebook}, notebook, nullptr);
    }
    m_lists.push_back(static_cast<SelectionList*>(scroll->content()->addChild(std::move(list))));
    addChild(std::move(scroll));

    auto deleted = std::make_unique<SelectionList>(s);
    addRow(*deleted, {.place = Place::Deleted, .notebook = {}}, i18n::tr("notes.places.deleted"), "trash");
    m_lists.push_back(static_cast<SelectionList*>(addChild(std::move(deleted))));

    // The rows were made before their lists had a place in this column.
    for (Entry& entry : m_entries) {
      entry.list = static_cast<SelectionList*>(entry.row->parent());
    }
    paint(counts);
    for (const Entry& entry : m_entries) {
      if (entry.selection == m_selection) {
        entry.list->setSelected(entry.row, false);
      }
    }
  }

  void Sidebar::addRow(SelectionList& list, const Selection& selection, const std::string& name, const char* symbol) {
    const float s = m_scale;
    Entry entry;
    entry.selection = selection;
    auto row = ui::row({.align = FlexAlign::Center,
                        .gap = Tokens::spaceP8 * s,
                        .paddingH = Tokens::componentSidebarRowInset * s,
                        .radius = Style::scaledRadius(Tokens::componentSidebarRowRadius, s),
                        .minHeight = Tokens::componentSidebarRow * s,
                        .onClick = [this, selection] { m_actions.select(selection); }});
    row->setAccessible({.role = AccessibleRole::Button, .name = name});
    if (m_strip) {
      row->setJustify(FlexJustify::Center);
    }
    if (symbol != nullptr) {
      row->addChild(ui::glyph({.out = &entry.symbol,
                               .glyph = std::string(symbol),
                               .glyphSize = Tokens::sizeSymbol * s}));
    } else {
      const float dot = Tokens::spaceP12 * s;
      auto box = ui::row({.align = FlexAlign::Center,
                          .justify = FlexJustify::Center,
                          .minWidth = Tokens::sizeSymbol * s});
      box->addChild(ui::box({.fill = fixedColorSpec(rgbHex(notebookColour(selection.notebook))),
                             .radius = dot / 2.0F,
                             .width = dot,
                             .height = dot}));
      row->addChild(std::move(box));
    }
    row->addChild(ui::label({.out = &entry.name,
                             .text = name,
                             .fontSize = Tokens::typeBody.size * s,
                             .maxLines = 1,
                             .ellipsize = TextEllipsize::End,
                             .flexGrow = 1.0F}));
    row->addChild(ui::label({.out = &entry.count,
                             .fontSize = Tokens::typeFootnote.size * s,
                             .fontFeatures = std::string("tnum"),
                             .color = colorSpecFromRole(ColorRole::Label2),
                             .maxLines = 1}));
    if (m_strip) {
      for (Label* label : {entry.name, entry.count}) {
        label->setVisible(false);
        label->setParticipatesInLayout(false);
      }
    }
    entry.row = static_cast<Flex*>(list.addChild(std::move(row)));
    m_entries.push_back(entry);
  }

  void Sidebar::paint(const Counts& counts) {
    std::size_t notebook = 0;
    for (const Entry& entry : m_entries) {
      const bool selected = entry.selection == m_selection;
      std::size_t count = 0;
      switch (entry.selection.place) {
      case Place::Today:
        count = counts.today;
        break;
      case Place::KeyPoints:
        count = counts.keyPoints;
        break;
      case Place::OnDesktop:
        count = counts.onDesktop;
        break;
      case Place::All:
        count = counts.all;
        break;
      case Place::Notebook:
        count = notebook < counts.notebooks.size() ? counts.notebooks[notebook] : 0;
        ++notebook;
        break;
      case Place::Deleted:
        break;
      }
      const bool quiet = !selected && entry.selection.place != Place::Notebook;
      if (entry.symbol != nullptr) {
        entry.symbol->setColor(colorSpecFromRole(selected ? ColorRole::AccentText : ColorRole::Label2));
      }
      entry.name->setColor(colorSpecFromRole(quiet ? ColorRole::Label2 : ColorRole::Label1));
      entry.name->setFontWeight(selected ? FontWeight::SemiBold : FontWeight::Normal);
      entry.count->setText(entry.selection.place == Place::Deleted ? std::string() : std::to_string(count));
    }
    markLayoutDirty();
  }

  void Sidebar::update(const Counts& counts, const Selection& selection, bool animate) {
    m_selection = selection;
    paint(counts);
    for (SelectionList* list : m_lists) {
      Node* selected = nullptr;
      for (const Entry& entry : m_entries) {
        if (entry.list == list && entry.selection == m_selection) {
          selected = entry.row;
        }
      }
      list->setSelected(selected, animate);
    }
  }

} // namespace notes
