#include "i18n/i18n.h"
#include "store_pages.h"
#include "ui/builders.h"
#include "ui/files/file_format.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace {

  constexpr float kProgram = 220.0F;
  constexpr float kSet = 460.0F;
  constexpr float kMember = 72.0F;
  constexpr float kArt = 48.0F;

  std::string tr(std::string_view key) { return i18n::tr("store.sets." + std::string(key)); }

} // namespace

void StorePages::sets(Flex& page, StoreVisit& visit, float width) {
  const float s = m_parts.scale();
  StoreData& data = m_parts.data();
  auto head = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP16 * s, .minWidth = width});
  auto words = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s, .flexGrow = 1.0F});
  words->addChild(m_parts.strong(tr("title"), Tokens::typeLarge.size));
  words->addChild(m_parts.text(tr("note"), Tokens::typeBody.size, ColorRole::Label2, 2));
  head->addChild(std::move(words));
  head->addChild(smallButton(i18n::tr("store.yours.bring"), m_actions.bringApps));
  page.addChild(std::move(head));

  std::vector<std::string> ids;
  for (const auto& [name, id] : data.standIns()) {
    ids.push_back(id);
  }
  if (const auto* known = ids.empty() ? nullptr : &data.listed(ids); known != nullptr && !known->apps.empty()) {
    const std::size_t columns = StoreParts::columnsFor(width, kProgram * s, Tokens::spaceP12 * s, 4);
    std::vector<std::unique_ptr<Flex>> cells;
    for (const auto& [name, id] : data.standIns()) {
      const auto app = std::ranges::find(known->apps, id, &StoreApp::id);
      if (app == known->apps.end()) {
        continue;
      }
      auto cell = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s, .paddingH = Tokens::spaceP16 * s,
                           .fill = colorSpecFromRole(ColorRole::Fill1),
                           .radius = Style::scaledRadius(Tokens::radiusR12, s), .minHeight = Tokens::spaceP64 * s});
      StoreParts::pressable(*cell, app->name, ColorRole::Fill2, [this, id] { m_parts.actions().show(id); });
      auto pair = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP2 * s, .flexGrow = 1.0F});
      pair->addChild(m_parts.text(name, Tokens::typeFootnote.size, ColorRole::Label2));
      pair->addChild(m_parts.strong(app->name, Tokens::typeHeadline.size));
      cell->addChild(std::move(pair));
      cell->addChild(m_parts.icon(*app, Tokens::sizeControlL));
      cells.push_back(std::move(cell));
    }
    auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s});
    box->addChild(m_parts.heading(tr("moving"), tr("moving-note")));
    box->addChild(m_parts.grid(std::move(cells), columns, width, Tokens::spaceP12 * s, Tokens::spaceP12 * s));
    page.addChild(std::move(box));
  }

  const std::size_t columns = StoreParts::columnsFor(width, kSet * s, Tokens::spaceP16 * s, 2);
  const float cell = std::floor((width - Tokens::spaceP16 * s * static_cast<float>(columns - 1)) / static_cast<float>(columns));
  std::vector<std::unique_ptr<Flex>> plates;
  for (const StoreSet& one : data.sets()) {
    plates.push_back(set(visit, one, cell));
  }
  if (!plates.empty()) {
    page.addChild(m_parts.grid(std::move(plates), columns, width, Tokens::spaceP16 * s, Tokens::spaceP16 * s));
  }
}

std::unique_ptr<Flex> StorePages::set(StoreVisit& visit, const StoreSet& set, float width) {
  const float s = m_parts.scale();
  StoreData& data = m_parts.data();
  std::vector<std::string> fresh;
  std::size_t here = 0;
  for (const std::string& id : set.apps) {
    if (data.installed(id) != nullptr) {
      ++here;
    } else if (!visit.left.contains(set.id + "/" + id)) {
      fresh.push_back(id);
    }
  }
  auto box = m_parts.plate();
  auto head = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s});
  auto words = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP2 * s, .flexGrow = 1.0F});
  words->addChild(m_parts.strong(tr(set.id), Tokens::typeTitle3.size));
  std::string note;
  const auto add = [&note](const std::string& part) { note += (note.empty() ? "" : ", ") + part; };
  if (here > 0) {
    add(i18n::trp("store.sets.here", static_cast<long>(here)));
  }
  if (!fresh.empty()) {
    add(i18n::trp("store.sets.to-add", static_cast<long>(fresh.size())));
    if (const auto bytes = data.together(fresh); bytes.value_or(0) > 0) {
      add(formatFileSize(*bytes));
    }
  }
  words->addChild(m_parts.text(note, Tokens::typeBody.size, ColorRole::Label2));
  head->addChild(std::move(words));
  auto all = ui::button({.fontSize = Tokens::typeBody.size * s, .controlHeight = Tokens::sizeControlM * s, .minWidth = 112.0F * s, .onClick = [&data, fresh] {
                           for (const std::string& id : fresh) {
                             if (!data.state(id).busy()) {
                               // No password for each of them, while Flathub may be used.
                               if (!data.sources(id).empty() && data.sources(id).front().source == "flathub") {
                                 data.choose(id, "flathub");
                               }
                               data.install(id);
                             }
                           }
                         },
                         .configure = [](Button& b) { b.setTabStop(true); }});
  m_parts.watch([&data, fresh, done = here == set.apps.size(), b = all.get()] {
    const auto busy = std::ranges::count_if(fresh, [&](const std::string& id) { return data.state(id).busy(); });
    b->setEnabled(!fresh.empty() && busy == 0);
    b->setText(busy > 0        ? i18n::trp("store.sets.left", static_cast<long>(busy))
               : fresh.empty() ? tr(done ? "all-here" : "none")
                               : i18n::trp("store.sets.install", static_cast<long>(fresh.size())));
  });
  head->addChild(std::move(all));
  box->addChild(std::move(head));

  const StoreData::List& known = data.listed(set.apps);
  const float inner = width - 2.0F * Tokens::spaceP16 * s;
  const std::size_t columns = StoreParts::columnsFor(inner, kMember * s, 0.0F, 6);
  std::vector<std::unique_ptr<Flex>> cells;
  for (const StoreApp& app : known.apps) {
    cells.push_back(member(visit, set.id, app, inner / static_cast<float>(columns)));
  }
  auto held = ui::column({.align = FlexAlign::Stretch});
  held->setPadding(Tokens::spaceP12 * s, 0.0F, 0.0F, 0.0F);
  held->addChild(m_parts.grid(std::move(cells), columns, inner, 0.0F, Tokens::spaceP4 * s));
  box->addChild(std::move(held));
  return box;
}

std::unique_ptr<Flex> StorePages::member(StoreVisit& visit, const std::string& set, const StoreApp& app, float width) {
  const float s = m_parts.scale();
  const bool here = m_parts.data().installed(app.id) != nullptr;
  const std::string key = set + "/" + app.id;
  const bool on = !visit.left.contains(key);
  const float corner = Tokens::sizeControlS * s;
  auto tile = ui::column({.align = FlexAlign::Center, .gap = Tokens::spaceP2 * s, .paddingV = Tokens::spaceP8 * s,
                          .radius = Style::scaledRadius(Tokens::radiusR8, s)});
  StoreParts::pressable(*tile, app.name, ColorRole::Fill1, [this, &visit, key, here, on, id = app.id] {
    if (here) {
      m_parts.actions().show(id);
      return;
    }
    if (on) {
      visit.left.insert(key);
    } else {
      visit.left.erase(key);
    }
    m_actions.rebuild();
  });
  auto art = ui::node({.width = kArt * s + corner, .height = (kArt + Tokens::spaceP8) * s});
  Node* icon = art->addChild(m_parts.icon(app, kArt));
  icon->setPosition(corner / 2.0F, Tokens::spaceP4 * s);
  icon->setOpacity(here || on ? 1.0F : 0.4F);
  // Green is on the computer, the accent comes with the set, an empty ring stays out.
  auto mark = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center,
                       .fill = colorSpecFromRole(here ? ColorRole::Success : on ? ColorRole::Accent : ColorRole::SolidRegular),
                       .radius = corner / 2.0F, .width = corner, .height = corner});
  if (here || on) {
    mark->addChild(ui::glyph({.glyph = std::string("check"), .glyphSize = Tokens::sizeSymbolInline * s,
                              .color = colorSpecFromRole(here ? ColorRole::SolidRegular : ColorRole::OnAccent)}));
  } else {
    mark->setBorder(colorSpecFromRole(ColorRole::Label2), s);
  }
  mark->setPosition(kArt * s, (kArt + Tokens::spaceP8) * s - corner);
  art->addChild(std::move(mark));
  tile->addChild(std::move(art));
  auto name = m_parts.text(app.name, Tokens::typeFootnote.size, here || on ? ColorRole::Label1 : ColorRole::Label2);
  name->setMaxWidth(width - 2.0F * s);
  Label* below = static_cast<Label*>(tile->addChild(std::move(name)));
  m_parts.watch(app.id, [below, name = app.name](const StoreData::State& state) {
    const bool failed = state.kind == StoreData::State::Kind::Failed;
    below->setText(failed ? i18n::tr("store.failed.short") : name);
    if (failed) {
      below->setColor(colorSpecFromRole(ColorRole::DangerText));
    }
  });
  return tile;
}
