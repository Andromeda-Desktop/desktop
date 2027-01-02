// The page of the apps on this computer (StorePages): what each takes and may touch, which ones nobody opens, and
// removing several at once. Also the page of the apps in a file that was saved here.
#include "dbus/andromeda/app_access.h"
#include "i18n/i18n.h"
#include "protocols/app_opened_log.h"
#include "store_pages.h"
#include "store_words.h"
#include "ui/builders.h"
#include "ui/files/file_format.h"
#include "ui/style.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <format>

namespace {

  // Not opened for this many days: worth a question.
  constexpr std::int64_t kLong = 90;
  constexpr std::int64_t kDay = 86'400;
  constexpr float kOpened = 128.0F;
  constexpr float kAccess = 136.0F;
  constexpr float kBattery = 128.0F;
  constexpr float kSize = 88.0F;

  std::string tr(std::string_view key) { return i18n::tr("store.yours." + std::string(key)); }

  struct Row {
    const StoreInstalled* app = nullptr;
    std::optional<std::int64_t> opened; // the day
    std::int64_t from = 0;              // the first day that would have been noted
    double battery = 0.0;
    // 0 in a sandbox, 1 with wide access, 2 without a sandbox.
    int reach = 0;
    bool unopened = false;
  };

} // namespace

void StorePages::yours(Flex& page, StoreVisit& visit, float width) {
  const float s = m_parts.scale();
  StoreData& data = m_parts.data();
  const StoreData::Use& use = data.use();
  const std::int64_t today = AppOpenedLog::dayOf(std::time(nullptr));

  std::vector<Row> rows;
  std::uint64_t bytes = 0;
  std::uint64_t idle = 0;
  std::size_t idleCount = 0;
  for (const StoreInstalled& app : data.installed()) {
    if (data.leaving(app.app.id)) {
      continue;
    }
    Row row{.app = &app, .battery = use.battery.empty() ? 0.0 : data.batteryOf(app.app.id)};
    if (const auto it = use.opened.find(app.app.id); it != use.opened.end()) {
      row.opened = it->second;
    }
    // Unopened counts from the start of the record, or from when the app came: silence before that says nothing.
    row.from = std::max(use.since.value_or(today), AppOpenedLog::dayOf(static_cast<std::time_t>(app.since)));
    row.unopened = today - row.opened.value_or(row.from) >= kLong;
    const bool wide = std::ranges::any_of(app_access::list(app.permissions), &app_access::Access::wide);
    row.reach = std::ranges::contains(app.permissions, "full") ? 2 : wide ? 1 : 0;
    bytes += app.bytes;
    if (row.unopened) {
      ++idleCount;
      idle += app.bytes;
    }
    rows.push_back(row);
  }
  std::erase_if(visit.chosen, [&](const std::string& id) {
    return std::ranges::none_of(rows, [&](const Row& row) { return row.app->app.id == id; });
  });
  visit.unopened = visit.unopened && idleCount > 0;

  auto head = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .minWidth = width});
  auto words = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s, .flexGrow = 1.0F});
  words->addChild(m_parts.strong(tr("title"), Tokens::typeLarge.size));
  words->addChild(m_parts.text(i18n::trp("store.yours.count", static_cast<long>(rows.size()), "size", formatFileSize(bytes)),
                               Tokens::typeBody.size, ColorRole::Label2));
  head->addChild(std::move(words));
  head->addChild(smallButton(tr("bring"), m_actions.bringApps));
  if (!rows.empty()) {
    head->addChild(smallButton(tr("save"), m_actions.saveApps, "download"));
  }
  page.addChild(std::move(head));
  if (rows.empty()) {
    auto none = ui::emptyState({.glyph = "package", .title = tr("none"), .body = tr("none-note"), .scale = s});
    none->setMinWidth(width);
    none->setMinHeight(320.0F * s);
    page.addChild(std::move(none));
    return;
  }

  if (idleCount > 0) {
    auto box = m_parts.plate();
    box->setPadding(Tokens::spaceP12 * s, Tokens::spaceP16 * s);
    box->setMinWidth(width);
    auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s});
    line->addChild(ui::glyph({.glyph = std::string("clock"), .glyphSize = Tokens::sizeSymbol * s,
                              .color = colorSpecFromRole(ColorRole::Label2)}));
    auto text = m_parts.text(i18n::trp("store.yours.unopened", static_cast<long>(idleCount), "size", formatFileSize(idle)),
                             Tokens::typeBody.size, ColorRole::Label1, 2);
    text->setFlexGrow(1.0F);
    line->addChild(std::move(text));
    line->addChild(smallButton(tr(visit.unopened ? "show-all" : "show-unopened"), [this, &visit] {
      visit.unopened = !visit.unopened;
      visit.chosen.clear();
      m_actions.rebuild();
    }));
    box->addChild(std::move(line));
    page.addChild(std::move(box));
  }

  if (visit.unopened) {
    std::erase_if(rows, [](const Row& row) { return !row.unopened; });
  }
  std::ranges::stable_sort(rows, [&](const Row& a, const Row& b) {
    if (visit.sort == "size") {
      return a.app->bytes > b.app->bytes;
    }
    if (visit.sort == "opened") {
      return a.opened.value_or(0) > b.opened.value_or(0);
    }
    if (visit.sort == "battery") {
      return a.battery > b.battery;
    }
    return visit.sort == "access" && a.reach > b.reach;
  });

  // The columns a narrow window has no room for go one after the other, the least useful first.
  const bool battery = !use.battery.empty() && width >= 860.0F * s;
  const bool access = width >= 640.0F * s;
  const bool opened = width >= 480.0F * s;
  const float gap = Tokens::spaceP16 * s;
  const auto line = [&] {
    auto row = ui::row({.align = FlexAlign::Center, .gap = gap, .minWidth = width});
    row->setPadding(0.0F, Tokens::spaceP12 * s, 0.0F, Tokens::spaceP2 * s); // the box of a tick has its own room
    return row;
  };
  const auto cell = [&](Flex& row, std::unique_ptr<Node> node, float size, bool end) {
    auto held = ui::row({.align = FlexAlign::Center, .justify = end ? FlexJustify::End : FlexJustify::Start,
                         .gap = Tokens::spaceP4 * s, .minWidth = size * s, .maxWidth = size * s});
    held->addChild(std::move(node));
    row.addChild(std::move(held));
  };
  const auto title = [&](const char* key) {
    // A press sorts by it. The name stands on its column's edge, so the button has no room of its own around it.
    const bool on = visit.sort == key;
    auto look = Button::defaultPalette(ButtonVariant::Ghost);
    look.normal.label = colorSpecFromRole(on ? ColorRole::Label1 : ColorRole::Label2);
    look.hover.bg = look.pressed.bg = clearColorSpec();
    return ui::button({.text = tr(std::string("by-") + key), .fontSize = Tokens::typeFootnote.size * s,
                       .controlHeight = Tokens::sizeControlS * s, .customPalette = look, .paddingH = 0.0F,
                       .onClick = [this, &visit, key = std::string(key)] {
                         visit.sort = key;
                         m_actions.rebuild();
                       },
                       .configure = [on](Button& b) {
                         b.setTabStop(true);
                         if (on) {
                           b.setGlyph("chevron-down");
                           b.setGlyphTrailing(true);
                         }
                       }});
  };
  const float mark = Style::controlHeight * s;
  const float side = Tokens::sizeControlM * s;
  auto table = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP2 * s});
  auto top = line();
  top->addChild(ui::node({.width = mark, .height = mark}));
  auto name = ui::row({.align = FlexAlign::Center, .flexGrow = 1.0F});
  name->addChild(title("name"));
  top->addChild(std::move(name));
  if (opened) {
    cell(*top, title("opened"), kOpened, false);
  }
  if (access) {
    cell(*top, title("access"), kAccess, false);
  }
  if (battery) {
    cell(*top, title("battery"), kBattery, true);
  }
  cell(*top, title("size"), kSize, true);
  table->addChild(std::move(top));
  table->addChild(this->line());

  for (const Row& about : rows) {
    const StoreInstalled& app = *about.app;
    const std::string& id = app.app.id;
    const bool chosen = visit.chosen.contains(id);
    auto row = line();
    row->setMinHeight(Tokens::sizeControlXl * s);
    row->setRadius(Style::scaledRadius(Tokens::radiusR8, s));
    if (chosen) {
      row->setFill(colorSpecFromRole(ColorRole::Accent, 0.12F));
    }
    StoreParts::pressable(*row, app.app.name, ColorRole::Fill1, [this, id] { m_parts.actions().show(id); });
    auto tick = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .width = mark, .height = mark});
    tick->setZIndex(2); // over the row's own press
    tick->addChild(ui::checkbox({.checked = chosen, .scale = s, .onChange = [this, &visit, id](bool on) {
      if (on) {
        visit.chosen.insert(id);
      } else {
        visit.chosen.erase(id);
      }
      m_actions.rebuild();
    }}));
    row->addChild(std::move(tick));
    auto named = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s, .flexGrow = 1.0F});
    auto icon = ui::row({.align = FlexAlign::Center, .width = side, .height = side});
    icon->addChild(m_parts.icon(app.app, Tokens::sizeControlM));
    named->addChild(std::move(icon));
    auto label = m_parts.strong(app.app.name, Tokens::typeBody.size);
    label->setFlexGrow(app.until > 0 ? 0.0F : 1.0F);
    named->addChild(std::move(label));
    if (app.until > 0) {
      auto goes = m_parts.text(store_words::goes(app.until, std::time(nullptr)), Tokens::typeBody.size, ColorRole::Label2);
      goes->setFlexGrow(1.0F);
      named->addChild(std::move(goes));
    }
    row->addChild(std::move(named));
    if (opened) {
      const std::int64_t now = std::time(nullptr);
      const std::string when = about.opened.has_value()
          ? store_words::ago(now - std::max<std::int64_t>(today - *about.opened, 0) * kDay, now)
          : about.unopened ? i18n::tr("store.yours.over", "time", store_words::ago(about.from * kDay, today * kDay))
                           : tr("not-seen");
      cell(*row, m_parts.text(when, Tokens::typeBody.size, about.opened ? ColorRole::Label1 : ColorRole::Label2), kOpened, false);
    }
    if (access) {
      auto reach = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s});
      reach->addChild(ui::glyph({.glyph = std::string(about.reach == 2 ? "lock-open" : about.reach == 1 ? "shield-exclamation" : "shield-check"),
                                 .glyphSize = Tokens::sizeSymbol * s,
                                 .color = colorSpecFromRole(about.reach > 0 ? ColorRole::Warning : ColorRole::Success)}));
      reach->addChild(m_parts.text(tr(about.reach == 2 ? "full" : about.reach == 1 ? "wide" : "sandboxed"), Tokens::typeBody.size, ColorRole::Label2));
      cell(*row, std::move(reach), kAccess, false);
    }
    if (battery) {
      const int percent = static_cast<int>(std::lround(about.battery * 100.0));
      const std::string part = percent == 0 && about.battery > 0.0 ? "< 1%" : std::format("{}%", percent);
      cell(*row, m_parts.text(part, Tokens::typeBody.size, percent > 0 ? ColorRole::Label1 : ColorRole::Label2), kBattery, true);
    }
    cell(*row, m_parts.text(formatFileSize(app.bytes), Tokens::typeBody.size, ColorRole::Label1), kSize, true);
    table->addChild(std::move(row));
  }
  page.addChild(std::move(table));
  // Room for the bar, so that it never hides the last app.
  page.addChild(ui::node({.width = width, .height = Tokens::spaceP64 * s}));
}

std::unique_ptr<Node> StorePages::chosenBar(StoreVisit& visit, float width, float height) {
  if (visit.chosen.empty()) {
    return nullptr;
  }
  const float s = m_parts.scale();
  StoreData& data = m_parts.data();
  std::uint64_t bytes = 0;
  std::vector<std::string> ids;
  for (const std::string& id : visit.chosen) {
    if (const StoreInstalled* app = data.installed(id); app != nullptr) {
      ids.push_back(id);
      bytes += app->bytes;
    }
  }
  const std::optional<std::uint64_t> own = data.ownFiles(ids);
  if (!visit.keepFiles) {
    bytes += own.value_or(0);
  }
  const float radius = Style::scaledRadius(Tokens::radiusR12, s);
  auto card = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP16 * s, .fill = colorSpecFromRole(ColorRole::Popover),
                       .radius = radius, .height = 56.0F * s});
  card->setPadding(0.0F, Tokens::spaceP12 * s, 0.0F, Tokens::spaceP20 * s);
  auto words = m_parts.text(i18n::trp("store.yours.chosen", static_cast<long>(ids.size()), "size", formatFileSize(bytes)),
                            Tokens::typeBody.size, ColorRole::Label1);
  words->setFontWeight(FontWeight::Medium);
  words->setMinWidth(180.0F * s);
  card->addChild(std::move(words));
  auto keep = ui::row({.align = FlexAlign::Center});
  keep->addChild(ui::checkbox({.checked = visit.keepFiles, .scale = s, .onChange = [this, &visit](bool on) {
    visit.keepFiles = on;
    m_actions.rebuild();
  }}));
  keep->addChild(m_parts.text(own.value_or(0) > 0 ? i18n::tr("store.yours.keep-files-size", "size", formatFileSize(*own))
                                                  : tr("keep-files"),
                              Tokens::typeBody.size, ColorRole::Label1));
  card->addChild(std::move(keep));
  card->addChild(ui::button({.text = i18n::tr("store.remove"), .fontSize = Tokens::typeBody.size * s, .controlHeight = Tokens::sizeControlM * s,
                             .variant = ButtonVariant::Destructive, .minWidth = 84.0F * s,
                             .onClick = [this, &visit, ids] {
                               const bool ownFiles = !visit.keepFiles;
                               visit.chosen.clear();
                               visit.keepFiles = true;
                               m_actions.remove(ids, ownFiles);
                             },
                             .configure = [](Button& b) { b.setTabStop(true); }}));
  card->layout(m_parts.renderer());
  const float w = card->width();
  const float h = card->height();
  auto shadow = ui::box({.fill = colorSpecFromRole(ColorRole::Shadow, isResolvedLightTheme() ? Tokens::elevationE3.keyLight
                                                                                             : Tokens::elevationE3.keyDark),
                         .radius = radius});
  shadow->setShadow(Tokens::elevationE3.keyBlur * s, Tokens::elevationE3.keyY * s);
  shadow->setFrameSize(w, h);
  shadow->setPosition(0.0F, Tokens::elevationE3.keyY * s);
  auto bar = ui::node({.participatesInLayout = false});
  bar->addChild(std::move(shadow));
  bar->addChild(std::move(card));
  bar->setFrameSize(w, h);
  bar->setPosition(std::round((width - w) / 2.0F), std::round(height - h - Tokens::spaceP24 * s));
  bar->setZIndex(20);
  return bar;
}

void StorePages::listed(Flex& page, const StoreVisit& visit, float width) {
  const float s = m_parts.scale();
  StoreData& data = m_parts.data();
  std::vector<std::string> ids;
  for (const auto& [id, name] : visit.listed) {
    ids.push_back(id);
  }
  const StoreData::List& known = data.listed(ids);
  std::vector<std::string> fresh;
  for (const StoreApp& app : known.apps) {
    if (data.installed(app.id) == nullptr) {
      fresh.push_back(app.id);
    }
  }
  std::string missing;
  for (const auto& [id, name] : visit.listed) {
    if (!known.loading && std::ranges::none_of(known.apps, [&](const StoreApp& app) { return app.id == id; })) {
      missing += (missing.empty() ? "" : ", ") + name;
    }
  }
  auto head = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP16 * s, .minWidth = width});
  auto words = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s, .flexGrow = 1.0F});
  words->addChild(m_parts.strong(tr("listed"), Tokens::typeLarge.size));
  const std::size_t here = known.apps.size() - fresh.size();
  std::string note = i18n::trp("store.yours.listed-count", static_cast<long>(visit.listed.size()));
  if (here > 0) {
    note += " " + i18n::trp("store.yours.listed-here", static_cast<long>(here));
  }
  words->addChild(m_parts.text(note, Tokens::typeBody.size, ColorRole::Label2, 2));
  head->addChild(std::move(words));
  if (!fresh.empty()) {
    auto all = ui::button({.text = i18n::trp("store.yours.install-all", static_cast<long>(fresh.size())), .fontSize = Tokens::typeBody.size * s,
                           .variant = ButtonVariant::Primary, .minWidth = 168.0F * s, .radius = Tokens::sizeControlL * s / 2.0F,
                           .onClick = [&data, fresh] {
                             for (const std::string& id : fresh) {
                               if (!data.state(id).busy()) {
                                 data.install(id);
                               }
                             }
                           }});
    all->setControlHeight(Tokens::sizeControlL * s); // a variant brings its own
    all->setTabStop(true);
    m_parts.watch([&data, fresh, b = all.get()] {
      b->setEnabled(!std::ranges::all_of(fresh, [&](const std::string& id) { return data.state(id).busy(); }));
    });
    head->addChild(std::move(all));
  }
  page.addChild(std::move(head));
  rows(page, known.apps, known.apps.size(), width);
  if (!missing.empty()) {
    page.addChild(m_parts.text(i18n::tr("store.yours.missing", "names", missing), Tokens::typeBody.size, ColorRole::Label2, 6));
  }
}
