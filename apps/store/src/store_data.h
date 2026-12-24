#pragma once

#include "dbus/andromeda/store_service.h"

#include <cstdint>
#include <functional>
#include <map>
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
    std::function<void()> jobs;    // only the state of installs moved on
  };

  StoreData(SessionBus& bus, Callbacks callbacks);

  enum class Stock : std::uint8_t { Unknown, Loading, Ready, Failed };
  [[nodiscard]] Stock stock() const noexcept { return m_stock; }
  [[nodiscard]] const std::string& stockReason() const noexcept { return m_stockReason; }
  // Asks Flathub again after a failure.
  void retry();

  using Places = std::vector<std::pair<std::string, std::uint32_t>>;
  [[nodiscard]] const Places& places();
  [[nodiscard]] const std::vector<StoreTask>& tasks();
  [[nodiscard]] const StoreTask* task(const std::string& id);
  // The apps of a task; empty until every one is known.
  [[nodiscard]] std::vector<StoreApp> appsOf(const StoreTask& task);

  struct List {
    std::uint32_t total = 0;
    std::vector<StoreApp> apps;
    bool loading = true;
  };
  // At least `count` apps of a place, or all that it has. `order` as in StoreBusService::browse.
  [[nodiscard]] const List& browse(const std::string& place, const std::string& order, std::uint32_t count);
  [[nodiscard]] const List& search(const std::string& query);
  // Apps that go with `id`, or with everything installed for "".
  [[nodiscard]] const List& similar(const std::string& id);

  // nullptr while the answer is on its way; a known failure is an empty optional.
  [[nodiscard]] const std::optional<StorePage>* page(const std::string& id);
  [[nodiscard]] const std::optional<StoreOffer>* offer(const std::string& id);
  // Forgets an offer that Flathub did not answer, so that the next look asks again.
  void askOfferAgain(const std::string& id) { m_offers.erase(id); }
  // The file of a screenshot; empty when it cannot be fetched.
  [[nodiscard]] const std::optional<std::string>* picture(const std::string& address);
  [[nodiscard]] const std::vector<std::string>& refused(const std::string& id);
  void refuse(const std::string& id, const std::vector<std::string>& words, bool refuse);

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
    [[nodiscard]] float progress() const noexcept {
      return total == 0 ? 0.0F : static_cast<float>(static_cast<double>(done) / static_cast<double>(total));
    }
    [[nodiscard]] bool busy() const noexcept { return kind == Kind::Waiting || kind == Kind::Installing || kind == Kind::Removing; }
  };
  [[nodiscard]] State state(const std::string& id) const;
  void install(const std::string& id);
  void remove(const std::string& id);
  void cancel(const std::string& id);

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
  void startUpdate(const std::string& id);
  void cancelUpdate(const std::string& id);
  void goBack(const std::string& id);
  void keep(const std::string& id, bool keep);

private:
  void forget();
  void askInstalled();
  void setCatalogue(const StoreCatalogue& catalogue);
  void setUpdates(StoreUpdates found);
  [[nodiscard]] std::set<std::uint32_t> endedJobs() const;

  StoreBusService m_store;
  Callbacks m_callbacks;
  Stock m_stock = Stock::Unknown;
  std::string m_stockReason;
  // Grows when the catalogue changes: an answer from before is dropped.
  std::uint32_t m_generation = 0;
  std::optional<Places> m_places;
  std::optional<std::vector<StoreTask>> m_tasks;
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
  std::map<std::string, std::vector<std::string>> m_refused;
  std::vector<StoreInstalled> m_installed;
  // An install the service refused before it became a job.
  std::map<std::string, std::string> m_refusedInstalls;
  std::map<std::string, std::string> m_refusedRemovals;
  Updates m_updates;
  std::map<std::string, std::string> m_refusedUpdates;
  // Jobs that ended before the last look at the updates: the list tells more about them.
  std::set<std::uint32_t> m_settled;
  std::uint32_t m_updatesLook = 0;
};
