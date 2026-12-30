// Apps to install as launcher results, over a store that answers when the test says so: which apps a plain search lists,
// an install from its first moment to the menu, its failures, and what the preview tells.
#include "i18n/i18n_service.h"
#include "launcher/store_provider.h"
#include "shell/island/island_queue.h"
#include "app/store_install_face.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "util/string_utils.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <set>
#include <thread>
#include <utility>
#include <vector>

namespace {

  struct FakeStore final : StoreService {
    using Done = std::function<void(std::vector<StoreApp>)>;
    std::vector<std::pair<std::string, Done>> searches;
    std::vector<std::string> offers;
    std::function<void(std::optional<StoreOffer>)> offered;
    std::vector<std::string> installs;
    Failed refused;
    std::vector<std::uint32_t> cancelled;
    std::vector<StoreJob> list;
    std::function<void()> onJobs;

    void search(const std::string& query, std::uint32_t, Done done) override { searches.emplace_back(query, std::move(done)); }
    void offer(const std::string& id, std::function<void(std::optional<StoreOffer>)> done) override {
      offers.push_back(id);
      offered = std::move(done);
    }
    void install(const std::string& id, Failed failed) override {
      installs.push_back(id);
      refused = std::move(failed);
    }
    void cancel(std::uint32_t job) override { cancelled.push_back(job); }
    const std::vector<StoreJob>& jobs() const override { return list; }
    void setJobsCallback(std::function<void()> callback) override { onJobs = std::move(callback); }
    StoreCatalogue state{.state = "ready", .apps = 9};
    int starts = 0;
    std::function<void(const StoreCatalogue&)> onCatalogue;
    void catalogue(std::function<void(std::optional<StoreCatalogue>)> done) override {
      ++starts;
      done(state);
    }
    void setCatalogueCallback(std::function<void(const StoreCatalogue&)> callback) override { onCatalogue = std::move(callback); }

    void setJobs(std::vector<StoreJob> jobs) {
      list = std::move(jobs);
      onJobs();
    }
  };

  const StoreApp kKrita{.id = "org.kde.krita", .name = "Krita", .summary = "Paint", .developer = "Krita Foundation",
                        .verified = true, .icon = "/icons/krita.png", .insteadOf = {}};
  const StoreApp kGimp{.id = "org.gimp.GIMP", .name = "GIMP", .summary = "Edit photos", .developer = "The GIMP team",
                       .verified = false, .icon = {}, .insteadOf = {}};

  StoreApp named(std::string id, std::string name) { return {.id = std::move(id), .name = std::move(name)}; }
  StoreApp insteadOf(StoreApp app, std::string program) {
    app.insteadOf = std::move(program);
    return app;
  }

  struct Fixture {
    FakeStore* store = nullptr;
    std::set<std::string> menu;
    std::set<std::string> names;
    std::optional<bool> allowed;
    std::vector<std::string> opened;
    std::vector<std::string> shown;
    bool window = false;
    std::vector<std::pair<std::string, std::string>> ended;
    int refreshes = 0;
    int progress = 0;
    std::vector<std::string> controls;
    std::unique_ptr<StoreProvider> provider;

    explicit Fixture(std::optional<bool> answer = true) : allowed(answer) {
      auto fake = std::make_unique<FakeStore>();
      store = fake.get();
      provider = std::make_unique<StoreProvider>(
          std::move(fake),
          StoreProvider::Hooks{
              .allowed = [this] { return allowed; },
              .allow = [this](bool yes) { allowed = yes; },
              .starts = [this](const std::string& text) {
                return std::ranges::any_of(names, [&](const std::string& name) {
                  return StoreProvider::startsWord(StringUtils::foldForSearch(name), text);
                });
              },
              .installed = [this](const std::string& id) { return menu.contains(id); },
              .named = [this](const std::string& name) { return names.contains(name); },
              .open = [this](const std::string& id) { opened.push_back(id); },
              .hasWindow = [this] { return window; },
              .show = [this](const std::string& id) { shown.push_back(id); },
              .ended = [this](const StoreApp& app, const std::string& reason) { ended.emplace_back(app.name, reason); },
              .progress = [this] { ++progress; },
          }
      );
      provider->setResultsChangedCallback([this] { ++refreshes; });
      provider->setControlChangedCallback([this](const std::string& id) { controls.push_back(id); });
      provider->onLauncherOpened();
    }

    // Asks, answers and asks again, as the launcher does.
    std::vector<LauncherResult> search(const std::string& text, std::vector<StoreApp> apps, bool plain = true) {
      const auto ask = [&] {
        auto rows = plain ? provider->query(text) : provider->queryPrefixed(text);
        for (LauncherResult& r : rows) {
          r.providerId = std::string(StoreProvider::kId); // as the search broker does
        }
        return rows;
      };
      (void)ask();
      TEST_CHECK(!store->searches.empty() && store->searches.back().first == text && provider->answeredQuery() != text);
      store->searches.back().second(std::move(apps));
      TEST_CHECK(provider->answeredQuery() == text);
      return ask();
    }
  };

  void testIds() {
    std::vector<DesktopEntry> menu(2);
    menu[0].id = "org.telegram.desktop"; // from org.telegram.desktop.desktop
    menu[1].id = "org.kde.krita";
    TEST_CHECK(StoreProvider::entryOf(menu, "org.telegram.desktop") == menu.data());
    TEST_CHECK(StoreProvider::entryOf(menu, "org.kde.krita") == &menu[1] && StoreProvider::entryOf(menu, "org.telegram") == nullptr);
  }

  void testRows() {
    Fixture f;
    // Two letters are too few to go looking for something new.
    TEST_CHECK(f.provider->query("kr").empty() && f.store->searches.empty() && f.provider->answeredQuery() == "kr");

    auto rows = f.search("krita", {kKrita, named("org.x.Brush", "Brushes for Krita"), kGimp});
    TEST_CHECK(rows.size() == 2 && rows[0].title == "Krita" && rows[0].subtitle == "Install" && rows[0].preview);
    TEST_CHECK(rows[0].iconPath == "/icons/krita.png" && !rows[0].control.has_value());
    // The very name goes over files (1000); a name that only has the word goes under everything found here.
    TEST_CHECK(rows[0].score > 1000.0 && rows[0].score < 1700.0 && rows[1].score < 0.0);
    // GIMP answers by its summary: "/store" lists it, a plain search does not.
    TEST_CHECK(f.search("krita ", {kKrita, kGimp}, false).size() == 2);

    // An app that is here has its own row in the menu.
    f.menu.insert("org.kde.krita");
    TEST_CHECK(f.search("krit", {kKrita}).empty());
    rows = f.search("krit ", {kKrita}, false);
    TEST_CHECK(rows.size() == 1 && rows[0].subtitle == "Installed" && f.provider->activate(rows[0]));
    TEST_CHECK(f.opened == std::vector<std::string>{"org.kde.krita"} && f.store->installs.empty());

    f.menu.clear();
    // The same app from a package counts too; the store's own list still offers Flathub's.
    f.names.insert("Krita");
    TEST_CHECK(f.search("krita", {kKrita}).empty() && f.search("krita  ", {kKrita}, false).size() == 1);

    f.names.clear();
    rows = f.search("photoshop", {insteadOf(kGimp, "Photoshop"), insteadOf(kKrita, "Photoshop")});
    TEST_CHECK(rows.size() == 2 && rows[0].title == "GIMP" && rows[0].subtitle == "Instead of Photoshop");
    TEST_CHECK(rows[0].score > rows[1].score && rows[1].score > 1000.0);

    std::vector<StoreApp> many;
    for (int i = 0; i < 9; ++i) {
      many.push_back(named("org.x.P" + std::to_string(i), "Player " + std::to_string(i)));
    }
    TEST_CHECK(f.search("play", many).size() == StoreProvider::kPlainLimit && f.search("play ", many, false).size() == 9);
  }

  // Before the user said yes nothing starts the store, which would fetch Flathub's list.
  void testQuestion() {
    Fixture f(std::nullopt);
    TEST_CHECK(f.store->starts == 0);
    f.names.insert("Mozilla Firefox");
    for (const char* text : {"kr", "12*9", "~/x", "firef", "./krita"}) {
      TEST_CHECK(f.provider->query(text).empty() && f.provider->answeredQuery() == text);
    }
    auto rows = f.provider->query("krita");
    TEST_CHECK(rows.size() == 1 && rows[0].title == "Look for new apps on Flathub?" && rows[0].score < 0.0);
    TEST_CHECK(f.provider->queryPrefixed("firefox").size() == 1); // "/store" asks for any text
    rows[0].providerId = std::string(StoreProvider::kId);
    f.provider->selected(rows[0]);
    TEST_CHECK(f.provider->actions(rows[0]).size() == 2);
    TEST_CHECK(f.store->starts == 0 && f.store->searches.empty() && f.store->offers.empty());

    // Yes: the list comes for the first time, then the apps take the question's place.
    f.store->state = {.state = "loading"};
    // Enter only lists the answers: the row can be the first one of a search meant for the web.
    TEST_CHECK(rows[0].control->kind == LauncherControl::Kind::Choice && !f.provider->activate(rows[0]) && !f.allowed.has_value());
    TEST_CHECK(f.provider->runAction(rows[0], f.provider->actions(rows[0])[0].id) == LauncherActionOutcome::Refresh);
    TEST_CHECK(f.allowed == true && f.store->starts == 1);
    (void)f.provider->query("krita");
    f.store->searches.back().second({});
    TEST_CHECK(f.provider->query("krita").at(0).title == "Flathub's list of apps isn't here yet");
    f.store->onCatalogue({.state = "failed", .reason = "network"});
    TEST_CHECK(f.provider->query("krita").at(0).subtitle == "No connection to Flathub");
    f.store->onCatalogue({.state = "ready", .apps = 9});
    TEST_CHECK(f.search("krita", {kKrita}).at(0).title == "Krita");

    // No: search is silent and stays away from Flathub, also the next time; "/store" can still change it.
    Fixture no(std::nullopt);
    TEST_CHECK(no.provider->runAction(no.provider->query("krita").at(0), "never") == LauncherActionOutcome::Refresh);
    TEST_CHECK(no.allowed == false && no.provider->query("krita").empty());
    no.provider->reset();
    no.provider->onLauncherOpened();
    TEST_CHECK(no.provider->query("photoshop").empty() && no.provider->queryPrefixed("krita").size() == 1);
    TEST_CHECK(no.store->starts == 0 && no.store->searches.empty());
  }

  void testLateAnswers() {
    Fixture f;
    (void)f.provider->query("krit");
    (void)f.provider->query("krita");
    TEST_CHECK(f.store->searches.size() == 2);
    f.store->searches[0].second({kGimp}); // for "krit", which is not the text any more
    TEST_CHECK(f.refreshes == 0 && !f.provider->answeredQuery().has_value());
    f.store->searches[1].second({kKrita});
    TEST_CHECK(f.refreshes == 1 && f.provider->query("krita").size() == 1);
    // On to another text and back before it answered: the late answer changes nothing.
    (void)f.provider->query("kritab");
    TEST_CHECK(f.provider->query("krita").size() == 1);
    f.store->searches.back().second({});
    TEST_CHECK(f.provider->query("krita").size() == 1 && f.provider->answeredQuery() == "krita");
  }

  void testInstall() {
    Fixture f;
    const LauncherResult krita = f.search("krita", {kKrita}).at(0);
    const auto now = [&f] { return f.provider->query("krita").at(0); };
    // Enter installs and the launcher stays; a second Enter does not ask twice.
    TEST_CHECK(!f.provider->activate(krita) && !f.provider->activate(krita));
    TEST_CHECK(f.store->installs == std::vector<std::string>{"org.kde.krita"});
    TEST_CHECK(now().control.has_value() && now().control->text == "Waiting" && now().subtitle == "Installing");
    TEST_CHECK(f.provider->actions(krita).empty()); // nothing to cancel before the store has it

    f.store->setJobs({{.number = 4, .kind = "install", .app = "org.kde.krita", .state = "running", .bytesDone = 62, .bytesTotal = 100}});
    const auto control = f.provider->control(krita);
    TEST_CHECK(control->kind == LauncherControl::Kind::Progress && control->text == "62%" && control->value == 0.62);
    TEST_CHECK(f.controls == std::vector<std::string>{"org.kde.krita"});
    TEST_CHECK(f.provider->actions(krita).at(0).id == "cancel");
    (void)f.provider->runAction(krita, "cancel");
    TEST_CHECK(f.store->cancelled == std::vector<std::uint32_t>{4});
    f.store->setJobs({{.number = 4, .kind = "install", .app = "org.kde.krita", .state = "cancelled"}});
    TEST_CHECK(!now().control.has_value() && now().subtitle == "Install");

    // Again, over the old job; a failure shows on the row, and the next Enter tries again.
    (void)f.provider->activate(krita);
    f.store->setJobs({{.number = 4, .kind = "install", .app = "org.kde.krita", .state = "cancelled"}});
    TEST_CHECK(now().control.has_value());
    f.store->setJobs({{.number = 5, .kind = "install", .app = "org.kde.krita", .state = "failed", .reason = "space"}});
    TEST_CHECK(now().subtitle == "Not enough space" && f.provider->actions(krita).at(0).title == "Try again");
    (void)f.provider->activate(krita);
    f.store->refused("network");
    TEST_CHECK(now().subtitle == "No connection to Flathub");

    // Done: the row says so until the menu has the app, which then stands for it.
    (void)f.provider->activate(krita);
    f.store->setJobs({{.number = 6, .kind = "install", .app = "org.kde.krita", .state = "done"}});
    TEST_CHECK(now().subtitle == "Installed" && !f.provider->activate(krita) && f.store->installs.size() == 4);
    f.menu.insert("org.kde.krita");
    TEST_CHECK(f.provider->query("krita").empty() && f.ended.empty());
  }

  // The store's window, where there is one, shows the app's page.
  void testWindow() {
    Fixture f;
    const LauncherResult krita = f.search("krita", {kKrita}).at(0);
    TEST_CHECK(f.provider->actions(krita).size() == 1);
    f.window = true;
    TEST_CHECK(f.provider->actions(krita).size() == 2 && f.provider->actions(krita).at(1).id == "show");
    TEST_CHECK(f.provider->runAction(krita, "show") == LauncherActionOutcome::Close);
    TEST_CHECK(f.shown == std::vector<std::string>{"org.kde.krita"} && f.store->installs.empty());
  }

  void testClosedLauncher() {
    Fixture f;
    (void)f.provider->activate(f.search("krita", {kKrita}).at(0));
    f.provider->reset();
    f.store->setJobs({{.number = 1, .kind = "install", .app = "org.kde.krita", .state = "running"}});
    TEST_CHECK(f.controls.empty() && f.ended.empty());
    f.store->setJobs({{.number = 1, .kind = "install", .app = "org.kde.krita", .state = "failed", .reason = "signature"}});
    TEST_CHECK(f.ended.size() == 1 && f.ended[0] == std::pair(std::string("Krita"), std::string("signature")));
    // "Krita is installed" shows Krita, not the bell.
    TEST_CHECK(StoreProvider::iconOf(kKrita) == "/icons/krita.png" && StoreProvider::iconOf(kGimp) == "org.gimp.GIMP");
    TEST_CHECK(StoreProvider::failureText("signature") == "Stopped: not signed by Flathub");
    TEST_CHECK(StoreProvider::failureText("whatever") == "Couldn’t install");

    // The store left in the middle of an install.
    f.provider->onLauncherOpened();
    (void)f.provider->activate(f.search("krita", {kKrita}).at(0));
    f.store->setJobs({{.number = 1, .kind = "install", .app = "org.kde.krita", .state = "running"}});
    f.provider->reset();
    f.store->setJobs({});
    TEST_CHECK(f.ended.size() == 2 && f.ended[1].second == "other");
  }

  // What the bar shows while the launcher is closed: one install by its name, several as one item.
  void testInstalling() {
    Fixture f;
    TEST_CHECK(!f.provider->installing().has_value());
    (void)f.provider->activate(f.search("krita", {kKrita}).at(0));
    f.provider->reset();
    StoreJob krita{.number = 1, .kind = "install", .app = "org.kde.krita", .state = "waiting"};
    f.store->setJobs({krita});
    LiveActivity face = storeInstallFace(f.provider->installing().value(), false);
    TEST_CHECK(face.title == "Installing Krita" && face.placeTitle == "Krita");
    TEST_CHECK(face.placeSubtitle == "Waiting" && !face.progress.has_value());

    krita.state = "running";
    krita.bytesDone = 62;
    krita.bytesTotal = 100;
    f.store->setJobs({krita});
    face = storeInstallFace(f.provider->installing().value(), false);
    TEST_CHECK(face.placeTitle == "Krita" && face.placeSubtitle == "62%" && face.progress == 0.62F);
    TEST_CHECK(face.appId == "dev.andromeda.AppStore");
    // A bar without live places holds it in the island for the whole install: messages must get past it.
    const bool compact = activityRestsCompact(
        face.since.has_value(), face.compact == LiveActivity::Compact::Call, false, face.compact == LiveActivity::Compact::Status
    );
    TEST_CHECK(!activityHidesBanner(true, compact, false, false));
    // Someone else sees the screen: no app is named.
    face = storeInstallFace(f.provider->installing().value(), true);
    TEST_CHECK(face.title == "Installing 1 app" && face.placeTitle == "Installing");

    // A package of the distribution can be taken back while it waits, not once it runs.
    TEST_CHECK(f.provider->installing()->stops);
    StoreJob package{.number = 5, .kind = "install", .app = "htop", .state = "waiting", .source = "system"};
    f.store->setJobs({package});
    TEST_CHECK(f.provider->installing()->stops);
    package.state = "running";
    f.store->setJobs({package});
    TEST_CHECK(!f.provider->installing()->stops);

    // The store's window asked for two more, and an update is no install.
    const StoreJob gimp{.number = 2, .kind = "install", .app = "org.gimp.GIMP", .state = "waiting"};
    const StoreJob blender{.number = 3, .kind = "install", .app = "org.blender.Blender", .state = "waiting"};
    const StoreJob update{.number = 4, .kind = "update", .app = "org.kde.okular", .state = "waiting"};
    f.store->setJobs({krita, gimp, blender, update});
    const auto all = f.provider->installing().value();
    TEST_CHECK(all.count == 3 && all.id == "org.kde.krita");
    face = storeInstallFace(all, false);
    TEST_CHECK(face.title == "Installing 3 apps" && face.placeTitle == "Installing" && face.placeSubtitle == "20% of 3");

    // The bar's button stops the job, and the end clears the place.
    f.provider->cancel("org.kde.krita");
    TEST_CHECK(f.store->cancelled == std::vector<std::uint32_t>{1});
    krita.state = "cancelled";
    f.store->setJobs({krita});
    TEST_CHECK(!f.provider->installing().has_value() && f.progress == 6);
  }

  void testPreview() {
    Fixture f;
    LauncherResult krita = f.search("krita", {kKrita}).at(0);
    TEST_CHECK(f.provider->previewText(krita) == "Krita Foundation, verified");
    f.provider->selected(krita);
    TEST_CHECK(f.store->offers.empty()); // only for a row the user stops at
    TimerManager::instance().tick();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    TimerManager::instance().tick();
    TEST_CHECK(f.store->offers == std::vector<std::string>{"org.kde.krita"});
    f.store->offered(StoreOffer{.downloadBytes = 142'000'000, .installedBytes = 0, .permissions = {"files:host", "network"}});
    TEST_CHECK(f.provider->previewText(krita)
               == "Krita Foundation, verified\n142 MB, no password needed\nReaches all your files");
    struct Reach {
      std::vector<std::string> permissions;
      std::string text;
    };
    const std::vector<Reach> cases{
        {{"network"}, "Reaches only what you pick"},
        {{"files:home:ro", "network", "sockets:pulseaudio", "talk:org.freedesktop.secrets"},
         "Reaches your home folder, your saved passwords, the microphone"},
        {{"files:xdg-download", "devices:all", "sockets:pulseaudio"},
         "Reaches some of your folders, the camera, the microphone"},
        {{"files:xdg-run/pipewire-0"}, "Reaches the microphone"},
        {{"talk:org.freedesktop.*"}, "Can do anything you can"},
        {{"full"}, "Can do anything you can"},
        {{"bus:session"}, "Can do anything you can"},
        {{"sockets:ssh-auth"}, "Reaches other parts of your computer"},
        {{"system:org.freedesktop.UDisks2"}, "Reaches other parts of your computer"},
        {{"bus:system"}, "Reaches other parts of your computer"},
        {{"devices:input"}, "Reaches other parts of your computer"},
        {{"features:bluetooth"}, "Reaches other parts of your computer"},
        {{"snap"}, "Reaches other parts of your computer"},
        {{"someday:x"}, "Reaches other parts of your computer"},
        {{"talk:org.kde.kwalletd5"}, "Reaches your saved passwords"},
        {{"talk:org.gnome.keyring", "devices:input", "sockets:x11", "sockets:cups", "network"},
         "Reaches your saved passwords, other parts of your computer"},
    };
    // One stop at a row for all cases together: each has its own provider and store.
    std::vector<std::unique_ptr<Fixture>> fixtures;
    std::vector<LauncherResult> rows;
    for (std::size_t i = 0; i < cases.size(); ++i) {
      fixtures.push_back(std::make_unique<Fixture>());
      rows.push_back(fixtures.back()->search("krita", {kKrita}).at(0));
      fixtures.back()->provider->selected(rows.back());
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    TimerManager::instance().tick();
    for (std::size_t i = 0; i < cases.size(); ++i) {
      fixtures[i]->store->offered(StoreOffer{.permissions = cases[i].permissions});
      const std::string text = fixtures[i]->provider->previewText(rows[i]);
      TEST_CHECK(text.substr(text.rfind('\n') + 1) == cases[i].text);
    }
    TEST_CHECK(StoreService::reasonOf("org.andromeda.Store1.Error.Failed", "network: no route") == "network");
    TEST_CHECK(StoreService::reasonOf("org.andromeda.Store1.Error.UnknownApp", "x") == "gone");
    TEST_CHECK(StoreService::reasonOf("org.freedesktop.DBus.Error.NoReply", "a: b") == "other");
  }

} // namespace

TEST_MAIN(store_provider) {
  i18n::Service::instance().init("en");
  testRows();
  testIds();
  testQuestion();
  testLateAnswers();
  testInstall();
  testWindow();
  testClosedLauncher();
  testInstalling();
  testPreview();
  return 0;
}
