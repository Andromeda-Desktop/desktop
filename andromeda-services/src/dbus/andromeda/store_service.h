#pragma once

#include "dbus/name_owner_watch.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class SessionBus;

namespace sdbus {
  class IProxy;
}

// One app of the store's catalogue, as a list shows it.
struct StoreApp {
  std::string id;
  std::string name;
  std::string summary;
  std::string developer;
  // Flathub checked that the app comes from its own makers.
  bool verified = false;
  // A file, or empty.
  std::string icon;
  // Where the icon is when it is not on disk yet, for picture().
  std::string iconAddress;
  // The program without a Linux version that this app stands in for ("Photoshop"); empty for a plain match.
  std::string insteadOf;
  std::string version;
  // Of the latest release, in unix seconds; 0 when it has none.
  std::int64_t released = 0;
};

// Where the store gets apps from.
struct StoreOrigin {
  // flathub, system or f-droid; the address of a catalogue the user added.
  std::string id;
  std::string name;
  std::uint32_t apps = 0;
  bool on = true;
};

// What an app's page adds to its row.
struct StorePage {
  StoreApp app;
  std::string license;
  // Paragraphs; a list item starts with "• ".
  std::vector<std::string> description;
  std::vector<std::string> releaseNotes;
  // Addresses for picture().
  std::vector<std::string> screenshots;
  // (homepage, donation, bugtracker, …; address)
  std::vector<std::pair<std::string, std::string>> links;
};

// A job that apps are compared for, by the name the service gives it ("edit-photos").
struct StoreTask {
  std::string id;
  std::string place;
  // Two or three, the closest first.
  std::vector<std::string> apps;
};

// An app on this computer; `app.version` is the one here.
struct StoreInstalled {
  StoreApp app;
  // Installed for this user, so without a password; else for everyone on the computer.
  bool mine = false;
  std::uint64_t bytes = 0;
  // What it may touch now, in the words of StoreOffer, without what the user took from it.
  std::vector<std::string> permissions;
  // When the store first saw it here, in unix seconds.
  std::int64_t since = 0;
  // flathub, system (the distribution's packages), snap or file (an AppImage or a Debian package somebody opened).
  std::string source;
  // The desktop file that starts it, without ".desktop".
  std::string launch;
  // Only of an app somebody tries for a day: when that is over, in unix seconds; else 0.
  std::int64_t until = 0;
};

// Apps to install in one go, by the name the service gives the set ("student").
struct StoreSet {
  std::string id;
  std::vector<std::string> apps;
};

// A place that an app can come from.
struct StoreSource {
  // flathub, system (the distribution's packages) or snap.
  std::string source;
  // What the distribution calls itself.
  std::string name;
  std::string version;
  std::uint64_t downloadBytes = 0;
  std::uint64_t installedBytes = 0;
  // This one is on the computer.
  bool here = false;
  // Only of a snap: who publishes it, whether the Snap Store checked that, and whether it is confined.
  std::string publisher;
  bool verified = false;
  bool sandboxed = false;
};

// An installed app with a newer version; `app.version` is the new one.
struct StoreUpdate {
  StoreApp app;
  // The version on this computer.
  std::string here;
  std::uint64_t downloadBytes = 0;
  // Permissions, in the words of StoreOffer, that the version here does not have.
  std::vector<std::string> wants;
  // It runs, so the new version comes with its next start.
  bool open = false;
  // The user said no to this version.
  bool kept = false;
  // What changed, in paragraphs.
  std::vector<std::string> news;
};

struct StoreUpdates {
  std::vector<StoreUpdate> apps;
  // Runtimes and other parts that apps share: how many are old.
  std::uint32_t sharedParts = 0;
  std::uint64_t sharedBytes = 0;
};

// An app that got another version lately; `app.version` is the one here.
struct StoreUpdated {
  StoreApp app;
  std::string before;
  bool back = true; // whether goBack() can bring it
  std::int64_t at = 0;
  std::vector<std::string> news;
};

struct StoreCatalogue {
  // empty, loading, ready or failed (with the last good apps, when there were any).
  std::string state;
  std::uint32_t apps = 0;
  std::string reason;
};

struct StoreOffer {
  // With what the app needs that is not here yet, such as a runtime.
  std::uint64_t downloadBytes = 0;
  std::uint64_t installedBytes = 0;
  // The part of the download that other apps use too.
  std::uint64_t sharedBytes = 0;
  // What the app may touch without asking, the widest first (system/data/org.andromeda.Store1.xml, Offer).
  std::vector<std::string> permissions;
};

// How often Flathub sent an app out.
struct StoreDownloads {
  std::uint64_t month = 0;
  std::uint64_t all = 0;
};

struct StoreReview {
  // 1 to 5.
  std::uint32_t stars = 0;
  std::string title;
  std::string text;
  // Of whoever wrote it, as they gave it.
  std::string name;
  std::string version;
  std::int64_t at = 0;
  // Written on this computer.
  bool mine = false;
};

struct StoreRatings {
  // How many people gave 1, 2, 3, 4 and 5 stars.
  std::array<std::uint64_t, 5> stars{};
  // The person's own first, then the ones in their language, then the English ones; the latest first.
  std::vector<StoreReview> reviews;

  [[nodiscard]] std::uint64_t count() const noexcept;
  // 0 without ratings.
  [[nodiscard]] double average() const noexcept;
};

struct StoreJob {
  std::uint32_t number = 0;
  // install, remove, update, back (to the version before) or shared (what apps share; `app` is empty).
  std::string kind;
  std::string app;
  // waiting, running, done, failed or cancelled.
  std::string state;
  std::uint64_t bytesDone = 0;
  std::uint64_t bytesTotal = 0;
  // Of a failure: network, timeout, space, signature, denied, gone, old, busy, update-first, conflict, needed or other, and
  // the tool's own message.
  std::string reason;
  std::string message;
  // Where the app comes from: flathub, system, snap or file.
  std::string source;

  [[nodiscard]] bool ended() const noexcept { return state != "waiting" && state != "running"; }
};

// A downloaded AppImage, Debian package or Android app, and what an install of it would do on this computer.
struct StoreFile {
  // deb, appimage, apk (an Android app), page (a web page saved in its place), empty or other.
  std::string kind;
  // Of whoever made the file; `name` comes from the file's name when nothing inside tells it.
  std::string name;
  std::string summary;
  std::string maker;
  std::string version;
  std::string package;
  std::string homepage;
  std::string icon;
  std::uint64_t size = 0;
  // The download stopped early: the bytes it should have, 0 when unknown.
  bool cut = false;
  std::uint64_t whole = 0;
  bool noApp = false;   // a driver, a library, a command
  bool updates = false; // it adds its maker's own source, so the system's updates bring its next version
  // Where a browser says it came from: the host, and the address of the page.
  std::string host;
  std::string page;
  // What this computer's distribution calls itself.
  std::string system;
  // What lookInside saw: an install of a file that changed since is refused.
  std::string stamp;
  // Empty, distribution (a Debian package on another system) or architecture (another kind of processor). Of an Android
  // app also runner (droiduin, which runs them, isn't here), phone (made only for phones) or refused.
  std::string fits;
  // The same app in the store, or empty; its version is same, newer or older than the file, or it can't be compared.
  std::string store;
  std::string storeVersion;
  std::string storeRelation;
  bool storeHere = false;
  // The version that is on this computer already; the file is the same, newer or older.
  std::string here;
  std::string hereId; // its id in installed(), empty when it did not come from a file
  std::string hereLaunch;
  std::string relation;
  // Of an Android app: empty, none (nobody signed it) or broken (it was changed after that); the one here is by someone
  // else; it looks out for being run off a phone; and droiduin's own words on why it can't be installed.
  std::string signature;
  bool otherMaker = false;
  bool guarded = false;
  std::string why;
  // What the person has to agree to, in words for installFile.
  std::vector<std::string> accept;
  // Of a Debian package: names of packages.
  std::vector<std::string> adds;
  std::vector<std::string> renews;
  std::vector<std::string> removes;
  std::vector<std::string> missing;
  std::uint64_t download = 0; // bytes for what it needs, without the file
};

// The app store: org.andromeda.Store1 (docs in system/data/org.andromeda.Store1.xml). Every call returns at once and
// answers on the main loop; the first one starts the service.
class StoreService {
public:
  using Failed = std::function<void(std::string reason)>;

  virtual ~StoreService() = default;

  // Best match first. An empty answer also stands for a store that cannot be reached.
  virtual void search(const std::string& query, std::uint32_t limit, std::function<void(std::vector<StoreApp>)> done) = 0;
  // Asks Flathub, so it takes a moment; nullopt when it did not answer.
  virtual void offer(const std::string& id, std::function<void(std::optional<StoreOffer>)> done) = 0;
  // The job shows in jobs(); `failed` runs only when the store did not take it.
  virtual void install(const std::string& id, Failed failed) = 0;
  virtual void cancel(std::uint32_t job) = 0;
  // Every job in line and the last ones that ended, oldest first.
  [[nodiscard]] virtual const std::vector<StoreJob>& jobs() const = 0;
  virtual void setJobsCallback(std::function<void()> callback) = 0;
  // How the list of apps stands; nullopt when the store cannot be reached.
  virtual void catalogue(std::function<void(std::optional<StoreCatalogue>)> done) = 0;
  virtual void setCatalogueCallback(std::function<void(const StoreCatalogue&)> callback) = 0;

  // The word before the first ": " of a store error, "other" when it has none.
  [[nodiscard]] static std::string reasonOf(const std::string& errorName, const std::string& message);
};

// The parts of the service that only the store's own window asks for are not in StoreService. Their answers are empty, or
// nullopt, when the store cannot be reached.
class StoreBusService final : public StoreService {
public:
  explicit StoreBusService(SessionBus& bus);
  ~StoreBusService() override;

  void search(const std::string& query, std::uint32_t limit, std::function<void(std::vector<StoreApp>)> done) override;
  void offer(const std::string& id, std::function<void(std::optional<StoreOffer>)> done) override;
  void install(const std::string& id, Failed failed) override;
  void cancel(std::uint32_t job) override;
  [[nodiscard]] const std::vector<StoreJob>& jobs() const override { return m_jobs; }
  void setJobsCallback(std::function<void()> callback) override { m_onJobs = std::move(callback); }
  void catalogue(std::function<void(std::optional<StoreCatalogue>)> done) override;
  void setCatalogueCallback(std::function<void(const StoreCatalogue&)> callback) override {
    m_onCatalogue = std::move(callback);
  }

  using Apps = std::function<void(std::vector<StoreApp>)>;
  // The places in their order and how many apps stand in each.
  void places(std::function<void(std::vector<std::pair<std::string, std::uint32_t>>)> done);
  void tasks(std::function<void(std::vector<StoreTask>)> done);
  // The places with a switch. One that is off offers no apps; those from it stay, with their updates.
  void origins(std::function<void(std::vector<StoreOrigin>)> done);
  // `done` of the three below gets the reason of a failure, or nothing.
  void setOrigin(const std::string& id, bool on, Failed done);
  // The catalogues of Android apps that the user added.
  void ownCatalogues(std::function<void(std::vector<StoreOrigin>)> done);
  // By the link such a catalogue gives, which has its fingerprint; done once its apps are there.
  void addCatalogue(const std::string& link, Failed done);
  void removeCatalogue(const std::string& address, Failed done);
  void apps(const std::vector<std::string>& ids, Apps done);
  // place "": all of them. order: new, kept or name. total: how many the place has.
  void browse(const std::string& place, const std::string& order, std::uint32_t offset, std::uint32_t limit,
              std::function<void(std::uint32_t total, std::vector<StoreApp>)> done);
  void similar(const std::vector<std::string>& ids, std::uint32_t limit, Apps done);
  void page(const std::string& id, std::function<void(std::optional<StorePage>)> done);
  // The file of a screenshot; empty when it could not be fetched.
  void picture(const std::string& address, std::function<void(std::string file)> done);
  void installed(std::function<void(std::optional<std::vector<StoreInstalled>>)> done);
  // An install for a day: then the app goes by itself, unless keepTried says that it stays.
  void tryOut(const std::string& id, Failed failed);
  void keepTried(const std::string& id, Failed failed);
  void sets(std::function<void(std::vector<StoreSet>)> done);
  // Well-known programs without a Linux version: (its name, the id of the closest app).
  void standIns(std::function<void(std::vector<std::pair<std::string, std::string>>)> done);
  // Bytes to download for several apps with what they need, each shared part once; nullopt when Flathub doesn't answer.
  void together(const std::vector<std::string>& ids, std::function<void(std::optional<std::uint64_t> bytes)> done);
  // Where an app can come from, the store's pick first. Asks nobody over the network, so a snap comes without its facts.
  void sources(const std::string& id, std::function<void(std::vector<StoreSource>)> done);
  // Asks the Snap Store; nullopt when it has no such app or does not answer.
  void snapOffer(const std::string& id, std::function<void(std::optional<StoreSource>)> done);
  // Another place than Flathub: for everyone on the computer, with the administrator's password.
  void installFrom(const std::string& id, const std::string& source, Failed failed);
  // Removals that start in `wait`, also when this window is closed: until then cancel() takes them back. `ownFiles`: what
  // the apps keep under ~/.var/app goes too, for good.
  void removeSoon(const std::vector<std::string>& ids, bool ownFiles, std::chrono::seconds wait, Failed failed);
  // Bytes that the apps' own files take, in the order of `ids`.
  void ownFiles(const std::vector<std::string>& ids, std::function<void(std::vector<std::uint64_t>)> done);
  // What the user took from an app, in the words of StoreOffer without ":ro".
  void refused(const std::string& id, std::function<void(std::vector<std::string>)> done);
  void refuse(const std::string& id, const std::string& permission, bool refuse, Failed failed);
  // Asks the sources of every installed app; the reason of a failure comes without updates.
  void updates(std::function<void(std::optional<StoreUpdates>, std::string reason)> done);
  // The last 30 days, the latest first.
  void updated(std::function<void(std::vector<StoreUpdated>)> done);
  // `accepted`: the permissions of updates() that the person said yes to; a version that wants more does not come.
  void update(const std::string& id, const std::vector<std::string>& accepted, Failed failed);
  void updateShared(Failed failed);
  // Several apps, each with what update() calls `accepted`, and with `shared` what apps share. `done` runs once when the
  // last of them ended, with the first failure (its reason and the tool's own message) or nothing.
  using Accepted = std::pair<std::string, std::vector<std::string>>;
  void updateAll(const std::vector<Accepted>& apps, bool shared,
                 std::function<void(std::string reason, std::string message)> done);
  // To the version before the last update.
  void goBack(const std::string& id, Failed failed);
  // Says no to the version that updates() offers, or takes the no back.
  void keep(const std::string& id, bool keep, std::function<void()> done);
  // Whether the store may ask what others make of an app: "unasked", "yes" or "no"; empty when it cannot be reached.
  void opinions(std::function<void(std::string answer)> done);
  void allowOpinions(bool yes, std::function<void()> done);
  // Both ask a service about this one app; nullopt when it does not answer, or when nobody said yes to asking.
  void downloads(const std::string& id, std::function<void(std::optional<StoreDownloads>)> done);
  void reviews(const std::string& id, std::function<void(std::optional<StoreRatings>)> done);
  // Publishes a review for everybody to read; `done` gets the reason of a failure, or nothing.
  void writeReview(const std::string& id, const StoreReview& review, Failed done);
  void takeBackReview(const std::string& id, Failed done);
  using File = std::function<void(std::optional<StoreFile>, std::string reason)>;
  // What a downloaded file is, as far as its start tells, at once; lookInside reads all of it and asks what an install
  // would do. Nothing of the file runs.
  void lookAt(const std::string& path, File done);
  void lookInside(const std::string& path, File done);
  // `accepted`: StoreFile::accept, once the person agreed. `done` gets the job's number, or the reason of a refusal.
  void installFile(const std::string& path, const StoreFile& file, const std::vector<std::string>& accepted,
                   std::function<void(std::uint32_t job, std::string reason)> done);
  // Starts an AppImage from a copy that is gone when the app is closed.
  void openOnce(const std::string& path, const StoreFile& file, const std::string& activationToken, Failed done);
  // Fetches Flathub's list again.
  void refresh();
  void setInstalledCallback(std::function<void()> callback) { m_onInstalled = std::move(callback); }

private:
  // What one updateAll waits for.
  struct Batch {
    // Calls that did not give their job's number yet.
    std::size_t unanswered = 0;
    std::vector<std::uint32_t> jobs;
    std::string reason;
    std::string message;
    std::function<void(std::string, std::string)> done;

    void failed(const std::string& why, const std::string& text);
  };

  void loadJobs();
  void setJobs(std::vector<StoreJob> jobs);
  void settleBatches();
  // A method that puts a job for `id` in line.
  void enqueue(const char* method, const std::string& id, Failed failed);
  // Calls `method`; `done` gets its answer, or the error and empty values. Nothing runs once this object is gone.
  template <typename... Out, typename Done, typename... In>
  void ask(const char* method, std::chrono::seconds timeout, Done done, const In&... args);

  std::unique_ptr<sdbus::IProxy> m_proxy;
  NameOwnerWatch m_owner;
  std::vector<StoreJob> m_jobs;
  std::vector<std::shared_ptr<Batch>> m_batches;
  std::function<void()> m_onJobs;
  std::function<void()> m_onInstalled;
  std::function<void(const StoreCatalogue&)> m_onCatalogue;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
