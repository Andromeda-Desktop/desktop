#include "store_data.h"

#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/process/process.h"
#include "dbus/session_bus.h"
#include "desktop_file.h"
#include "protocols/app_energy_log.h"
#include "protocols/app_opened_log.h"
#include "store_words.h"
#include "util/string_utils.h"

#include <algorithm>
#include <ctime>
#include <fstream>
#include <iterator>
#include <ranges>
#include <utility>

namespace {
  // One answer of the service holds at most this many.
  constexpr std::uint32_t kPart = 200;
  constexpr std::uint32_t kFound = 60;
  constexpr std::uint32_t kSimilar = 24;
  constexpr std::chrono::seconds kPhoneFresh{60};
  constexpr std::chrono::seconds kPhoneRetry{5};
} // namespace

StoreData::StoreData(SessionBus& bus, Callbacks callbacks) : m_bus(bus), m_store(bus), m_callbacks(std::move(callbacks)) {
  m_store.setJobsCallback([this] { jobsMoved(); });
  m_store.setInstalledCallback([this] {
    askInstalled();
    askUpdates();
  });
  m_store.setCatalogueCallback([this](const StoreCatalogue& catalogue) { setCatalogue(catalogue); });
  m_store.catalogue([this](const std::optional<StoreCatalogue>& catalogue) {
    setCatalogue(catalogue.value_or(StoreCatalogue{.state = "failed", .reason = "other"}));
  });
  askInstalled();
  askUpdates();
}

void StoreData::setCatalogue(const StoreCatalogue& catalogue) {
  // The last good list stays in use while a new one loads, and when it fails to.
  const Stock stock = catalogue.apps > 0 && catalogue.state != "loading" ? Stock::Ready
      : catalogue.state == "failed"                                     ? Stock::Failed
      : catalogue.state == "ready"                                      ? Stock::Ready
                                                                        : Stock::Loading;
  if (stock == Stock::Loading && m_stock == Stock::Ready) {
    return;
  }
  // The apps on offer may have changed also when the last fetch failed: a place was turned on or off.
  const bool fresh = catalogue.state == "ready" || (catalogue.state == "failed" && catalogue.apps > 0);
  if (stock == m_stock && !fresh && catalogue.reason == m_stockReason) {
    return;
  }
  m_stock = stock;
  m_stockReason = catalogue.reason;
  if (fresh) {
    forget();
    askUpdates();
  }
  m_callbacks.changed();
}

void StoreData::forget() {
  ++m_generation;
  m_places.reset();
  m_tasks.reset();
  m_sets.reset();
  m_standIns.reset();
  m_together.clear();
  m_apps.clear();
  m_askedApps.clear();
  m_lists.clear();
  m_pages.clear();
  m_offers.clear();
  m_sources.clear();
  m_askingOrigins = false;
  forgetFailures();
}

void StoreData::forgetFailures() {
  std::erase_if(m_offers, [](const auto& offer) { return offer.second.answered && !offer.second.value.has_value(); });
  std::erase_if(m_pictures, [](const auto& picture) {
    return picture.second.answered && picture.second.value.value_or(std::string()).empty();
  });
}

void StoreData::retry() {
  m_stock = Stock::Loading;
  m_store.refresh();
  m_callbacks.changed();
}

void StoreData::askInstalled() {
  m_store.installed([this, ended = endedJobs()](std::optional<std::vector<StoreInstalled>> apps) mutable {
    if (!apps.has_value()) {
      return;
    }
    m_installed = std::move(*apps);
    m_brought.clear();
    // An app that came here another way since then: the refusal is over, also once the app is removed again.
    std::erase_if(m_refusedInstalls, [this](const auto& refusal) { return installed(refusal.first) != nullptr; });
    m_listed = std::move(ended);
    std::erase_if(m_leaving, [this](const std::string& id) { return state(id).kind != State::Kind::Removing; });
    m_lists.erase("similar:");
    for (const auto& [id, sources] : m_sources) {
      askSources(id);
    }
    m_callbacks.changed();
  });
}

void StoreData::askSources(const std::string& id) {
  m_store.sources(id, [this, id, generation = m_generation](std::vector<StoreSource> sources) {
    if (generation == m_generation && !sources.empty()) {
      m_sources[id] = std::move(sources);
      m_callbacks.changed();
    }
  });
}

const std::vector<StoreSource>& StoreData::sources(const std::string& id) {
  const auto [it, isNew] = m_sources.try_emplace(id);
  if (isNew) {
    askSources(id);
  }
  return it->second;
}

StoreSource StoreData::source(const std::string& id) {
  const StoreInstalled* app = installed(id);
  const auto chosen = m_chosen.find(id);
  const std::string wanted = app != nullptr && !leaving(id) ? app->source : chosen != m_chosen.end() ? chosen->second
      : android(id)                                                                      ? "f-droid"
                                                                                         : "flathub";
  StoreSource found{.source = wanted};
  const auto& all = sources(id);
  if (const auto it = std::ranges::find(all, wanted, &StoreSource::source); it != all.end()) {
    found = *it;
  }
  if (const auto it = m_snaps.find(id); wanted == "snap" && app == nullptr && it != m_snaps.end() && it->second.value.has_value()) {
    found = *it->second.value;
  } else if (app == nullptr && !all.empty() && !std::ranges::contains(all, wanted, &StoreSource::source)) {
    found = all.front(); // the wanted place is off or does not have it: an install takes this one
  }
  return found;
}

const std::optional<StoreSource>* StoreData::snap(const std::string& id) {
  const auto [it, isNew] = m_snaps.try_emplace(id);
  if (isNew) {
    m_store.snapOffer(id, [this, id](std::optional<StoreSource> snap) {
      m_snaps[id] = {.answered = true, .value = std::move(snap)};
      m_callbacks.changed();
    });
  }
  return it->second.answered ? &it->second.value : nullptr;
}

const StoreData::Places& StoreData::places() {
  if (!m_places.has_value()) {
    m_places.emplace();
    m_store.places([this, generation = m_generation](Places places) {
      if (generation == m_generation && !places.empty()) {
        m_places = std::move(places);
        m_callbacks.changed();
      }
    });
  }
  return *m_places;
}

const std::vector<StoreTask>& StoreData::tasks() {
  if (!m_tasks.has_value()) {
    m_tasks.emplace();
    m_store.tasks([this, generation = m_generation](std::vector<StoreTask> tasks) {
      if (generation == m_generation && !tasks.empty()) {
        m_tasks = std::move(tasks);
        m_callbacks.changed();
      }
    });
  }
  return *m_tasks;
}

const std::vector<StoreSet>& StoreData::sets() {
  if (!m_sets.has_value()) {
    m_sets.emplace();
    m_store.sets([this, generation = m_generation](std::vector<StoreSet> sets) {
      if (generation == m_generation && !sets.empty()) {
        m_sets = std::move(sets);
        m_callbacks.changed();
      }
    });
  }
  return *m_sets;
}

const std::vector<std::pair<std::string, std::string>>& StoreData::standIns() {
  if (!m_standIns.has_value()) {
    m_standIns.emplace();
    m_store.standIns([this, generation = m_generation](std::vector<std::pair<std::string, std::string>> programs) {
      if (generation == m_generation && !programs.empty()) {
        m_standIns = std::move(programs);
        m_callbacks.changed();
      }
    });
  }
  return *m_standIns;
}

std::optional<std::uint64_t> StoreData::together(const std::vector<std::string>& ids) {
  if (ids.empty()) {
    return std::nullopt;
  }
  const auto [it, isNew] = m_together.try_emplace(ids);
  if (isNew) {
    m_store.together(ids, [this, ids, generation = m_generation](std::optional<std::uint64_t> bytes) {
      if (generation == m_generation) {
        m_together[ids] = bytes;
        m_callbacks.changed();
      }
    });
  }
  return it->second;
}

const StoreTask* StoreData::task(const std::string& id) {
  const auto& all = tasks();
  const auto it = std::ranges::find(all, id, &StoreTask::id);
  return it != all.end() ? &*it : nullptr;
}

std::vector<StoreApp> StoreData::appsOf(const StoreTask& wanted) {
  std::vector<StoreApp> apps;
  bool complete = true;
  for (const std::string& id : wanted.apps) {
    const auto it = m_apps.find(id);
    if (it != m_apps.end()) {
      apps.push_back(it->second);
    } else {
      complete = false;
    }
  }
  if (complete) {
    return apps;
  }
  // The apps of every task in one call: a page shows several tasks, and a place's page the rest.
  std::vector<std::string> ids;
  for (const StoreTask& task : tasks()) {
    for (const std::string& id : task.apps) {
      if (m_askedApps.insert(id).second) {
        ids.push_back(id);
      }
    }
  }
  if (!ids.empty()) {
    m_store.apps(ids, [this, generation = m_generation](std::vector<StoreApp> found) {
      if (generation != m_generation || found.empty()) {
        return;
      }
      for (StoreApp& app : found) {
        m_apps.insert_or_assign(app.id, std::move(app));
      }
      m_callbacks.changed();
    });
  }
  return {};
}

const StoreData::List& StoreData::browse(const std::string& place, const std::string& order, std::uint32_t count) {
  const std::string key = listKey(place, order);
  m_read.insert(key);
  const auto [it, isNew] = m_lists.try_emplace(key);
  List& list = it->second;
  const auto known = static_cast<std::uint32_t>(list.apps.size());
  if (isNew || (!list.loading && known < std::min(count, list.total))) {
    list.loading = true;
    // A shelf of eight asks for few: icons are looked up on disk for each.
    const std::uint32_t part = std::clamp(count - known, 1U, kPart);
    m_store.browse(place, order, known, part,
                   [this, key, generation = m_generation](std::uint32_t total, std::vector<StoreApp> apps) {
      const auto found = m_lists.find(key);
      if (generation != m_generation || found == m_lists.end()) {
        return;
      }
      List& answered = found->second;
      answered.loading = false;
      // An empty part before the end is a failure: the list ends there, so it is not asked for again and again.
      answered.total = apps.empty() ? static_cast<std::uint32_t>(answered.apps.size()) : total;
      std::ranges::move(apps, std::back_inserter(answered.apps));
      m_callbacks.answered(key);
    });
  }
  return list;
}

const StoreData::List& StoreData::search(const std::string& query) {
  const std::string key = "search:" + query;
  const auto [it, isNew] = m_lists.try_emplace(key);
  if (isNew) {
    m_store.search(query, kFound, [this, key, generation = m_generation](std::vector<StoreApp> apps) {
      if (generation == m_generation) {
        m_lists[key] = {.total = static_cast<std::uint32_t>(apps.size()), .apps = std::move(apps), .loading = false};
        m_callbacks.changed();
      }
    });
  }
  return it->second;
}

const StoreData::List& StoreData::similar(const std::string& id) {
  const std::string key = "similar:" + id;
  const auto [it, isNew] = m_lists.try_emplace(key);
  if (isNew) {
    std::vector<std::string> ids;
    if (id.empty()) {
      for (const StoreInstalled& app : m_installed) {
        ids.push_back(app.app.id);
      }
    } else {
      ids.push_back(id);
    }
    if (ids.empty()) {
      it->second.loading = false;
      return it->second;
    }
    m_store.similar(ids, kSimilar, [this, key, generation = m_generation](std::vector<StoreApp> apps) {
      if (generation == m_generation) {
        m_lists[key] = {.total = static_cast<std::uint32_t>(apps.size()), .apps = std::move(apps), .loading = false};
        m_callbacks.changed();
      }
    });
  }
  return it->second;
}

const std::optional<StorePage>* StoreData::page(const std::string& id) {
  m_read.insert(pageKey(id));
  const auto [it, isNew] = m_pages.try_emplace(id);
  if (isNew) {
    m_store.page(id, [this, id, generation = m_generation](std::optional<StorePage> page) {
      if (generation == m_generation) {
        m_pages[id] = {.answered = true, .value = std::move(page)};
        m_callbacks.answered(pageKey(id));
      }
    });
  }
  return it->second.answered ? &it->second.value : nullptr;
}

const std::optional<StoreOffer>* StoreData::offer(const std::string& id) {
  m_read.insert(offerKey(id));
  const auto [it, isNew] = m_offers.try_emplace(id);
  if (isNew) {
    m_store.offer(id, [this, id, generation = m_generation](std::optional<StoreOffer> offer) {
      if (generation == m_generation) {
        m_offers[id] = {.answered = true, .value = std::move(offer)};
        m_callbacks.answered(offerKey(id));
      }
    });
  }
  return it->second.answered ? &it->second.value : nullptr;
}

const std::optional<std::string>* StoreData::picture(const std::string& address) {
  const auto [it, isNew] = m_pictures.try_emplace(address);
  if (isNew) {
    m_waiting.push_back(address);
    fetchPictures();
  }
  return it->second.answered ? &it->second.value : nullptr;
}

void StoreData::fetchPictures() {
  constexpr std::size_t kTogether = 6;
  while (m_fetching < kTogether && !m_waiting.empty()) {
    const std::string address = std::move(m_waiting.front());
    m_waiting.pop_front();
    ++m_fetching;
    m_store.picture(address, [this, address](std::string file) {
      --m_fetching;
      m_pictures[address] = {.answered = true, .value = std::move(file)};
      fetchPictures();
      m_callbacks.answered(pictureKey(address));
    });
  }
}

void StoreData::forgetWaiting() {
  for (const std::string& address : m_waiting) {
    m_pictures.erase(address);
  }
  m_waiting.clear();
}

const StoreData::Origins* StoreData::origins() {
  // What was known stays on the page until the new answer is in.
  if (!m_askingOrigins) {
    m_askingOrigins = true;
    m_store.origins([this, at = m_generation](std::vector<StoreOrigin> places) {
      m_store.ownCatalogues([this, at, places = std::move(places)](std::vector<StoreOrigin> own) {
        if (at == m_generation) {
          m_origins = Origins{.places = places, .own = std::move(own)};
          m_callbacks.changed();
        }
      });
    });
  }
  return m_origins.has_value() ? &*m_origins : nullptr;
}

void StoreData::setOrigin(const std::string& id, bool on) {
  m_store.setOrigin(id, on, [this](const std::string& reason) { originChanged(reason); });
}

void StoreData::addCatalogue(const std::string& link) {
  if (m_adding) {
    return;
  }
  m_adding = true;
  m_originFailure.clear();
  m_callbacks.changed();
  m_store.addCatalogue(link, [this](const std::string& reason) {
    m_adding = false;
    originChanged(reason, true);
  });
}

void StoreData::removeCatalogue(const std::string& address) {
  m_store.removeCatalogue(address, [this](const std::string& reason) { originChanged(reason); });
}

void StoreData::originChanged(const std::string& reason, bool adding) {
  m_originFailure = reason;
  m_failedToAdd = adding;
  // Every list may have other apps now.
  forget();
  m_callbacks.changed();
}

StoreData::Opinions StoreData::opinions() {
  if (!m_opinions.has_value()) {
    m_opinions = Opinions::Unknown;
    m_store.opinions([this](const std::string& answer) {
      m_opinions = answer == "yes" ? Opinions::Yes
          : answer == "no"         ? Opinions::No
          : answer == "unasked"    ? Opinions::Unasked
                                   : Opinions::Unknown;
      m_callbacks.changed();
    });
  }
  return *m_opinions;
}

void StoreData::allowOpinions(bool yes) {
  m_store.allowOpinions(yes, [this, yes] {
    m_opinions = yes ? Opinions::Yes : Opinions::No;
    m_downloads.clear();
    m_ratings.clear();
    m_callbacks.changed();
  });
}

const std::optional<StoreDownloads>* StoreData::downloads(const std::string& id) {
  if (opinions() != Opinions::Yes || !rated(id)) {
    return nullptr;
  }
  const auto [it, isNew] = m_downloads.try_emplace(id);
  if (isNew) {
    m_store.downloads(id, [this, id](std::optional<StoreDownloads> downloads) {
      m_downloads[id] = {.answered = true, .value = downloads};
      m_callbacks.changed();
    });
  }
  return it->second.answered ? &it->second.value : nullptr;
}

const std::optional<StoreRatings>* StoreData::ratings(const std::string& id) {
  if (opinions() != Opinions::Yes || !rated(id)) {
    return nullptr;
  }
  const auto [it, isNew] = m_ratings.try_emplace(id);
  if (isNew) {
    askRatings(id);
  }
  return it->second.answered ? &it->second.value : nullptr;
}

void StoreData::askRatings(const std::string& id) {
  m_store.reviews(id, [this, id](std::optional<StoreRatings> ratings) {
    m_ratings[id] = {.answered = true, .value = std::move(ratings)};
    m_callbacks.changed();
  });
}

void StoreData::writeReview(const std::string& id, const StoreReview& review, std::function<void(std::string)> done) {
  m_store.writeReview(id, review, [this, id, done = std::move(done)](std::string reason) {
    askRatings(id); // the page keeps the old ones until then, so it does not jump
    done(std::move(reason));
  });
}

void StoreData::takeBackReview(const std::string& id, std::function<void(std::string)> done) {
  m_store.takeBackReview(id, [this, id, done = std::move(done)](std::string reason) {
    askRatings(id); // the page keeps the old ones until then, so it does not jump
    done(std::move(reason));
  });
}

std::optional<std::vector<std::string>> StoreData::reach(const std::string& id) {
  const StoreInstalled* app = installed(id);
  if (app == nullptr || leaving(id)) {
    // Only the page of an app offers another place, so only a chosen one is asked about.
    const bool known = m_chosen.contains(id) || m_sources.contains(id);
    if (const StoreSource from = known ? source(id) : StoreSource{.source = "flathub"}; from.source != "flathub") {
      return std::vector<std::string>{from.sandboxed ? "snap" : "full"};
    }
    const auto* offered = offer(id);
    return offered != nullptr && offered->has_value() ? std::optional((*offered)->permissions) : std::nullopt;
  }
  if (app->source != "flathub") {
    return app->permissions;
  }
  // The version on this computer, not the newest one, with what was taken from it: its switch stays to give it back.
  std::vector<std::string> words = app->permissions;
  for (const std::string& word : refused(id)) {
    if (!std::ranges::contains(words, word) && !std::ranges::contains(words, word + ":ro")) {
      words.push_back(word);
    }
  }
  return words;
}

const std::vector<std::string>& StoreData::refused(const std::string& id) {
  const auto [it, isNew] = m_refused.try_emplace(id);
  if (isNew) {
    m_store.refused(id, [this, id](std::vector<std::string> words) {
      if (words != m_refused[id]) {
        m_refused[id] = std::move(words);
        m_callbacks.changed();
      }
    });
  }
  return it->second;
}

void StoreData::refuse(const std::string& id, const std::vector<std::string>& words, bool refuse) {
  std::vector<std::string>& known = m_refused[id];
  for (const std::string& word : words) {
    std::erase(known, word);
    if (refuse) {
      known.push_back(word);
    }
    m_store.refuse(id, word, refuse, [this, id](const std::string& /*reason*/) {
      // The switch goes back to what the file says.
      m_refused.erase(id);
      m_callbacks.changed();
    });
  }
}

const StoreInstalled* StoreData::installed(const std::string& id) const {
  const auto it = std::ranges::find(m_installed, id, [](const StoreInstalled& a) -> const std::string& { return a.app.id; });
  return it != m_installed.end() ? &*it : nullptr;
}

StoreData::State StoreData::state(const std::string& id) const {
  using Kind = State::Kind;
  const bool here = installed(id) != nullptr;
  if (const auto refused = m_refusedRemovals.find(id); here && refused != m_refusedRemovals.end()) {
    return {.kind = Kind::Installed, .reason = refused->second, .stayed = true};
  }
  if (const auto refused = m_refusedInstalls.find(id); !here && refused != m_refusedInstalls.end()) {
    return {.kind = Kind::Failed, .reason = refused->second};
  }
  // The newest job of the app says it, while it says more than the list of installed apps.
  for (const StoreJob& job : m_store.jobs() | std::views::reverse) {
    if (job.app != id) {
      continue;
    }
    if (!job.ended()) {
      const Kind kind = job.kind == "remove" ? Kind::Removing : job.state == "waiting" ? Kind::Waiting : Kind::Installing;
      return {.kind = kind, .done = job.bytesDone, .total = job.bytesTotal, .job = job.number, .source = job.source,
              .fixed = job.source == "system" && job.state == "running"};
    }
    if (job.state == "failed" && !here) {
      return {.kind = Kind::Failed, .reason = job.reason, .source = job.source};
    }
    if (job.state == "failed" && job.kind == "remove") {
      return {.kind = Kind::Installed, .reason = job.reason, .stayed = true, .source = job.source};
    }
    break;
  }
  return {.kind = here ? Kind::Installed : Kind::Available};
}

void StoreData::install(const std::string& id) {
  m_refusedInstalls.erase(id);
  const auto refused = [this, id](std::string reason) {
    m_refusedInstalls[id] = std::move(reason);
    m_callbacks.jobs();
  };
  const std::string from = m_chosen.contains(id) ? source(id).source : std::string();
  if (from.empty() || from == "flathub" || android(id)) {
    m_store.install(id, refused);
  } else {
    m_store.installFrom(id, from, refused);
  }
}

void StoreData::tryOut(const std::string& id) {
  m_refusedInstalls.erase(id);
  m_store.tryOut(id, [this, id](std::string reason) {
    m_refusedInstalls[id] = std::move(reason);
    m_callbacks.jobs();
  });
}

void StoreData::keepTried(const std::string& id) {
  m_store.keepTried(id, [this](const std::string& /*reason*/) { askInstalled(); });
}

void StoreData::remove(const std::vector<std::string>& ids, bool ownFiles) {
  m_removed = ids;
  for (const std::string& id : ids) {
    m_refusedRemovals.erase(id);
  }
  m_store.removeSoon(ids, ownFiles, kUndo, [this, ids](const std::string& reason) {
    for (const std::string& id : ids) {
      m_refusedRemovals[id] = reason;
      if (const StoreInstalled* app = installed(id); app != nullptr) {
        m_callbacks.stayed(app->app.name, true);
      }
    }
    askInstalled();
  });
}

void StoreData::undoRemove() {
  for (const std::string& id : std::exchange(m_removed, {})) {
    if (const State now = state(id); now.kind == State::Kind::Removing) {
      m_store.cancel(now.job);
    }
  }
}

bool StoreData::leaving(const std::string& id) const { return m_leaving.contains(id); }

void StoreData::jobsMoved() {
  std::set<std::string> leaving;
  std::set<std::string> seen;
  std::vector<std::pair<std::string, bool>> stayed;
  bool askAgain = false;
  for (const StoreJob& job : m_store.jobs()) {
    // A version that came since the page was drawn wants more: the page asks again what that is.
    if (job.kind == "install" && job.state == "failed" && job.reason == "permissions" && m_askedAgain.insert(job.number).second) {
      m_offers.erase(job.app);
      (void)offer(job.app);
      askAgain = true;
    }
  }
  for (const StoreJob& job : m_store.jobs() | std::views::reverse) {
    if (!seen.insert(job.app).second || job.kind != "remove") {
      continue;
    }
    if (!job.ended() || (job.state == "done" && !m_listed.contains(job.number))) {
      leaving.insert(job.app);
    } else if (const StoreInstalled* app = installed(job.app); app != nullptr && m_leaving.contains(job.app)) {
      stayed.emplace_back(app->app.name, job.state == "failed");
    }
  }
  if (leaving == m_leaving) {
    askAgain ? m_callbacks.changed() : m_callbacks.jobs();
    return;
  }
  m_leaving = std::move(leaving);
  m_callbacks.changed();
  for (const auto& [name, failed] : stayed) {
    m_callbacks.stayed(name, failed);
  }
}

void StoreData::askUse() {
  // Two small text files; the battery's one holds ten days of hours.
  const auto text = [](const std::string& path) {
    std::ifstream in(path);
    return std::string(std::istreambuf_iterator<char>(in), {});
  };
  m_use = {};
  m_ownFiles.clear();
  AppOpenedLog opened;
  opened.parse(text(appOpenedPath()));
  m_use.since = opened.since();
  m_use.opened = opened.days();
  AppEnergyLog energy;
  energy.parse(text(appEnergyPath()));
  constexpr std::int64_t kWeek = 7 * 24 * 3600;
  const auto apps = energy.wattHours(std::time(nullptr), kWeek);
  double all = 0.0;
  for (const auto& [name, wattHours] : apps) {
    all += wattHours;
  }
  if (all <= 0.0) {
    return;
  }
  for (const auto& [name, wattHours] : apps) {
    m_use.battery[StringUtils::toLower(store_words::appOfUnit(name))] += wattHours / all;
  }
}

double StoreData::batteryOf(const std::string& id) const {
  // A window can go by another name than its app; the app's desktop file knows it.
  std::string window;
  const StoreInstalled* app = installed(id);
  if (GDesktopAppInfo* file = desktopFile(app != nullptr ? app->launch : id)) {
    const char* name = g_desktop_app_info_get_startup_wm_class(file);
    window = name != nullptr ? StringUtils::toLower(name) : std::string();
    g_object_unref(file);
  }
  const std::string own = StringUtils::toLower(id);
  double part = 0.0;
  for (const std::string& name : {own, window == own ? std::string() : window}) {
    if (const auto it = m_use.battery.find(name); !name.empty() && it != m_use.battery.end()) {
      part += it->second;
    }
  }
  return part;
}

std::optional<std::uint64_t> StoreData::ownFiles(const std::vector<std::string>& ids) {
  std::vector<std::string> unknown;
  std::uint64_t bytes = 0;
  bool complete = true;
  for (const std::string& id : ids) {
    const auto [it, isNew] = m_ownFiles.try_emplace(id);
    if (isNew) {
      unknown.push_back(id);
    }
    complete = complete && it->second.has_value();
    bytes += it->second.value_or(0);
  }
  if (!unknown.empty()) {
    m_store.ownFiles(unknown, [this, unknown](const std::vector<std::uint64_t>& sizes) {
      for (std::size_t i = 0; i < unknown.size(); ++i) {
        m_ownFiles[unknown[i]] = i < sizes.size() ? sizes[i] : 0;
      }
      m_callbacks.changed();
    });
  }
  return complete ? std::optional(bytes) : std::nullopt;
}

const StoreData::List& StoreData::listed(const std::vector<std::string>& ids) {
  std::string key = "ids:";
  for (const std::string& id : ids) {
    key += id + " ";
  }
  const auto [it, isNew] = m_lists.try_emplace(key);
  if (isNew) {
    m_store.apps(ids, [this, key, generation = m_generation](std::vector<StoreApp> apps) {
      if (generation == m_generation) {
        m_lists[key] = {.total = static_cast<std::uint32_t>(apps.size()), .apps = std::move(apps), .loading = false};
        m_callbacks.changed();
      }
    });
  }
  return it->second;
}

void StoreData::followPhone() {
  if (m_phoneApps != nullptr) {
    return;
  }
  m_phoneApps = std::make_unique<PhoneApps>(&m_bus, "android-store", [this] { phoneMoved(); });
  m_link = std::make_unique<LinkLockClient>(m_bus);
  m_link->setChangeCallback([this] { m_phoneApps->setDevices(m_link->devices()); });
  askRunner({});
}

void StoreData::askRunner(std::function<void()> done) {
  BlockingPool::instance().run<Runner>(
      m_alive,
      [] {
        const auto parts = process::runSync({"droiduin", "component", "list"});
        return !parts ? Runner::None : parts.out.contains("arm64-bridge") ? Runner::PhoneOnly : Runner::Plain;
      },
      [this, done = std::move(done)](Runner runner) {
        if (std::exchange(m_runner, runner) != runner) {
          m_callbacks.changed();
        } else if (done) {
          done();
        }
      }
  );
}

void StoreData::phoneMoved() {
  const auto& phone = m_phoneApps->phone();
  const auto seen = phone ? std::optional(std::pair(phone->id, phone->access)) : std::nullopt;
  if (std::exchange(m_phoneSeen, seen) != seen) {
    m_callbacks.changed();
  } else {
    m_callbacks.jobs();
  }
}

void StoreData::readPhoneAgain(const std::string& query) {
  if (std::exchange(m_phoneQuery, query) == query || !m_phoneApps->phone()) {
    return;
  }
  using Access = PhoneApps::Access;
  const Access access = m_phoneApps->phone()->access;
  const auto now = std::chrono::steady_clock::now();
  if (access != Access::Loading && access != Access::Asked && now - m_phoneRead > (access == Access::Ready ? kPhoneFresh : kPhoneRetry)) {
    m_phoneRead = now;
    DeferredCall::callLaterIfAlive(m_alive, [this] { m_phoneApps->read(); }); // not while a page is built
  }
}

std::optional<StoreData::OnPhone> StoreData::onPhone(const std::string& query, const List& found) {
  followPhone();
  readPhoneAgain(query);
  const auto& phone = m_phoneApps->phone();
  if (m_runner == Runner::None || !phone || phone->access != PhoneApps::Access::Ready) {
    return std::nullopt;
  }
  const android::PhoneApp* app = android::named(phone->apps, query);
  if (app == nullptr) {
    return std::nullopt;
  }
  const std::string name = android::plainName(app->name);
  const auto same = [&](const StoreApp& other) {
    return other.id == "apk/" + app->package || android::plainName(other.name) == name;
  };
  return std::ranges::any_of(found.apps, same) ? std::nullopt : std::optional(OnPhone{.phone = phone->name, .app = *app});
}

StoreData::Bringing StoreData::bringing(const android::PhoneApp& app) const {
  using Step = Bringing::Step;
  if (installed("apk/" + app.package) != nullptr) {
    return {.step = Step::Here};
  }
  if (const auto* now = m_phoneApps->bringing(app.package)) {
    return {.step = now->installing ? Step::Installing : Step::Copying,
            .percent = now->total == 0 ? 0 : now->bytes * 100 / now->total};
  }
  if (m_brought.contains(app.package)) {
    return {.step = Step::Installing};
  }
  const auto failed = m_notBrought.find(app.package);
  return {.failure = failed != m_notBrought.end() ? failed->second : PhoneApps::Failure::None,
          .runs = android::runsHere(app, m_runner == Runner::PhoneOnly),
          .could = android::runsHere(app, true)};
}

void StoreData::bring(const std::string& package) {
  m_notBrought.erase(package);
  m_phoneApps->bring(package, [this, package, alive = m_callbacks.stayAlive()](PhoneApps::Failure failure) {
    if (failure != PhoneApps::Failure::None) {
      m_notBrought[package] = failure;
      return;
    }
    m_brought.insert(package);
    askInstalled();
  });
}

void StoreData::stopBringing(const std::string& package) { m_phoneApps->stop(package); }

void StoreData::find(const std::string& id, std::function<void(const std::string& id)> done) {
  constexpr std::string_view kSuffix = ".desktop";
  if (!id.ends_with(kSuffix)) {
    done(id);
    return;
  }
  const std::string plain = id.substr(0, id.size() - kSuffix.size());
  m_store.apps({id, plain}, [id, plain, done = std::move(done)](const std::vector<StoreApp>& apps) {
    const bool old = !std::ranges::contains(apps, id, &StoreApp::id) && std::ranges::contains(apps, plain, &StoreApp::id);
    done(old ? plain : id);
  });
}

void StoreData::cancel(const std::string& id) {
  if (const State now = state(id); now.busy()) {
    m_store.cancel(now.job);
  }
}

const StoreData::Update* StoreData::update(const std::string& id) const {
  const auto it = std::ranges::find(m_updates.apps, id, [](const Update& u) -> const std::string& { return u.about.app.id; });
  return it != m_updates.apps.end() ? &*it : nullptr;
}

std::size_t StoreData::updatesReady() const {
  const auto ready = std::ranges::count_if(m_updates.apps, [](const Update& u) { return !u.done && !u.about.kept; });
  return static_cast<std::size_t>(ready) + (m_updates.sharedParts > 0 && !m_updates.sharedDone ? 1 : 0);
}

std::set<std::uint32_t> StoreData::endedJobs() const {
  std::set<std::uint32_t> ended;
  for (const StoreJob& job : m_store.jobs()) {
    if (job.ended()) {
      ended.insert(job.number);
    }
  }
  return ended;
}

void StoreData::askUpdates() {
  // Only the answer to the latest question counts.
  const std::uint32_t look = ++m_updatesLook;
  m_store.updates([this, look, ended = endedJobs()](std::optional<StoreUpdates> found, std::string reason) {
    if (look != m_updatesLook) {
      return;
    }
    m_updates.loading = false;
    m_updates.reason = std::move(reason);
    if (found.has_value()) {
      setUpdates(std::move(*found));
      m_settled = ended;
    }
    m_callbacks.changed();
  });
  m_store.updated([this](std::vector<StoreUpdated> apps) {
    m_updates.lately = std::move(apps);
    m_callbacks.changed();
  });
}

void StoreData::setUpdates(StoreUpdates found) {
  std::vector<Update> rows;
  // What was on the list keeps its place, so nothing moves under the pointer.
  for (Update& row : m_updates.apps) {
    const auto still = std::ranges::find(found.apps, row.about.app.id, [](const StoreUpdate& u) { return u.app.id; });
    if (still != found.apps.end()) {
      rows.push_back({.about = std::move(*still)});
      found.apps.erase(still);
    } else if (row.done || updateState(row.about.app.id).kind == State::Kind::Installed) {
      row.done = true;
      rows.push_back(std::move(row));
    }
  }
  std::ranges::sort(found.apps, {}, [](const StoreUpdate& u) { return u.app.name; });
  for (StoreUpdate& fresh : found.apps) {
    rows.push_back({.about = std::move(fresh)});
  }
  m_updates.apps = std::move(rows);
  if (found.sharedParts > 0) {
    m_updates.sharedParts = found.sharedParts;
    m_updates.sharedBytes = found.sharedBytes;
    m_updates.sharedDone = false;
  } else if (m_updates.sharedParts > 0) {
    // They came with their own update, or along with an app's.
    m_updates.sharedDone = true;
  }
}

void StoreData::tidyUpdates() {
  std::erase_if(m_updates.apps, [](const Update& update) { return update.done; });
  if (m_updates.sharedDone) {
    m_updates.sharedParts = 0;
    m_updates.sharedDone = false;
  }
}

StoreData::State StoreData::updateState(const std::string& id) const {
  using Kind = State::Kind;
  if (const auto refused = m_refusedUpdates.find(id); refused != m_refusedUpdates.end()) {
    return {.kind = Kind::Failed, .reason = refused->second};
  }
  for (const StoreJob& job : m_store.jobs() | std::views::reverse) {
    if (job.app != id || (job.kind != "update" && job.kind != "back" && job.kind != "shared")) {
      continue;
    }
    if (!job.ended()) {
      return {.kind = job.state == "waiting" ? Kind::Waiting : Kind::Installing, .done = job.bytesDone,
              .total = job.bytesTotal, .job = job.number};
    }
    // It wants more than was allowed: once the list was looked at again, the row asks about that.
    if (job.state == "failed" && job.reason == "permissions" && m_settled.contains(job.number)) {
      break;
    }
    if (job.state == "failed") {
      return {.kind = Kind::Failed, .reason = job.reason};
    }
    if (job.state == "done" && job.kind != "back" && !m_settled.contains(job.number)) {
      return {.kind = Kind::Installed};
    }
    break;
  }
  return {};
}

void StoreData::startUpdate(const std::string& id, const std::vector<std::string>& accepted) {
  m_refusedUpdates.erase(id);
  m_accepted[id] = accepted;
  const auto failed = [this, id](std::string reason) {
    m_refusedUpdates[id] = std::move(reason);
    m_callbacks.jobs();
  };
  if (id.empty()) {
    m_store.updateShared(failed);
  } else {
    m_store.update(id, accepted, failed);
  }
}

void StoreData::goBack(const std::string& id) {
  m_refusedUpdates.erase(id);
  m_store.goBack(id, [this, id](std::string reason) {
    m_refusedUpdates[id] = std::move(reason);
    m_callbacks.jobs();
  });
}

void StoreData::keep(const std::string& id, bool keep) {
  // The row takes its new place at once; the next look says whether it holds.
  const auto it = std::ranges::find(m_updates.apps, id, [](const Update& u) { return u.about.app.id; });
  if (it != m_updates.apps.end()) {
    it->about.kept = keep;
    m_callbacks.changed();
  }
  m_store.keep(id, keep, [this] { askUpdates(); });
}

void StoreData::cancelUpdate(const std::string& id) {
  if (const State now = updateState(id); now.busy()) {
    m_store.cancel(now.job);
  }
}
