// The page of updates (StorePages): every app by itself, so one that fails or asks for more never stops the rest.
#include "dbus/andromeda/app_access.h"
#include "dbus/andromeda/software_update_service.h"
#include "i18n/i18n.h"
#include "store_pages.h"
#include "store_words.h"
#include "ui/builders.h"
#include "ui/files/file_format.h"
#include "ui/style.h"

#include <algorithm>
#include <chrono>
#include <format>

namespace {

  using Kind = StoreData::State::Kind;
  constexpr std::size_t kLately = 8;
  constexpr float kBar = 160.0F;
  constexpr float kAmount = 112.0F;

  std::string tr(std::string_view key) { return i18n::tr("store.updates." + std::string(key)); }

  std::string named(const std::string& name, const std::string& version, const std::string& other) {
    return version.empty() || version == other ? name : name + " " + version;
  }

  // The first thing that changed; a list's mark says nothing on a line of its own.
  std::string firstOf(const std::vector<std::string>& news) {
    constexpr std::string_view kMark = "• ";
    const auto item = std::ranges::find_if(news, [&](const std::string& line) { return line.starts_with(kMark); });
    // "What's new:" before a list is a heading.
    const bool heading = !news.empty() && news.front().ends_with(':') && item != news.end();
    const std::string line = news.empty() ? std::string() : heading ? *item : news.front();
    return line.starts_with(kMark) ? line.substr(kMark.size()) : line;
  }

  bool isSystem(const SoftwareUpdate& update) { return update.group == "system" || update.group == "andromeda"; }

} // namespace

std::unique_ptr<Node> StorePages::smallButton(const std::string& text, std::function<void()> onClick, const char* glyph) {
  const float s = m_parts.scale();
  auto button = ui::button({.text = text, .fontSize = Tokens::typeBody.size * s, .controlHeight = Tokens::sizeControlM * s, .minWidth = 84.0F * s,
                            .onClick = std::move(onClick), .configure = [](Button& b) { b.setTabStop(true); }});
  if (glyph != nullptr) {
    button->setGlyph(glyph);
    button->setGlyphSize(Tokens::sizeSymbolInline * s);
  }
  return button;
}

std::unique_ptr<Node> StorePages::symbol(const std::string& glyph, ColorRole color) {
  const float side = Tokens::sizeControlL * m_parts.scale();
  auto box = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .fill = colorSpecFromRole(ColorRole::Fill2),
                      .radius = Style::scaledRadius(Tokens::radiusR8, m_parts.scale()), .width = side, .height = side});
  box->addChild(ui::glyph({.glyph = glyph, .glyphSize = side / 2.0F, .color = colorSpecFromRole(color)}));
  return box;
}

std::unique_ptr<Flex> StorePages::updateRow(UpdateRow about) {
  const float s = m_parts.scale();
  auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s, .paddingV = Tokens::spaceP8 * s,
                      .minHeight = Tokens::spaceP64 * s});
  row->addChild(std::move(about.art));
  auto words = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP2 * s, .flexGrow = 1.0F});
  words->addChild(m_parts.strong(about.name, Tokens::typeHeadline.size));
  Label* text = static_cast<Label*>(words->addChild(m_parts.text(about.text, Tokens::typeFootnote.size, ColorRole::Label2)));
  // Something to decide about is never cut short.
  text->setMaxLines(about.warns ? 0 : m_narrow ? 2 : 1);
  row->addChild(std::move(words));

  // The end of the row: one of these three shows.
  auto rest = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
  if (!about.size.empty() && (!m_narrow || about.buttons.size() < 2)) {
    auto size = m_parts.text(about.size, Tokens::typeBody.size, ColorRole::Label2);
    auto held = ui::row({.align = FlexAlign::Center});
    held->setPadding(0.0F, Tokens::spaceP4 * s, 0.0F, 0.0F);
    held->addChild(std::move(size));
    rest->addChild(std::move(held));
  }
  for (auto& button : about.buttons) {
    rest->addChild(std::move(button));
  }
  Flex* buttons = static_cast<Flex*>(row->addChild(std::move(rest)));

  auto run = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s});
  ProgressBar* bar = static_cast<ProgressBar*>(
      run->addChild(ui::progressBar({.radius = 2.0F * s, .width = kBar * s, .height = Tokens::spaceP4 * s}))
  );
  Label* amount = static_cast<Label*>(run->addChild(m_parts.text({}, Tokens::typeBody.size, ColorRole::Label2)));
  // One width, so the bars of all rows stand in line.
  amount->setMinWidth(kAmount * s);
  amount->setTextAlign(TextAlign::End);
  if (about.cancel) {
    const float side = Tokens::sizeControlM * s;
    run->addChild(ui::button({.glyph = std::string("x"), .glyphSize = Tokens::sizeSymbolInline * s, .controlHeight = side,
                              .tooltip = i18n::tr("store.cancel"), .radius = side / 2.0F, .width = side, .height = side,
                              .onClick = about.cancel, .configure = [](Button& b) { b.setTabStop(true); }}));
  }
  Flex* running = static_cast<Flex*>(row->addChild(std::move(run)));

  auto over = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
  over->addChild(ui::glyph({.glyph = std::string("circle-check"), .glyphSize = Tokens::sizeSymbol * s,
                            .color = colorSpecFromRole(ColorRole::Success)}));
  over->addChild(m_parts.text(tr("done"), Tokens::typeBody.size, ColorRole::Label2));
  Flex* ended = static_cast<Flex*>(row->addChild(std::move(over)));

  auto again = ui::row({.align = FlexAlign::Center});
  if (about.again) {
    again->addChild(smallButton(i18n::tr("store.again"), about.again));
  }
  Flex* retry = static_cast<Flex*>(row->addChild(std::move(again)));

  m_parts.watch([=, rest = about.text, state = about.state, warns = about.warns, done = about.done, percent = about.percent] {
    const StoreData::State now = state ? state() : StoreData::State{};
    const bool ok = done || now.kind == Kind::Installed;
    const bool failed = !ok && now.kind == Kind::Failed;
    buttons->setVisible(!ok && !failed && !now.busy());
    running->setVisible(!ok && now.busy());
    ended->setVisible(ok);
    retry->setVisible(failed);
    bar->setProgress(now.progress());
    amount->setText(percent ? std::format("{}%", now.done)
                    : now.kind == Kind::Installing && now.total > 0
                        ? i18n::tr("store.done-of", "done", formatFileSize(now.done), "total", formatFileSize(now.total))
                        : i18n::tr("store.waiting"));
    text->setText(failed ? i18n::tr("store.updates.failed", "reason", store_words::failure(now.reason)) : rest);
    text->setColor(colorSpecFromRole(failed ? ColorRole::DangerText : warns ? ColorRole::Label1 : ColorRole::Label2));
  });
  return row;
}

std::unique_ptr<Flex> StorePages::appUpdate(const StoreUpdate& update, bool done) {
  StoreData& data = m_parts.data();
  const std::string& id = update.app.id;
  const std::string news = firstOf(update.news);
  const bool same = update.app.version.empty() || update.app.version == update.here;
  const bool asks = !update.wants.empty() && !done;
  std::string text = asks ? i18n::tr("store.updates.wants", "what", app_access::all(update.wants))
      : update.kept       ? i18n::tr("store.updates.kept", "version", update.here)
      : update.open       ? tr(StoreData::android(id) ? "open-android" : "open")
      : same              ? tr("same-version")
      : !news.empty()     ? news
                          : i18n::tr("store.updates.from", "version", update.here);
  std::vector<std::unique_ptr<Node>> buttons;
  const auto start = [&data, id, accepted = update.wants] { data.startUpdate(id, accepted); };
  if (!update.kept && !update.wants.empty()) {
    buttons.push_back(smallButton(update.here.empty() || same ? tr("keep-plain") : i18n::tr("store.updates.keep", "version", update.here),
                                  [&data, id] { data.keep(id, true); }));
  }
  buttons.push_back(smallButton(update.wants.empty() ? tr("update") : tr("allow"), start));
  auto art = ui::column({.align = FlexAlign::Stretch, .onClick = [this, id] { m_parts.actions().show(id); }});
  art->addChild(m_parts.icon(update.app, Tokens::sizeControlL));
  return updateRow({.art = std::move(art),
                    .name = named(update.app.name, update.app.version, update.here),
                    .text = std::move(text),
                    .size = update.downloadBytes > 0 ? formatFileSize(update.downloadBytes) : std::string(),
                    .buttons = std::move(buttons),
                    .state = [&data, id] { return data.updateState(id); },
                    .again = [&data, id] { data.retryUpdate(id); },
                    .cancel = [&data, id] { data.cancelUpdate(id); },
                    .warns = asks,
                    .done = done});
}

std::unique_ptr<Flex> StorePages::lately(const StoreUpdated& app) {
  StoreData& data = m_parts.data();
  const std::string& id = app.app.id;
  const auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  const std::string when = store_words::ago(app.at, now);
  const std::string news = firstOf(app.news);
  const bool named = !app.before.empty() && app.before != app.app.version;
  std::vector<std::unique_ptr<Node>> buttons;
  if (app.back) {
    buttons.push_back(smallButton(named ? i18n::tr("store.updates.back-to", "version", app.before) : tr("back"),
                                  [this, app] { m_actions.goBack(app); }, "history"));
  }
  auto art = ui::column({.align = FlexAlign::Stretch, .onClick = [this, id] { m_parts.actions().show(id); }});
  art->addChild(m_parts.icon(app.app, Tokens::sizeControlL));
  return updateRow({.art = std::move(art),
                    .name = ::named(app.app.name, app.app.version, {}),
                    .text = news.empty() ? when : i18n::tr("store.updates.when-and-news", "when", when, "news", news),
                    .buttons = std::move(buttons),
                    .state = [&data, id] {
                      // The update that brought it here is what the row is about, not a state of it.
                      const StoreData::State state = data.updateState(id);
                      return state.kind == Kind::Installed ? StoreData::State{} : state;
                    },
                    .again = [this, app] { m_actions.goBack(app); },
                    .cancel = [&data, id] { data.cancelUpdate(id); }});
}

// Beside the updates that wait: one does not hide the other.
std::unique_ptr<Flex> StorePages::systemRestart() {
  SoftwareUpdateService* service = m_actions.system();
  if (service == nullptr || !service->restartNeeded() || service->runState() == SoftwareUpdateService::RunState::Running) {
    return nullptr;
  }
  UpdateRow row{
      .art = symbol("refresh"), .name = i18n::tr("settings.update.restart-needed"), .text = service->restartReason()
  };
  row.buttons.push_back(smallButton(tr("settings"), m_actions.openUpdateSettings));
  return updateRow(std::move(row));
}

std::unique_ptr<Flex> StorePages::systemUpdate() {
  using Run = SoftwareUpdateService::RunState;
  SoftwareUpdateService* service = m_actions.system();
  if (service == nullptr || !service->available()) {
    return nullptr;
  }
  std::size_t count = 0;
  std::uint64_t bytes = 0;
  for (const SoftwareUpdate& update : service->updates()) {
    if (isSystem(update)) {
      ++count;
      bytes += update.sizeBytes;
    }
  }
  UpdateRow row{.art = symbol("device-desktop"), .name = tr("system")};
  const auto settings = [this, &row] { row.buttons.push_back(smallButton(tr("settings"), m_actions.openUpdateSettings)); };
  const std::string packages = i18n::trp("store.updates.packages", static_cast<long>(count));
  if (service->runState() == Run::Running) {
    const std::string stage = service->stage().empty() ? i18n::tr("settings.update.preparing")
                                                       : i18n::tr("settings.update.stage." + service->stage());
    row.text = service->stagePackage().empty() ? stage : stage + " " + service->stagePackage();
    row.state = [percent = service->percent()] {
      return StoreData::State{.kind = Kind::Installing, .done = static_cast<std::uint64_t>(percent), .total = 100};
    };
    row.percent = true;
  } else if (service->runState() == Run::NeedsChoice || service->runState() == Run::Failed) {
    row.text = tr(service->runState() == Run::Failed ? "system-failed" : "system-asks");
    row.warns = true;
    settings();
  } else if (count == 0) {
    return nullptr;
  } else if (service->newsBlocksSystem() || !service->canInstall()) {
    row.text = service->newsBlocksSystem() ? i18n::tr("store.updates.system-news", "packages", packages) : packages;
    settings();
  } else if (service->tonight()) {
    row.text = i18n::tr("store.updates.system-tonight", "packages", packages);
    row.buttons.push_back(smallButton(tr("not-tonight"), [service] { service->scheduleTonight(false); }));
  } else {
    row.text = i18n::tr("store.updates.system-note", "packages", packages);
    row.size = bytes > 0 ? formatFileSize(bytes) : std::string();
    row.buttons.push_back(smallButton(tr("tonight"), [service] { service->scheduleTonight(true); }));
    row.buttons.push_back(smallButton(tr("update"), [service] { service->upgradeSystem(); }));
  }
  return updateRow(std::move(row));
}

void StorePages::updates(Flex& page, float width) {
  const float s = m_parts.scale();
  StoreData& data = m_parts.data();
  const StoreData::Updates& found = data.updates();
  m_narrow = width < 640.0F * s;

  // Rows on one plate with lines between them.
  struct Plate {
    std::unique_ptr<Flex> box;
    std::size_t rows = 0;
  };
  const auto put = [&](Plate& plate, std::unique_ptr<Flex> row) {
    if (row == nullptr) {
      return;
    }
    if (plate.rows++ == 0) {
      plate.box = m_parts.plate();
      plate.box->setPadding(Tokens::spaceP4 * s, Tokens::spaceP16 * s);
      plate.box->setMinWidth(width);
    } else {
      plate.box->addChild(line());
    }
    plate.box->addChild(std::move(row));
  };
  Plate ready;
  Plate kept;
  std::vector<std::string> plain; // what Update all takes
  std::uint64_t bytes = 0;
  std::size_t asking = 0;
  for (const StoreData::Update& row : found.apps) {
    put(row.about.kept && !row.done ? kept : ready, appUpdate(row.about, row.done));
    if (row.done || row.about.kept) {
      continue;
    }
    if (row.about.wants.empty()) {
      plain.push_back(row.about.app.id);
      bytes += row.about.downloadBytes;
    } else {
      ++asking;
    }
  }
  if (found.sharedParts > 0) {
    std::vector<std::unique_ptr<Node>> buttons;
    buttons.push_back(smallButton(tr("update"), [&data] { data.startUpdate(""); }));
    put(ready, updateRow({.art = symbol("packages"), .name = tr("shared"),
                           .text = i18n::trp("store.updates.shared-note", static_cast<long>(found.sharedParts)),
                           .size = formatFileSize(found.sharedBytes), .buttons = std::move(buttons),
                           .state = [&data] { return data.updateState(""); }, .again = [&data] { data.startUpdate(""); },
                           .cancel = [&data] { data.cancelUpdate(""); }, .done = found.sharedDone}));
    if (!found.sharedDone) {
      plain.emplace_back();
      bytes += found.sharedBytes;
    }
  }
  Plate system;
  put(system, systemRestart());
  put(system, systemUpdate());

  const std::size_t waiting = plain.size() + asking;
  std::string note = found.loading ? tr("looking")
      : waiting == 0               ? (ready.rows == 0 ? std::string() : tr("all-done"))
                                   : i18n::trp("store.updates.ready", static_cast<long>(waiting));
  if (asking > 0) {
    note += " " + i18n::trp("store.updates.asking", static_cast<long>(asking));
  }
  auto head = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP16 * s, .minWidth = width});
  auto words = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s, .flexGrow = 1.0F});
  words->addChild(m_parts.strong(tr("title"), Tokens::typeLarge.size));
  words->addChild(m_parts.text(note, Tokens::typeBody.size, ColorRole::Label2, 2));
  head->addChild(std::move(words));
  if (!plain.empty()) {
    auto all = ui::button({.text = i18n::tr("store.updates.all", "size", formatFileSize(bytes)), .fontSize = Tokens::typeBody.size * s,
                           .controlHeight = Tokens::sizeControlL * s, .variant = ButtonVariant::Primary, .minWidth = 168.0F * s,
                           .radius = Tokens::sizeControlL * s / 2.0F,
                           .onClick = [&data, plain] {
                             for (const std::string& id : plain) {
                               if (!data.updateState(id).busy()) {
                                 data.startUpdate(id);
                               }
                             }
                           }});
    all->setControlHeight(Tokens::sizeControlL * s); // a variant brings its own
    all->setTabStop(true);
    m_parts.watch([&data, plain, b = all.get()] {
      b->setEnabled(!std::ranges::all_of(plain, [&](const std::string& id) { return data.updateState(id).busy(); }));
    });
    head->addChild(std::move(all));
  } else if (!found.loading) {
    head->addChild(smallButton(tr("check"), [&data] { data.askUpdates(); }));
  }
  page.addChild(std::move(head));

  if (!found.reason.empty()) {
    Plate box;
    UpdateRow row{.art = symbol("cloud-off"), .name = tr("unknown"), .text = store_words::failure(found.reason)};
    row.buttons.push_back(smallButton(i18n::tr("store.again"), [&data] { data.askUpdates(); }));
    put(box, updateRow(std::move(row)));
    page.addChild(std::move(box.box));
  } else if (!found.loading && ready.rows == 0 && system.rows == 0) {
    Plate box;
    put(box, updateRow({.art = symbol("circle-check", ColorRole::Success), .name = tr("none"), .text = tr("none-note")}));
    page.addChild(std::move(box.box));
  }
  if (ready.rows > 0) {
    page.addChild(std::move(ready.box));
  }
  if (system.rows > 0) {
    page.addChild(std::move(system.box));
  }
  const auto group = [&](const std::string& title, const std::string& text, Plate rows) {
    if (rows.rows == 0) {
      return;
    }
    auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s});
    box->addChild(m_parts.heading(title, text));
    box->addChild(std::move(rows.box));
    page.addChild(std::move(box));
  };
  group(tr("kept-title"), tr("kept-note"), std::move(kept));
  Plate past;
  std::size_t shown = 0;
  for (const StoreUpdated& app : found.lately) {
    // One that was just updated still stands above, where it was.
    if (shown < kLately && data.update(app.app.id) == nullptr) {
      put(past, lately(app));
      ++shown;
    }
  }
  group(tr("lately"), tr("lately-note"), std::move(past));
}
