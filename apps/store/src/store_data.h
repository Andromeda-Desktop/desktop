#pragma once

#include "dbus/andromeda/store_service.h"
#include "dbus/link/link_lock_client.h"
#include "dbus/link/phone_apps.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

// What the window shows, asked from the store's service once and kept. A getter returns what is known now: the first
// call for something asks for it, and `changed` runs when the answer is in.
class StoreData {
public:
  struct Callbacks {
    std::function<void()> changed; // the pages show something new
    // One answer that only some parts show is in; `answer` is its pageKey(), offerKey(), pictureKey() or listKey().
    std::function<void(const std::string& answer)> answered;
    std::function<void()> jobs;    // only the state of installs moved on
    std::function<void(const std::string& name, bool failed)> stayed; // a removal failed, or was taken back
    std::function<std::shared_ptr<void>()> stayAlive; // while it is held, closing the window does not end the app
  };

  StoreData(SessionBus& bus, Callbacks callbacks);

  [[nodiscard]] static std::string pageKey(const std::string& id) { return "page:" + id; }
  [[nodiscard]] static std::string offerKey(const std::string& id) { return "offer:" + id; }
  [[nodiscard]] static std::string pictureKey(const std::string& address) { return "picture:" + address; }
  [[nodiscard]] static std::string listKey(const std::string& place, const std::string& order) {
    return "browse:" + order + ":" + place;
  }
  // A new page starts to read: reads() tells whether it asked for an answer of that key.
  void startPage() {
    m_read.clear();
    forgetWaiting();
  }
  [[nodiscard]] bool reads(const std::string& answer) const { return m_read.contains(answer); }

  enum class Stock : std::uint8_t { Unknown, Loading, Ready, Failed };
  [[nodiscard]] Stock stock() const noexcept { return m_stock; }
  [[nodiscard]] const std::string& stockReason() const noexcept { return m_stockReason; }
  // Asks Flathub again after a failure.
  void retry();

  using Places = std::vector<std::pair<std::string, std::uint32_t>>;
  [[nodiscard]] const Places& places();
  [[nodiscard]] const std::vector<StoreTask>& tasks();
  [[nodiscard]] const StoreTask* task(const std::string& id);
  [[nodiscard]] const std::vector<StoreSet>& sets();
  // Well-known programs without a Linux version, each with the id of the closest app.
  [[nodiscard]] const std::vector<std::pair<std::string, std::string>>& standIns();
  // Bytes to download for apps together; nullopt while nobody knows.
  [[nodiscard]] std::optional<std::uint64_t> together(const std::vector<std::string>& ids);
  // The apps of a task; empty until every one is known.
  [[nodiscard]] std::vector<StoreApp> appsOf(const StoreTask& task);

  struct List {
    std::uint32_t total = 0;
    std::vector<StoreApp> apps;
    bool loading = true;
  };
  // At least `count` apps of a place, or all that it has. `order` as in StoreBusService::browse.
  [[nodiscard]] const List& browse(const std::string& place, const std::string& order, std::uint32_t count);
  // What browse() has of that list already, asking for nothing; nullptr when nobody asked for it.
  [[nodiscard]] const List* browsed(const std::string& place, const std::string& order) const {
    const auto it = m_lists.find(listKey(place, order));
    return it != m_lists.end() ? &it->second : nullptr;
  }
  [[nodiscard]] const List& search(const std::string& query);
  // An app of the connected phone that `query` names, where nothing that was found has its name; nullopt also while the
  // phone is asked. Only for a search that has its answer: the first call starts to follow the phone.
  struct OnPhone {
    std::string phone;
    android::PhoneApp app;
  };
  [[nodiscard]] std::optional<OnPhone> onPhone(const std::string& query, const List& found);
  struct Bringing {
    enum class Step : std::uint8_t { No, Copying, Installing, Here } step = Step::No;
    std::uint64_t percent = 0;
    PhoneApps::Failure failure = PhoneApps::Failure::None; // of the last try
    bool runs = true;  // what is made only for phones needs a part that is not here
    bool could = true; // it would with that part
  };
  [[nodiscard]] Bringing bringing(const android::PhoneApp& app) const;
  void bring(const std::string& package);
  void stopBringing(const std::string& package);
  // Looks again whether apps made only for phones run here now: then `changed` runs, else `still`.
  void askPhoneOnly(std::function<void()> still) { askRunner(std::move(still)); }
  // Apps that go with `id`, or with everything installed for "".
  [[nodiscard]] const List& similar(const std::string& id);

  // nullptr while the answer is on its way; a known failure is an empty optional.
  [[nodiscard]] const std::optional<StorePage>* page(const std::string& id);
  [[nodiscard]] const std::optional<StoreOffer>* offer(const std::string& id);
  // Drops the offers and pictures that got no answer, so that the next look asks again; for when a page opens.
  void forgetFailures();
  // The places an app can come from, the store's pick first; empty until they are known.
  [[nodiscard]] const std::vector<StoreSource>& sources(const std::string& id);
  // The place an install would use, or the one the installed app came from. It has no facts of a snap that nobody asked for.
  [[nodiscard]] StoreSource source(const std::string& id);
  void choose(const std::string& id, const std::string& source) { m_chosen[id] = source; }
  // Back to the store's own pick: Flathub while it is on.
  void forgetChoice(const std::string& id) { m_chosen.erase(id); }
  // Asks the Snap Store. nullptr while the answer is on its way; an empty optional: it has no such app.
  [[nodiscard]] const std::optional<StoreSource>* snap(const std::string& id);
  // The file of a screenshot; empty when it cannot be fetched.
  [[nodiscard]] const std::optional<std::string>* picture(const std::string& address);
  // Everything the app can touch, or could if it was not taken from it; nullopt while nobody knows.
  [[nodiscard]] std::optional<std::vector<std::string>> reach(const std::string& id);
  [[nodiscard]] const std::vector<std::string>& refused(const std::string& id);
  void refuse(const std::string& id, const std::vector<std::string>& words, bool refuse);

  // The places with a switch, and the catalogues the user added; nullptr until both are known.
  struct Origins {
    std::vector<StoreOrigin> places;
    std::vector<StoreOrigin> own;
  };
  [[nodiscard]] const Origins* origins();
  void setOrigin(const std::string& id, bool on);
  void addCatalogue(const std::string& link);
  void removeCatalogue(const std::string& address);
  // A catalogue is being fetched; why the last change of a place failed, or "".
  [[nodiscard]] bool addingCatalogue() const noexcept { return m_adding; }
  [[nodiscard]] const std::string& originFailure() const noexcept { return m_originFailure; }
  [[nodiscard]] bool failedToAdd() const noexcept { return m_failedToAdd; } // else a switch or a removal failed
  void forgetOriginFailure() { m_originFailure.clear(); }

  // Whether the store may ask what others make of an app. Until that is Yes, the two below ask nobody.
  enum class Opinions : std::uint8_t { Unknown, Unasked, Yes, No };
  [[nodiscard]] Opinions opinions();
  void allowOpinions(bool yes);
  // Each asks a service about this one app, so only the app's own pages call them. nullptr while the answer is on its
  // way; an empty optional: the service does not answer.
  [[nodiscard]] const std::optional<StoreDownloads>* downloads(const std::string& id);
  [[nodiscard]] const std::optional<StoreRatings>* ratings(const std::string& id);
  // `done` gets the reason of a failure, or nothing.
  void writeReview(const std::string& id, const StoreReview& review, std::function<void(std::string reason)> done);
  void takeBackReview(const std::string& id, std::function<void(std::string reason)> done);

  // The app an address names: its id, or the id without the ".desktop" that old addresses end in.
  void find(const std::string& id, std::function<void(const std::string& id)> done);
  [[nodiscard]] const std::vector<StoreInstalled>& installed() const noexcept { return m_installed; }
  [[nodiscard]] const StoreInstalled* installed(const std::string& id) const;

  // Where an app stands between the store and this computer.
  struct State {
    enum class Kind : std::uint8_t { Available, Waiting, Installing, Removing, Installed, Failed } kind = Kind::Available;
    std::uint64_t done = 0;
    std::uint64_t total = 0;
    std::uint32_t job = 0;
    std::string reason;  // of Failed, or why the app stayed
    bool stayed = false; // Installed, and the last removal failed
    std::string source;  // where the app comes from: flathub, system or snap
    bool fixed = false;  // it runs, and nothing can stop it
    [[nodiscard]] float progress() const noexcept {
      return total == 0 ? 0.0F : static_cast<float>(static_cast<double>(done) / static_cast<double>(total));
    }
    [[nodiscard]] bool busy() const noexcept { return kind == Kind::Waiting || kind == Kind::Installing || kind == Kind::Removing; }
  };
  [[nodiscard]] State state(const std::string& id) const;
  void install(const std::string& id);
  // Whether it is one of F-Droid's, which no other place has.
  [[nodiscard]] static bool android(std::string_view id) { return id.starts_with("apk/"); }
  // Flathub and the ratings service know no Android apps.
  [[nodiscard]] static bool rated(std::string_view id) { return !android(id); }
  // For a day, from Flathub.
  void tryOut(const std::string& id);
  void keepTried(const std::string& id);
  // Gone from the lists at once; within kUndo they come back with undoRemove().
  static constexpr std::chrono::seconds kUndo{10};
  void remove(const std::vector<std::string>& ids, bool ownFiles);
  void undoRemove();
  // A removal of the app waits or runs, or it just ended and the list still has the app.
  [[nodiscard]] bool leaving(const std::string& id) const;
  void cancel(const std::string& id);

  // What the desktop knows about the use of apps, by the app's id.
  struct Use {
    // Local days counted from 1970 (AppOpenedLog).
    std::map<std::string, std::int64_t> opened;
    std::optional<std::int64_t> since; // the record's first day
    // The part of the battery that each app used in the last seven days, 0 to 1, by the name of its window or its id in
    // small letters; empty without a battery record.
    std::map<std::string, double> battery;
  };
  [[nodiscard]] const Use& use() const noexcept { return m_use; }
  void askUse();
  [[nodiscard]] double batteryOf(const std::string& id) const;
  // Bytes of the apps' own files; nullopt while they are counted.
  [[nodiscard]] std::optional<std::uint64_t> ownFiles(const std::vector<std::string>& ids);
  // Apps by id, for a list from a file; empty until they are known.
  [[nodiscard]] const List& listed(const std::vector<std::string>& ids);

  // An update as the page lists it: one that is done stays in its place until the page is left.
  struct Update {
    StoreUpdate about;
    bool done = false;
  };
  struct Updates {
    // Nothing is known before the first answer.
    bool loading = true;
    // Why the last look failed; what is known from before stays.
    std::string reason;
    std::vector<Update> apps;
    std::uint32_t sharedParts = 0;
    std::uint64_t sharedBytes = 0;
    bool sharedDone = false;
    std::vector<StoreUpdated> lately;
  };
  [[nodiscard]] const Updates& updates() const noexcept { return m_updates; }
  [[nodiscard]] const Update* update(const std::string& id) const;
  // How many wait for the user.
  [[nodiscard]] std::size_t updatesReady() const;
  void askUpdates();
  // Takes the ones that are done off the list.
  void tidyUpdates();
  // Where the last update of an app is, or the way back; "" for what apps share. Installed: it just ended well.
  [[nodiscard]] State updateState(const std::string& id) const;
  // `accepted`: what the update's row says it wants, when the person allows that.
  void startUpdate(const std::string& id, const std::vector<std::string>& accepted = {});
  // Again with what was allowed the last time, never with what the row has learnt since.
  void retryUpdate(const std::string& id) { startUpdate(id, m_accepted[id]); }
  void cancelUpdate(const std::string& id);
  void goBack(const std::string& id);
  void keep(const std::string& id, bool keep);

private:
  void forget();
  void askInstalled();
  void askSources(const std::string& id);
  void askRatings(const std::string& id);
  void jobsMoved();
  void setCatalogue(const StoreCatalogue& catalogue);
  void setUpdates(StoreUpdates found);
  [[nodiscard]] std::set<std::uint32_t> endedJobs() const;

  void followPhone();
  void askRunner(std::function<void()> same);
  void phoneMoved();
  // For a new search: the apps again when they could not be read, or were read a while ago.
  void readPhoneAgain(const std::string& query);

  SessionBus& m_bus;
  StoreBusService m_store;
  Callbacks m_callbacks;
  std::unique_ptr<LinkLockClient> m_link;
  std::unique_ptr<PhoneApps> m_phoneApps;
  std::optional<std::pair<std::string, PhoneApps::Access>> m_phoneSeen;
  std::string m_phoneQuery;
  std::chrono::steady_clock::time_point m_phoneRead;
  enum class Runner : std::uint8_t { None, Plain, PhoneOnly } m_runner = Runner::None;
  std::map<std::string, PhoneApps::Failure> m_notBrought;
  std::set<std::string> m_brought; // and not in the list of installed ones yet
  Stock m_stock = Stock::Unknown;
  std::string m_stockReason;
  std::set<std::string> m_read;
  // Grows when the catalogue changes: an answer from before is dropped.
  std::uint32_t m_generation = 0;
  std::optional<Places> m_places;
  std::optional<std::vector<StoreTask>> m_tasks;
  std::optional<std::vector<StoreSet>> m_sets;
  std::optional<std::vector<std::pair<std::string, std::string>>> m_standIns;
  std::map<std::vector<std::string>, std::optional<std::uint64_t>> m_together;
  std::map<std::string, StoreApp> m_apps;
  std::set<std::string> m_askedApps;
  std::map<std::string, List> m_lists;
  // Asked and unanswered: the entry is there without a value of its own.
  template <typename T> struct Asked {
    bool answered = false;
    std::optional<T> value;
  };
  std::map<std::string, Asked<StorePage>> m_pages;
  std::map<std::string, Asked<StoreOffer>> m_offers;
  std::map<std::string, Asked<std::string>> m_pictures;
  std::map<std::string, std::vector<StoreSource>> m_sources;
  std::map<std::string, Asked<StoreSource>> m_snaps;
  std::optional<Opinions> m_opinions;
  void originChanged(const std::string& reason, bool adding = false);
  std::optional<Origins> m_origins;
  bool m_askingOrigins = false;
  bool m_adding = false;
  std::string m_originFailure;
  bool m_failedToAdd = false;
  std::map<std::string, Asked<StoreDownloads>> m_downloads;
  std::map<std::string, Asked<StoreRatings>> m_ratings;
  std::map<std::string, std::string> m_chosen;
  std::map<std::string, std::vector<std::string>> m_refused;
  std::vector<StoreInstalled> m_installed;
  // An install the service refused before it became a job.
  std::map<std::string, std::string> m_refusedInstalls;
  // The last removal that can be taken back.
  std::vector<std::string> m_removed;
  // Apps that are on their way out, and the jobs that had ended when the installed ones were last asked for.
  std::set<std::string> m_leaving;
  std::set<std::uint32_t> m_listed;
  Use m_use;
  std::map<std::string, std::optional<std::uint64_t>> m_ownFiles;
  std::map<std::string, std::string> m_refusedRemovals;
  Updates m_updates;
  std::map<std::string, std::string> m_refusedUpdates;
  std::map<std::string, std::vector<std::string>> m_accepted;
  // Jobs that ended before the last look at the updates: the list tells more about them.
  std::set<std::uint32_t> m_settled;
  std::uint32_t m_updatesLook = 0;
  // Failed installs whose offer was dropped for a new one.
  std::set<std::uint32_t> m_askedAgain;

  // Pictures are fetched a few at a time, in the order the page shows them.
  void fetchPictures();
  // What the last page still waited for; this one asks for its own.
  void forgetWaiting();
  std::deque<std::string> m_waiting;
  std::size_t m_fetching = 0;
  // Last member: expires first.
  std::shared_ptr<void> m_alive = std::make_shared<char>();
};
