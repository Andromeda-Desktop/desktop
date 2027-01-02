#include "store_window.h"

#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "core/log.h"
#include "core/text_clipboard.h"
#include "dbus/andromeda/software_update_service.h"
#include "dbus/system_bus.h"
#include "dbus/system_bus_poll_source.h"
#include "desktop_file.h"
#include "file_window.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "protocols/async_file_writer.h"
#include "store_sidebar.h"
#include "store_words.h"
#include "system/launch_context.h"
#include "tokens/sidebar.h"
#include "ui/builders.h"
#include "ui/controls/alert.h"
#include "util/string_utils.h"

#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>

namespace {

  constexpr Logger kLog("app-store");
  using Page = StoreRoute::Page;
  // The list follows the typing, not each letter of it.
  constexpr auto kSearchDelay = std::chrono::milliseconds(120);
  // The service answers a page's questions one by one; one rebuild takes all that came in this long.
  constexpr auto kGather = std::chrono::milliseconds(50);

  std::string tr(std::string_view key) { return i18n::tr("store." + std::string(key)); }

  constexpr std::array kSymbols{
      std::pair{"create", "brush"}, std::pair{"work", "briefcase"}, std::pair{"talk", "message-circle"},
      std::pair{"play", "device-gamepad-2"}, std::pair{"learn", "school"}, std::pair{"build", "code"},
      std::pair{"tools", "tools"},
  };

} // namespace

StoreWindow::StoreWindow() : DeskApp({.id = kAppId, .name = "App Store"}) {
  i18n::Service::instance().addDomain("store", ANDROMEDA_TRANSLATIONS_DIR);
  m_visits.push_back(std::make_unique<StoreVisit>());
}

StoreWindow::~StoreWindow() {
  destroyWindows();
  if (m_systemSource != nullptr) {
    loop().removeSource(m_systemSource.get());
  }
}

void StoreWindow::startup() {
  if (bus() == nullptr) {
    throw std::runtime_error("the app store needs the session bus");
  }
  const auto open = [this] { return m_window != nullptr; };
  commands().add({.id = "go.back", .label = tr("command.back"), .group = "Go",
                  .shortcut = KeyChord{.sym = XKB_KEY_Left, .modifiers = KeyMod::Alt},
                  .enabled = [this] { return m_window != nullptr && m_at > 0; }, .run = [this] { step(-1); }});
  commands().add({.id = "go.forward", .label = tr("command.forward"), .group = "Go",
                  .shortcut = KeyChord{.sym = XKB_KEY_Right, .modifiers = KeyMod::Alt},
                  .enabled = [this] { return m_window != nullptr && m_at + 1 < m_visits.size(); }, .run = [this] { step(1); }});
  commands().add({.id = "go.home", .label = tr("home.title"), .group = "Go",
                  .shortcut = KeyChord{.sym = XKB_KEY_Home, .modifiers = KeyMod::Alt},
                  .enabled = open, .run = [this] { go({}); }});
  commands().add({.id = "edit.find", .label = tr("command.find"), .group = "Edit",
                  .shortcut = KeyChord{.sym = XKB_KEY_f, .modifiers = KeyMod::Ctrl}, .enabled = open, .run = [this] { focusSearch(); }});
  commands().add({.id = "view.toggle-sidebar", .label = i18n::tr("desk.window.sidebar"), .group = "View",
                  .shortcut = KeyChord{.sym = XKB_KEY_F9, .modifiers = 0}, .enabled = open, .run = [this] { m_window->toggleSidebar(); }});
}

void StoreWindow::prepare() {
  if (m_data != nullptr) {
    return;
  }
  m_data = std::make_unique<StoreData>(*bus(), StoreData::Callbacks{
      .changed = [this] {
        rebuildSoon();
        if (m_window != nullptr && m_window->popoverOpen()) {
          m_window->refreshPopover();
        }
      },
      .answered = [this](const std::string& answer) { answered(answer); },
      .jobs = [this] {
        if (m_window != nullptr) {
          m_parts->refresh();
          m_window->invalidate();
        }
      },
      .stayed = [this](const std::string& name, bool failed) {
        if (m_window == nullptr) {
          return;
        }
        if (failed) {
          showToast(i18n::tr("store.yours.stayed", "name", name));
        } else {
          m_toast->hide();
        }
      },
      .stayAlive = [this] { return std::make_shared<Lease>(lease()); },
  });
  m_parts = std::make_unique<StoreParts>(*m_data, StoreParts::Actions{
      .show = [this](const std::string& id) { go({.page = Page::App, .about = id}); },
      .compare = [this](const std::string& task) { go({.page = Page::Compare, .about = task}); },
      .launch = [this](const std::string& id) { launch(id); },
  });
  m_pages = std::make_unique<StorePages>(*m_parts, StorePages::Actions{
      .go = [this](StoreRoute route) { go(std::move(route)); },
      .search = [this](const std::string& text) { searchFor(text); },
      .rebuild = [this] { rebuild(); },
      .openLink = [this](const std::string& address) { openLink(address); },
      .remove = [this](const std::vector<std::string>& ids, bool ownFiles) { remove(ids, ownFiles); },
      .saveApps = [this] { saveApps(); },
      .bringApps = [this] { bringApps(); },
      .pasteCatalogue = [this] {
        if (TextClipboard* clipboard = Input::textClipboard(); clipboard != nullptr) {
          clipboard->requestClipboardText([this, alive = m_window->aliveToken()](std::optional<std::string> text) {
            if (!alive.expired()) {
              m_data->addCatalogue(text.value_or(std::string()));
            }
          });
        }
      },
      .goBack = [this](const StoreUpdated& app) { askGoBack(app); },
      .pickSource = [this](const StoreApp& app, Node& button) { pickSource(app, button); },
      .write = [this](const StoreApp& app) { writeReview(app); },
      .takeBack = [this](const std::string& id) { takeBackReview(id); },
      .system = [this] { return systemUpdates(); },
      .openUpdateSettings = [] { openSettings("software-update"); },
      .openAndroidSettings = [] { openSettings("android"); },
      .inPlace = [this](const std::function<void()>& change) {
        m_window->updateInPlace([&change](Renderer& /*renderer*/) { change(); });
      },
  });
}

// The store's own window, whatever windows of files are open.
void StoreWindow::activate(const std::string& activationToken) {
  if (m_window == nullptr && !createWindow().open()) {
    closeWindow(*m_window);
    return;
  }
  m_window->activate(activationToken);
}

AppWindow& StoreWindow::createWindow() {
  prepare();
  AppWindow& window = addWindow({
      .appId = kAppId,
      .title = info().name,
      .width = 1240,
      .height = 820,
      .minWidth = 640,
      .minHeight = 480,
      .navigation = true,
      .sidebarWidth = Tokens::componentSidebarWidth,
      .material = AppWindow::Material::Glass,
      .contentCard = true,
      .sidebarToggle = true,
      .contentFollowsSize = true,
  });
  m_window = &window;
  window.setSidebarBuilder([this](Renderer&, float width, float) { return buildSidebar(width); });
  window.setTitleSlotBuilder([this] { return buildSearch(); });
  window.setContentBuilder([this](Renderer& renderer, float width, float height) {
    m_parts->begin(renderer, m_window->uiScale());
    m_data->startPage();
    auto content = m_pages->build(visit(), width, height, &m_field);
    m_toast->attach(*content, renderer, m_window->uiScale(), width, height);
    return content;
  });
  m_toast = std::make_unique<WindowToast>(window.animations(), [this] { m_window->invalidate(); }, [this] { syncToast(); });
  window.setKeyHandler([this](const KeyboardEvent& event) {
    return m_sidebar != nullptr && m_window->input().focusedArea() == m_sidebar->focusArea() && m_sidebar->onKey(event);
  });
  window.setLayoutCallback([this] {
    if (m_field != nullptr && std::exchange(m_wantsSearchFocus, false)) {
      m_window->input().setFocus(m_field->inputArea());
    }
    m_pages->lookAhead();
  });
  return window;
}

void StoreWindow::windowClosed(AppWindow& window) {
  if (&window == m_window) {
    m_window = nullptr;
    m_field = nullptr;
    m_sidebar = nullptr;
    m_gather.stop();
    m_toastTimer.stop();
    m_toast.reset();
    m_parts->drop();
    return;
  }
  // Its install goes on in the service; the window has nothing more to say about it.
  std::erase_if(m_files, [&window](const std::unique_ptr<FileWindow>& file) { return file->window() == &window; });
}

void StoreWindow::openFile(const std::string& path, const std::string& activationToken) {
  const auto known = std::ranges::find(m_files, path, [](const auto& file) { return file->path(); });
  if (known != m_files.end()) {
    (*known)->again();
    (*known)->raise(activationToken);
    return;
  }
  m_files.push_back(std::make_unique<FileWindow>(*this, path, senderAppName(*bus(), openSender()), FileWindow::Actions{
      .yours = [this] { action("your-apps", {}, {}); },
      .launch = [this](const std::string& launch, AppWindow& from) { return start(launch, from); },
      .settings = [](const char* page) { openSettings(page); },
  }));
  m_files.back()->raise(activationToken);
}

void StoreWindow::open(const std::vector<std::string>& uris, const std::string& activationToken) {
  bool store = false;
  for (const std::string& uri : uris) {
    if (const auto path = store_words::pathOf(uri)) {
      openFile(*path, activationToken);
      continue;
    }
    store = true;
    if (const auto id = store_words::appOf(uri)) {
      prepare();
      m_data->find(*id, [this](const std::string& app) { go({.page = Page::App, .about = app}); });
    } else {
      kLog.warn("not an app's address: {}", uri);
    }
  }
  if (store) {
    activate(activationToken);
  }
}

void StoreWindow::action(
    const std::string& name, const std::vector<std::string>& parameter, const std::string& activationToken
) {
  prepare();
  if (name == "search") {
    m_typed = parameter.empty() ? std::string() : parameter.front();
    showSearch();
    m_wantsSearchFocus = true;
    activate(activationToken);
    return;
  }
  if (name == "your-apps") {
    m_data->askUse();
    go({.page = Page::Yours});
    activate(activationToken);
    return;
  }
  if (name == "sets") {
    go({.page = Page::Sets});
    activate(activationToken);
    return;
  }
  if (name == "origins") {
    go({.page = Page::Origins});
    activate(activationToken);
    return;
  }
  if (name == "updates") {
    go({.page = Page::Updates});
    activate(activationToken);
    return;
  }
  DeskApp::action(name, parameter, activationToken);
}

void StoreWindow::rebuild() {
  m_gather.stop(); // this one shows their answers too
  if (m_window != nullptr) {
    m_window->requestRebuild();
  }
}

void StoreWindow::rebuildSoon() {
  if (m_window != nullptr && !m_gather.active()) {
    m_gather.start(kGather, [this] { rebuild(); });
  }
}

void StoreWindow::answered(const std::string& answer) {
  if (m_window == nullptr) {
    return;
  }
  if (m_window->popoverOpen()) {
    m_window->refreshPopover();
  }
  if (m_parts->awaits(answer)) {
    m_window->updateInPlace([this, &answer](Renderer& /*renderer*/) { m_parts->answered(answer); });
  } else if (m_data->reads(answer)) {
    rebuildSoon();
  }
}

void StoreWindow::go(StoreRoute route) {
  if (visit().route == route) {
    return;
  }
  if (route.page != Page::Search) {
    m_searchDelay.stop();
    m_typed.clear();
  }
  if (visit().route.page == Page::Updates) {
    m_data->tidyUpdates();
  }
  // The visits ahead may still show until the rebuild: the pages on screen point into the current one only.
  m_visits.resize(m_at + 1);
  auto next = std::make_unique<StoreVisit>();
  next->route = std::move(route);
  m_visits.push_back(std::move(next));
  ++m_at;
  m_data->forgetFailures();
  rebuild();
}

void StoreWindow::step(int by) {
  const auto to = static_cast<std::ptrdiff_t>(m_at) + by;
  if (to < 0 || to >= std::ssize(m_visits)) {
    return;
  }
  if (visit().route.page == Page::Updates) {
    m_data->tidyUpdates();
  }
  m_at = static_cast<std::size_t>(to);
  m_searchDelay.stop();
  m_typed = visit().route.page == Page::Search ? visit().route.about : std::string();
  m_data->forgetFailures();
  rebuild();
}

void StoreWindow::searchFor(const std::string& text) {
  m_typed = text;
  m_searchDelay.start(kSearchDelay, [this] { showSearch(); });
}

void StoreWindow::showSearch() {
  const std::string text = StringUtils::trim(m_typed);
  const bool searching = visit().route.page == Page::Search;
  if (text.empty()) {
    if (searching) {
      m_wantsSearchFocus = true;
      step(-1);
    }
    return;
  }
  m_wantsSearchFocus = true;
  if (searching) {
    visit().route.about = text;
    visit().scroll = {};
    rebuild();
  } else {
    go({.page = Page::Search, .about = text});
  }
}

void StoreWindow::focusSearch() {
  if (m_window != nullptr && m_field != nullptr) {
    m_window->input().setFocus(m_field->inputArea());
    m_field->selectAll();
    m_window->invalidate();
  }
}

std::unique_ptr<Node> StoreWindow::buildSearch() {
  const float s = m_window->uiScale();
  m_field = nullptr;
  if (visit().route.page == Page::Home) {
    return ui::row({}); // Home has the field on the page, larger
  }
  auto box = ui::row({.align = FlexAlign::Center});
  auto capsule = ui::searchCapsule({
      .out = &m_field,
      .placeholder = tr("search.hint"),
      .keycap = tr("search.key"),
      .radius = Tokens::radiusR8, // as the path field of Files
      .scale = s,
      .value = m_typed,
      .flexGrow = 1.0F,
      .onChange = [this](const std::string& text) { searchFor(text); },
      .onKeyEvent = [this](std::uint32_t sym, std::uint32_t) {
        if (sym != XKB_KEY_Escape || m_typed.empty()) {
          return false;
        }
        m_typed.clear();
        DeferredCall::callLaterIfAlive(m_window->aliveToken(), [this] { showSearch(); });
        return true;
      },
  });
  capsule->setMaxWidth(520.0F * s);
  m_field->inputArea()->setTabFocusKey("store.search");
  box->addChild(std::move(capsule));
  return box;
}

std::string StoreWindow::section() {
  // An app stands under the page it was opened from.
  std::size_t at = m_at;
  while (at > 0 && (m_visits[at]->route.page == Page::App || m_visits[at]->route.page == Page::Reviews)) {
    --at;
  }
  const StoreRoute& route = m_visits[at]->route;
  switch (route.page) {
  case Page::Home:
    return "home";
  case Page::New:
    return "new";
  case Page::Updates:
    return "updates";
  case Page::Sets:
    return "sets";
  case Page::Origins:
    return "origins";
  case Page::Yours:
  case Page::Listed:
    return "yours";
  case Page::Place:
  case Page::All:
    return "place:" + route.about;
  case Page::Compare: {
    const StoreTask* task = m_data->task(route.about);
    return task != nullptr ? "place:" + task->place : std::string();
  }
  case Page::App:
  case Page::Reviews:
  case Page::Search:
    return {};
  }
  return {};
}

std::unique_ptr<Node> StoreWindow::buildSidebar(float width) {
  std::vector<StoreSidebar::Entry> entries{
      {.id = "home", .symbol = "home", .name = tr("home.title")},
      {.id = "new", .symbol = "sparkles", .name = tr("new.title")},
  };
  if (m_data->stock() == StoreData::Stock::Ready) {
    for (const auto& [place, count] : m_data->places()) {
      const auto symbol = std::ranges::find(kSymbols, place, &std::pair<const char*, const char*>::first);
      entries.push_back({.id = "place:" + place, .symbol = symbol != kSymbols.end() ? symbol->second : "apps",
                         .name = tr("place." + place), .count = store_words::grouped(count),
                         .group = entries.size() == 2 ? tr("sidebar.browse") : std::string()});
    }
  }
  const auto here = static_cast<std::uint32_t>(std::ranges::count_if(
      m_data->installed(), [this](const StoreInstalled& app) { return !m_data->leaving(app.app.id); }
  ));
  entries.push_back({.id = "yours", .symbol = "apps", .name = tr("yours.title"), .count = here > 0 ? store_words::grouped(here) : std::string(),
                     .group = tr("sidebar.computer")});
  const std::size_t ready = m_data->updatesReady();
  entries.push_back({.id = "updates", .symbol = "refresh", .name = tr("updates.title"),
                     .count = ready > 0 ? store_words::grouped(static_cast<std::uint32_t>(ready)) : std::string()});
  entries.push_back({.id = "sets", .symbol = "stack-2", .name = tr("sets.title")});
  entries.push_back({.id = "origins", .symbol = "world", .name = tr("origins.title")});
  auto sidebar = std::make_unique<StoreSidebar>(
      m_window->uiScale(), width, std::move(entries), section(), [this](const std::string& id) {
        if (id == "yours") {
          m_data->askUse(); // as it stands now
        }
        m_data->forgetOriginFailure();
        go(id == "home"      ? StoreRoute{}
           : id == "yours"   ? StoreRoute{.page = Page::Yours}
           : id == "new"     ? StoreRoute{.page = Page::New}
           : id == "updates" ? StoreRoute{.page = Page::Updates}
           : id == "sets"    ? StoreRoute{.page = Page::Sets}
           : id == "origins" ? StoreRoute{.page = Page::Origins}
                             : StoreRoute{.page = Page::Place, .about = id.substr(6)});
        m_window->sidebarChosen();
      }
  );
  m_sidebar = sidebar.get();
  return sidebar;
}

void StoreWindow::pickSource(const StoreApp& app, Node& button) {
  const std::size_t places = m_data->sources(app.id).size();
  m_window->openPopover(&button, StorePages::kPicker, StorePages::sourcePickerHeight(places), [this, app](float scale) {
    return m_pages->sourcePicker(app, scale, [this] {
      DeferredCall::callLaterIfAlive(m_window->aliveToken(), [this] {
        m_window->closePopover();
        rebuild();
      });
    });
  });
}

void StoreWindow::showNote(const std::string& title, const std::string& body) {
  m_window->presentAlert({.title = title, .body = body,
                          .buttons = {{.text = tr("ok"), .variant = ButtonVariant::Primary,
                                       .onClick = [this] { m_window->dismissSheet(); }}},
                          .scale = m_window->uiScale()},
                         [] {});
}

void StoreWindow::launch(const std::string& id) {
  if (m_window == nullptr) {
    return;
  }
  const StoreInstalled* here = m_data->installed(id);
  (void)start(here != nullptr ? here->launch : id, *m_window);
}

bool StoreWindow::start(const std::string& launch, AppWindow& from) {
  GDesktopAppInfo* app = desktopFile(launch);
  GError* error = nullptr;
  const auto mint = [&from](const std::string& appId) { return from.activationToken(appId); };
  const bool started = app != nullptr && app_launch::launchUris(G_APP_INFO(app), nullptr, mint, &error);
  if (!started) {
    kLog.warn("open {}: {}", launch, error != nullptr ? error->message : "it has no desktop file");
    from.presentAlert({.title = tr("open-failed"), .body = tr("open-failed-hint"),
                       .buttons = {{.text = tr("ok"), .variant = ButtonVariant::Primary, .onClick = [&from] { from.dismissSheet(); }}},
                       .scale = from.uiScale()},
                      [] {});
  }
  g_clear_error(&error);
  g_clear_object(&app);
  return started;
}

void StoreWindow::openLink(const std::string& address) {
  if (!address.starts_with("https://") && !address.starts_with("http://")) {
    return;
  }
  GError* error = nullptr;
  if (!app_launch::openUri(address, [this](const std::string& id) { return m_window->activationToken(id); }, &error)) {
    kLog.warn("open a link: {}", error != nullptr ? error->message : "?");
    g_clear_error(&error);
  }
}

void StoreWindow::remove(const std::vector<std::string>& ids, bool ownFiles) {
  const StoreInstalled* first = ids.empty() ? nullptr : m_data->installed(ids.front());
  if (first == nullptr) {
    return;
  }
  // Only what is this user's own waits for Undo; the others ask for the password first.
  std::vector<const StoreInstalled*> held;
  for (const std::string& id : ids) {
    if (const StoreInstalled* app = m_data->installed(id); app != nullptr && (app->source == "flathub" || (app->source == "file" && app->mine))) {
      held.push_back(app);
    }
  }
  if (held.empty()) {
    m_data->remove(ids, ownFiles);
    return;
  }
  const std::string end = ownFiles ? "too" : "stay";
  const std::size_t count = ownFiles ? held.size() : ids.size();
  const std::string& name = (ownFiles ? held.front() : first)->app.name;
  const std::string text = count == 1 ? i18n::tr("store.yours.removed-one-" + end, "name", name)
                                      : i18n::trp("store.yours.removed-" + end, static_cast<long>(count));
  m_data->remove(ids, ownFiles);
  // The service waits as long as the button is here.
  showToast(text, [this] { m_data->undoRemove(); }, StoreData::kUndo);
}

desk::FileChooser& StoreWindow::chooser() {
  if (m_chooser == nullptr) {
    m_chooser = std::make_unique<desk::FileChooser>(bus());
  }
  return *m_chooser;
}

void StoreWindow::saveApps() {
  std::vector<std::pair<std::string, std::string>> apps;
  for (const StoreInstalled& app : m_data->installed()) {
    if (!m_data->leaving(app.app.id)) {
      apps.emplace_back(app.app.id, app.app.name);
    }
  }
  m_window->exportHandle([this, apps = std::move(apps)](const std::string& parent) {
    chooser().saveFile(parent, tr("yours.save"), tr("yours.file-name"), [this, apps](std::optional<std::filesystem::path> file) {
      if (!file.has_value() || m_window == nullptr) {
        return;
      }
      const auto done = [this, count = static_cast<long>(apps.size())](bool written) {
        if (m_window != nullptr) {
          showToast(written ? i18n::trp("store.yours.saved", count) : tr("yours.save-failed"));
        }
      };
      andromeda::writeFileAsync(*file, store_words::appList(tr("yours.file-about"), apps), andromeda::writeSynced, done);
    });
  });
}

void StoreWindow::bringApps() {
  m_window->exportHandle([this](const std::string& parent) {
    chooser().openFile(parent, tr("yours.bring"), [this](std::optional<std::filesystem::path> file) {
      if (!file.has_value() || m_window == nullptr) {
        return;
      }
      // A list of apps is small; anything else is not worth reading to its end.
      constexpr std::size_t kMost = 256 * 1024;
      std::string text(kMost, '\0');
      std::ifstream in(*file, std::ios::binary);
      in.read(text.data(), static_cast<std::streamsize>(kMost));
      text.resize(static_cast<std::size_t>(std::max<std::streamsize>(in.gcount(), 0)));
      auto apps = store_words::readAppList(text);
      if (apps.empty()) {
        showToast(tr("yours.no-list"));
        return;
      }
      go({.page = Page::Listed, .about = file->string()});
      visit().listed = std::move(apps);
      rebuild();
    });
  });
}

void StoreWindow::showToast(const std::string& text, std::function<void()> undo, std::chrono::seconds time) {
  if (m_window == nullptr) {
    return;
  }
  m_toast->show(text, tr("yours.undo"), std::move(undo));
  m_toastTimer.start(std::chrono::duration_cast<std::chrono::milliseconds>(time), [this] { m_toast->hide(); });
  syncToast();
}

// Out of the current event: the button of the message it replaces may be what runs.
void StoreWindow::syncToast() {
  DeferredCall::callLaterIfAlive(m_window->aliveToken(), [this] {
    m_window->updateInPlace([this](Renderer& renderer) {
      const std::unique_ptr<Node> old = m_toast->sync(renderer);
      m_window->input().forgetDetached(); // while the old capsule still lives
    });
  });
}

void StoreWindow::askGoBack(const StoreUpdated& app) {
  const std::string before = app.before.empty() || app.before == app.app.version ? std::string() : app.before;
  m_window->presentAlert(
      {.title = before.empty() ? i18n::tr("store.updates.back-title-plain", "name", app.app.name)
                               : i18n::tr("store.updates.back-title", "name", app.app.name, "version", before),
       .body = tr("updates.back-body"),
       .buttons = {{.text = tr("cancel"), .onClick = [this] { m_window->dismissSheet(); }},
                   {.text = tr("updates.back"), .variant = ButtonVariant::Primary, .onClick = [this, id = app.app.id] {
                      m_window->dismissSheet();
                      m_data->goBack(id);
                    }}},
       .scale = m_window->uiScale()},
      [] {}
  );
}

void StoreWindow::writeReview(const StoreApp& app) {
  const auto draft = std::make_shared<StoreDraft>(StoreDraft{.app = app});
  const auto close = [this] { m_window->dismissSheet(); };
  const auto send = [this, draft] {
    draft->sending = true;
    rebuild();
    const StoreReview review{.stars = draft->stars, .title = draft->title, .text = draft->text, .name = draft->who};
    m_data->writeReview(draft->app.id, review, [this, draft](const std::string& reason) {
      draft->sending = false;
      if (m_window == nullptr) {
        return;
      }
      if (reason.empty()) {
        m_window->dismissSheet();
        showToast(tr("reviews.published"));
      } else {
        draft->failed = tr("reviews.failed");
      }
      rebuild();
    });
  };
  m_window->presentSheet([this, draft, send, close](float scale) {
    return m_pages->reviewForm(draft, scale, {.changed = [this] { m_window->invalidate(); }, .send = send, .cancel = close});
  }, close);
}

void StoreWindow::takeBackReview(const std::string& id) {
  const auto close = [this] { m_window->dismissSheet(); };
  m_window->presentAlert(
      {.title = tr("reviews.take-back-title"), .body = tr("reviews.take-back-body"),
       .buttons = {{.text = tr("cancel"), .onClick = close},
                   {.text = tr("reviews.take-back"), .variant = ButtonVariant::Primary, .onClick = [this, close, id] {
                      close();
                      m_data->takeBackReview(id, [this](const std::string& reason) {
                        showToast(tr(reason.empty() ? "reviews.taken-back" : "reviews.stays"));
                        rebuild();
                      });
                    }}},
       .scale = m_window->uiScale()},
      close
  );
}

SoftwareUpdateService* StoreWindow::systemUpdates() {
  if (m_systemUpdates != nullptr) {
    return m_systemUpdates.get();
  }
  try {
    m_systemBus = std::make_unique<SystemBus>();
    m_systemSource = std::make_unique<SystemBusPollSource>(*m_systemBus);
    loop().addSource(m_systemSource.get());
  } catch (const std::exception& e) {
    // The list still shows; installing then stays with Settings.
    kLog.warn("no system bus: {}", e.what());
    m_systemBus.reset();
  }
  m_systemUpdates = std::make_unique<SoftwareUpdateService>(*bus(), m_systemBus.get());
  m_systemUpdates->setChangeCallback([this] {
    if (visit().route.page == Page::Updates) {
      rebuild();
    }
  });
  m_systemUpdates->refresh();
  return m_systemUpdates.get();
}

void StoreWindow::openSettings(const char* page) {
  const gchar* argv[] = {"andromeda-shell", "msg", "settings-open", page, nullptr};
  GError* error = nullptr;
  if (!g_spawn_async(nullptr, const_cast<gchar**>(argv), nullptr, G_SPAWN_SEARCH_PATH, nullptr, nullptr, nullptr, &error)) {
    kLog.warn("open Settings: {}", error != nullptr ? error->message : "?");
    g_clear_error(&error);
  }
}
