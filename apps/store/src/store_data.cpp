#include "store_data.h"

#include "dbus/session_bus.h"

#include <algorithm>
#include <ranges>
#include <utility>

namespace {
  // One answer of the service holds at most this many.
  constexpr std::uint32_t kPart = 200;
  constexpr std::uint32_t kFound = 60;
  constexpr std::uint32_t kSimilar = 24;
} // namespace

StoreData::StoreData(SessionBus& bus, Callbacks callbacks) : m_store(bus), m_callbacks(std::move(callbacks)) {
  m_store.setJobsCallback([this] { m_callbacks.jobs(); });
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
  const bool fresh = catalogue.state == "ready";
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
  m_apps.clear();
  m_askedApps.clear();
  m_lists.clear();
  m_pages.clear();
  m_offers.clear();
}

void StoreData::retry() {
  m_stock = Stock::Loading;
  m_store.refresh();
  m_callbacks.changed();
}

void StoreData::askInstalled() {
  m_store.installed([this](std::optional<std::vector<StoreInstalled>> apps) {
    if (!apps.has_value()) {
      return;
    }
    m_installed = std::move(*apps);
    m_lists.erase("similar:");
    m_callbacks.changed();
  });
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
  const std::string key = "browse:" + order + ":" + place;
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
      m_callbacks.changed();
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
        ids.push_back(app.id);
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
  const auto [it, isNew] = m_pages.try_emplace(id);
  if (isNew) {
    m_store.page(id, [this, id, generation = m_generation](std::optional<StorePage> page) {
      if (generation == m_generation) {
        m_pages[id] = {.answered = true, .value = std::move(page)};
        m_callbacks.changed();
      }
    });
  }
  return it->second.answered ? &it->second.value : nullptr;
}

const std::optional<StoreOffer>* StoreData::offer(const std::string& id) {
  const auto [it, isNew] = m_offers.try_emplace(id);
  if (isNew) {
    m_store.offer(id, [this, id, generation = m_generation](std::optional<StoreOffer> offer) {
      if (generation == m_generation) {
        m_offers[id] = {.answered = true, .value = std::move(offer)};
        m_callbacks.changed();
      }
    });
  }
  return it->second.answered ? &it->second.value : nullptr;
}

const std::optional<std::string>* StoreData::picture(const std::string& address) {
  const auto [it, isNew] = m_pictures.try_emplace(address);
  if (isNew) {
    m_store.picture(address, [this, address](std::string file) {
      m_pictures[address] = {.answered = true, .value = std::move(file)};
      m_callbacks.changed();
    });
  }
  return it->second.answered ? &it->second.value : nullptr;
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
  const auto it = std::ranges::find(m_installed, id, &StoreInstalled::id);
  return it != m_installed.end() ? &*it : nullptr;
}

StoreData::State StoreData::state(const std::string& id) const {
  using Kind = State::Kind;
  const bool here = installed(id) != nullptr;
  if (const auto refused = m_refusedRemovals.find(id); here && refused != m_refusedRemovals.end()) {
    return {.kind = Kind::Installed, .reason = refused->second, .stayed = true};
  }
  if (const auto refused = m_refusedInstalls.find(id); refused != m_refusedInstalls.end()) {
    return {.kind = Kind::Failed, .reason = refused->second};
  }
  // The newest job of the app says it, while it says more than the list of installed apps.
  for (const StoreJob& job : m_store.jobs() | std::views::reverse) {
    if (job.app != id) {
      continue;
    }
    if (!job.ended()) {
      const Kind kind = job.kind == "remove" ? Kind::Removing : job.state == "waiting" ? Kind::Waiting : Kind::Installing;
      return {.kind = kind, .done = job.bytesDone, .total = job.bytesTotal, .job = job.number};
    }
    if (job.state == "failed" && !here) {
      return {.kind = Kind::Failed, .reason = job.reason};
    }
    if (job.state == "failed" && job.kind == "remove") {
      return {.kind = Kind::Installed, .reason = job.reason, .stayed = true};
    }
    break;
  }
  return {.kind = here ? Kind::Installed : Kind::Available};
}

void StoreData::install(const std::string& id) {
  m_refusedInstalls.erase(id);
  m_store.install(id, [this, id](std::string reason) {
    m_refusedInstalls[id] = std::move(reason);
    m_callbacks.jobs();
  });
}

void StoreData::remove(const std::string& id) {
  m_refusedRemovals.erase(id);
  m_store.remove(id, [this, id](std::string reason) {
    m_refusedRemovals[id] = std::move(reason);
    askInstalled();
  });
}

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
  std::erase_if(m_updates.apps, &Update::done);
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

void StoreData::startUpdate(const std::string& id) {
  m_refusedUpdates.erase(id);
  const auto failed = [this, id](std::string reason) {
    m_refusedUpdates[id] = std::move(reason);
    m_callbacks.jobs();
  };
  if (id.empty()) {
    m_store.updateShared(failed);
  } else {
    m_store.update(id, failed);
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
