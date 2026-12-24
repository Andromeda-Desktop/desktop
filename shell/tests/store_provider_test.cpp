// Apps to install as launcher results, over a store that answers when the test says so: which apps a plain search lists,
// an install from its first moment to the menu, its failures, and what the preview tells.
#include "i18n/i18n_service.h"
#include "launcher/store_provider.h"
#include "tests/test_check.h"

#include <algorithm>
#include <chrono>
#include <set>
#include <thread>
#include <utility>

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
    std::vector<std::string> opened;
    std::vector<std::string> shown;
    bool window = false;
    std::vector<std::pair<std::string, std::string>> ended;
    int refreshes = 0;
    std::vector<std::string> controls;
    std::unique_ptr<StoreProvider> provider;

    Fixture() {
      auto fake = std::make_unique<FakeStore>();
      store = fake.get();
      provider = std::make_unique<StoreProvider>(
          std::move(fake),
          StoreProvider::Hooks{
              .installed = [this](const std::string& id) { return menu.contains(id); },
              .named = [this](const std::string& name) { return names.contains(name); },
              .open = [this](const std::string& id) { opened.push_back(id); },
              .hasWindow = [this] { return window; },
              .show = [this](const std::string& id) { shown.push_back(id); },
              .ended = [this](const StoreApp& app, const std::string& reason) { ended.emplace_back(app.name, reason); },
          }
      );
      provider->setResultsChangedCallback([this] { ++refreshes; });
      provider->setControlChangedCallback([this](const std::string& id) { controls.push_back(id); });
      provider->onLauncherOpened();
      store->searches.clear();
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
    TEST_CHECK(now().subtitle == "Not enough space" && f.provider->actions(krita).at(0).title == "Try Again");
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
               == "Krita Foundation, verified\n142 MB, no password needed\nCan reach all your files");
    TEST_CHECK(StoreService::reasonOf("org.andromeda.Store1.Error.Failed", "network: no route") == "network");
    TEST_CHECK(StoreService::reasonOf("org.andromeda.Store1.Error.UnknownApp", "x") == "gone");
    TEST_CHECK(StoreService::reasonOf("org.freedesktop.DBus.Error.NoReply", "a: b") == "other");
  }

} // namespace

int main() {
  i18n::Service::instance().init("en");
  testRows();
  testLateAnswers();
  testInstall();
  testWindow();
  testClosedLauncher();
  testPreview();
  return 0;
}
