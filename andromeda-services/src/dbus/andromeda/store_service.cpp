#include "dbus/andromeda/store_service.h"

#include "core/log.h"
#include "dbus/session_bus.h"

#include <algorithm>
#include <chrono>
#include <map>
#include <numeric>
#include <sdbus-c++/IProxy.h>
#include <sdbus-c++/Types.h>
#include <utility>

namespace {

  constexpr Logger kLog("store");
  constexpr auto kName = "org.andromeda.Store1";
  const sdbus::ServiceName kService{kName};
  const sdbus::ObjectPath kPath{"/org/andromeda/Store1"};
  constexpr auto kPropertiesInterface = "org.freedesktop.DBus.Properties";
  // A search reads the disk only, after the service started. An offer waits for Flathub.
  constexpr auto kSearchTimeout = std::chrono::seconds(10);
  constexpr auto kOfferTimeout = std::chrono::seconds(60);
  // Screenshots are megabytes, and the service fetches them.
  constexpr auto kPictureTimeout = std::chrono::seconds(60);
  // Every source answers with its whole list.
  constexpr auto kUpdatesTimeout = std::chrono::seconds(120);

  using VariantMap = std::map<std::string, sdbus::Variant>;
  using JobRow = sdbus::Struct<std::uint32_t, std::string, std::string, std::string, std::uint64_t, std::uint64_t, std::string,
                               std::string, std::string>;

  template <typename T> T field(const VariantMap& map, const std::string& key) {
    const auto it = map.find(key);
    return it != map.end() && it->second.containsValueOfType<T>() ? it->second.get<T>() : T{};
  }

  std::vector<StoreJob> jobsFrom(const sdbus::Variant& value) {
    std::vector<StoreJob> jobs;
    for (const auto& row : value.get<std::vector<JobRow>>()) {
      jobs.push_back({.number = row.get<0>(), .kind = row.get<1>(), .app = row.get<2>(), .state = row.get<3>(),
                      .bytesDone = row.get<4>(), .bytesTotal = row.get<5>(), .reason = row.get<6>(),
                      .message = row.get<7>(), .source = row.get<8>()});
    }
    return jobs;
  }

  StoreApp appFrom(const VariantMap& row) {
    return {.id = field<std::string>(row, "id"), .name = field<std::string>(row, "name"),
            .summary = field<std::string>(row, "summary"), .developer = field<std::string>(row, "developer"),
            .verified = field<bool>(row, "verified"), .icon = field<std::string>(row, "icon"),
            .iconAddress = field<std::string>(row, "icon-address"), .insteadOf = field<std::string>(row, "instead-of"), .version = field<std::string>(row, "version"),
            .released = field<std::int64_t>(row, "released")};
  }

  std::vector<StoreApp> appsFrom(const std::vector<VariantMap>& rows) {
    std::vector<StoreApp> apps;
    apps.reserve(rows.size());
    for (const VariantMap& row : rows) {
      apps.push_back(appFrom(row));
    }
    return apps;
  }

  StoreCatalogue catalogueFrom(const sdbus::Variant& value) {
    using Row = sdbus::Struct<std::string, std::uint32_t, std::int64_t, std::string, std::string>;
    const auto row = value.get<Row>();
    return {.state = row.get<0>(), .apps = row.get<1>(), .reason = row.get<3>()};
  }

  // Flatpak's name for a source of its own can be anything; the other places have theirs.
  std::string sourceOf(const VariantMap& row) {
    const auto source = field<std::string>(row, "source");
    return source == "system" || source == "snap" || source == "file" ? source : "flathub";
  }

  StoreFile fileFrom(const VariantMap& row) {
    using Names = std::vector<std::string>;
    const auto text = [&row](const char* key) { return field<std::string>(row, key); };
    return {.kind = text("kind"), .name = text("name"), .summary = text("summary"), .maker = text("maker"),
            .version = text("version"), .package = text("package"), .homepage = text("homepage"), .icon = text("icon"),
            .size = field<std::uint64_t>(row, "size"), .cut = field<bool>(row, "cut"),
            .whole = field<std::uint64_t>(row, "whole"), .noApp = field<bool>(row, "no-app"),
            .updates = field<bool>(row, "updates"), .host = text("host"), .page = text("page"), .system = text("system"),
            .stamp = text("stamp"), .fits = text("fits"), .store = text("store"), .storeVersion = text("store-version"),
            .storeRelation = text("store-relation"), .storeHere = field<bool>(row, "store-here"), .here = text("here"),
            .hereId = text("here-id"), .hereLaunch = text("here-launch"), .relation = text("relation"),
            .signature = text("signature"), .otherMaker = field<bool>(row, "other-maker"),
            .guarded = field<bool>(row, "guarded"), .why = text("why"),
            .accept = field<Names>(row, "accept"), .adds = field<Names>(row, "adds"), .renews = field<Names>(row, "renews"),
            .removes = field<Names>(row, "removes"), .missing = field<Names>(row, "missing"),
            .download = field<std::uint64_t>(row, "download")};
  }

  StoreSource sourceFrom(const VariantMap& row) {
    return {.source = field<std::string>(row, "source"), .name = field<std::string>(row, "name"),
            .version = field<std::string>(row, "version"), .downloadBytes = field<std::uint64_t>(row, "download"),
            .installedBytes = field<std::uint64_t>(row, "bytes"), .here = field<bool>(row, "here"),
            .publisher = field<std::string>(row, "publisher"), .verified = field<bool>(row, "verified"),
            .sandboxed = field<bool>(row, "sandboxed")};
  }

} // namespace

std::string StoreService::reasonOf(const std::string& errorName, const std::string& message) {
  if (errorName == "org.andromeda.Store1.Error.UnknownApp") {
    return "gone";
  }
  const std::size_t colon = message.find(": ");
  return errorName == "org.andromeda.Store1.Error.Failed" && colon != std::string::npos ? message.substr(0, colon) : "other";
}

StoreBusService::StoreBusService(SessionBus& bus) : m_proxy(sdbus::createProxy(bus.connection(), kService, kPath)) {
  m_proxy->uponSignal("PropertiesChanged")
      .onInterface(kPropertiesInterface)
      .call([this](const std::string& iface, const VariantMap& changed, const std::vector<std::string>& /*invalidated*/) {
        if (iface != kName) {
          return;
        }
        try {
          if (const auto jobs = changed.find("Jobs"); jobs != changed.end()) {
            setJobs(jobsFrom(jobs->second));
          }
          if (const auto state = changed.find("CatalogueState"); state != changed.end() && m_onCatalogue) {
            m_onCatalogue(catalogueFrom(state->second));
          }
        } catch (const sdbus::Error& e) {
          kLog.warn("store jobs: {}", e.what());
        }
      });
  m_proxy->uponSignal("InstalledChanged").onInterface(kName).call([this] {
    if (m_onInstalled) {
      m_onInstalled();
    }
  });
  // Follows the service without starting it: jobs of a store that runs already show, one that left takes them along.
  m_owner = NameOwnerWatch::name(
      bus.connection(), kName,
      [this](const std::string& /*name*/, const std::string& /*oldOwner*/, const std::string& owner) {
        if (owner.empty()) {
          for (const auto& batch : m_batches) {
            batch->failed("other", "the store stopped");
            batch->jobs.clear();
          }
          setJobs({});
          settleBatches();
        } else {
          loadJobs();
        }
      }
  );
}

StoreBusService::~StoreBusService() = default;

void StoreBusService::setJobs(std::vector<StoreJob> jobs) {
  if (jobs.empty() && m_jobs.empty()) {
    return;
  }
  m_jobs = std::move(jobs);
  settleBatches();
  if (m_onJobs) {
    m_onJobs();
  }
}

void StoreBusService::loadJobs() {
  const std::weak_ptr<int> alive = m_alive;
  try {
    m_proxy->callMethodAsync("Get")
        .onInterface(kPropertiesInterface)
        .withArguments(std::string(kName), std::string("Jobs"))
        .uponReplyInvoke([this, alive](std::optional<sdbus::Error> error, const sdbus::Variant& value) {
          if (alive.expired()) {
            return;
          }
          if (error.has_value()) {
            kLog.debug("store jobs: {}", error->what());
            return;
          }
          try {
            setJobs(jobsFrom(value));
          } catch (const sdbus::Error& e) {
            kLog.warn("store jobs: {}", e.what());
          }
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("store jobs: {}", e.what());
  }
}

void StoreBusService::search(
    const std::string& query, std::uint32_t limit, std::function<void(std::vector<StoreApp>)> done
) {
  const std::weak_ptr<int> alive = m_alive;
  try {
    m_proxy->callMethodAsync("Search")
        .onInterface(kName)
        .withTimeout(kSearchTimeout)
        .withArguments(query, limit)
        .uponReplyInvoke([alive, done](std::optional<sdbus::Error> error, const std::vector<VariantMap>& rows) {
          if (alive.expired()) {
            return;
          }
          if (error.has_value()) {
            kLog.debug("store search: {}", error->what());
          }
          done(appsFrom(rows));
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("store search: {}", e.what());
    done({});
  }
}

void StoreBusService::offer(const std::string& id, std::function<void(std::optional<StoreOffer>)> done) {
  const std::weak_ptr<int> alive = m_alive;
  try {
    m_proxy->callMethodAsync("Offer")
        .onInterface(kName)
        .withTimeout(kOfferTimeout)
        .withArguments(id)
        .uponReplyInvoke([alive, done](std::optional<sdbus::Error> error, std::uint64_t download, std::uint64_t installed,
                                       std::uint64_t shared, const std::vector<std::string>& permissions) {
          if (alive.expired()) {
            return;
          }
          if (error.has_value()) {
            kLog.debug("store offer: {}", error->what());
            done(std::nullopt);
            return;
          }
          done(StoreOffer{.downloadBytes = download, .installedBytes = installed, .sharedBytes = shared,
                          .permissions = permissions});
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("store offer: {}", e.what());
    done(std::nullopt);
  }
}

void StoreBusService::catalogue(std::function<void(std::optional<StoreCatalogue>)> done) {
  const std::weak_ptr<int> alive = m_alive;
  try {
    m_proxy->callMethodAsync("Get")
        .onInterface(kPropertiesInterface)
        .withTimeout(kSearchTimeout)
        .withArguments(std::string(kName), std::string("CatalogueState"))
        .uponReplyInvoke([alive, done](std::optional<sdbus::Error> error, const sdbus::Variant& value) {
          if (alive.expired()) {
            return;
          }
          if (error.has_value()) {
            kLog.warn("store catalogue: {}", error->what());
            done(std::nullopt);
            return;
          }
          try {
            done(catalogueFrom(value));
          } catch (const sdbus::Error& e) {
            kLog.warn("store catalogue: {}", e.what());
            done(std::nullopt);
          }
        });
  } catch (const sdbus::Error& e) {
    kLog.warn("store catalogue: {}", e.what());
    done(std::nullopt);
  }
}

void StoreBusService::install(const std::string& id, Failed failed) {
  const std::weak_ptr<int> alive = m_alive;
  const auto refused = [failed, id](const sdbus::Error& e) {
    kLog.warn("install {}: {}", id, e.what());
    failed(reasonOf(e.getName(), e.getMessage()));
  };
  try {
    m_proxy->callMethodAsync("Install").onInterface(kName).withArguments(id).uponReplyInvoke(
        [alive, refused](std::optional<sdbus::Error> error, std::uint32_t /*job*/) {
          if (!alive.expired() && error.has_value()) {
            refused(*error);
          }
        }
    );
  } catch (const sdbus::Error& e) {
    refused(e);
  }
}

void StoreBusService::cancel(std::uint32_t job) {
  try {
    m_proxy->callMethodAsync("Cancel").onInterface(kName).withArguments(job).uponReplyInvoke(
        [](std::optional<sdbus::Error> error) {
          if (error.has_value()) {
            kLog.warn("cancel: {}", error->what());
          }
        }
    );
  } catch (const sdbus::Error& e) {
    kLog.warn("cancel: {}", e.what());
  }
}

template <typename... Out, typename Done, typename... In>
void StoreBusService::ask(const char* method, std::chrono::seconds timeout, Done done, const In&... args) {
  const std::weak_ptr<int> alive = m_alive;
  try {
    m_proxy->callMethodAsync(method).onInterface(kName).withTimeout(timeout).withArguments(args...).uponReplyInvoke(
        [alive, done, method](std::optional<sdbus::Error> error, const Out&... out) {
          if (alive.expired()) {
            return;
          }
          if (error.has_value()) {
            kLog.debug("{}: {}", method, error->what());
          }
          done(error, out...);
        }
    );
  } catch (const sdbus::Error& e) {
    kLog.debug("{}: {}", method, e.what());
    done(std::optional(e), Out{}...);
  }
}

void StoreBusService::places(std::function<void(std::vector<std::pair<std::string, std::uint32_t>>)> done) {
  using Rows = std::vector<sdbus::Struct<std::string, std::uint32_t>>;
  ask<Rows>("Places", kSearchTimeout, [done](const auto& /*error*/, const Rows& rows) {
    std::vector<std::pair<std::string, std::uint32_t>> places;
    for (const auto& row : rows) {
      places.emplace_back(row.template get<0>(), row.template get<1>());
    }
    done(std::move(places));
  });
}

void StoreBusService::origins(std::function<void(std::vector<StoreOrigin>)> done) {
  ask<std::vector<VariantMap>>("Origins", kSearchTimeout, [done](const auto& /*error*/, const std::vector<VariantMap>& rows) {
    std::vector<StoreOrigin> found;
    for (const VariantMap& row : rows) {
      found.push_back({.id = field<std::string>(row, "id"), .name = field<std::string>(row, "name"),
                       .apps = field<std::uint32_t>(row, "apps"), .on = field<bool>(row, "on")});
    }
    done(std::move(found));
  });
}

void StoreBusService::setOrigin(const std::string& id, bool on, Failed done) {
  ask<>("SetOrigin", kSearchTimeout, [done](const auto& error) {
    done(error.has_value() ? reasonOf(error->getName(), error->getMessage()) : std::string());
  }, id, on);
}

void StoreBusService::ownCatalogues(std::function<void(std::vector<StoreOrigin>)> done) {
  ask<std::vector<VariantMap>>("Catalogues", kSearchTimeout, [done](const auto& /*error*/, const std::vector<VariantMap>& rows) {
    std::vector<StoreOrigin> found;
    for (const VariantMap& row : rows) {
      if (field<bool>(row, "own")) {
        found.push_back({.id = field<std::string>(row, "address"), .name = field<std::string>(row, "name"),
                         .apps = field<std::uint32_t>(row, "apps")});
      }
    }
    done(std::move(found));
  });
}

void StoreBusService::addCatalogue(const std::string& link, Failed done) {
  ask<>("AddCatalogue", kOfferTimeout, [done](const auto& error) {
    done(error.has_value() ? reasonOf(error->getName(), error->getMessage()) : std::string());
  }, link);
}

void StoreBusService::removeCatalogue(const std::string& address, Failed done) {
  ask<>("RemoveCatalogue", kSearchTimeout, [done](const auto& error) {
    done(error.has_value() ? reasonOf(error->getName(), error->getMessage()) : std::string());
  }, address);
}

void StoreBusService::tasks(std::function<void(std::vector<StoreTask>)> done) {
  using Rows = std::vector<sdbus::Struct<std::string, std::string, std::vector<std::string>>>;
  ask<Rows>("Tasks", kSearchTimeout, [done](const auto& /*error*/, const Rows& rows) {
    std::vector<StoreTask> tasks;
    for (const auto& row : rows) {
      tasks.push_back({.id = row.template get<0>(), .place = row.template get<1>(), .apps = row.template get<2>()});
    }
    done(std::move(tasks));
  });
}

void StoreBusService::apps(const std::vector<std::string>& ids, Apps done) {
  ask<std::vector<VariantMap>>(
      "Apps", kSearchTimeout, [done](const auto& /*error*/, const auto& rows) { done(appsFrom(rows)); }, ids
  );
}

void StoreBusService::browse(
    const std::string& place, const std::string& order, std::uint32_t offset, std::uint32_t limit,
    std::function<void(std::uint32_t, std::vector<StoreApp>)> done
) {
  ask<std::uint32_t, std::vector<VariantMap>>(
      "Browse", kSearchTimeout,
      [done](const auto& /*error*/, std::uint32_t total, const auto& rows) { done(total, appsFrom(rows)); }, place, order,
      offset, limit
  );
}

void StoreBusService::similar(const std::vector<std::string>& ids, std::uint32_t limit, Apps done) {
  ask<std::vector<VariantMap>>(
      "Similar", kSearchTimeout, [done](const auto& /*error*/, const auto& rows) { done(appsFrom(rows)); }, ids, limit
  );
}

void StoreBusService::page(const std::string& id, std::function<void(std::optional<StorePage>)> done) {
  ask<VariantMap>("AppPage", kSearchTimeout, [done](const auto& error, const VariantMap& row) {
    if (error.has_value()) {
      done(std::nullopt);
      return;
    }
    using Lines = std::vector<std::string>;
    StorePage page{.app = appFrom(row), .license = field<std::string>(row, "license"),
                   .description = field<Lines>(row, "description"), .releaseNotes = field<Lines>(row, "release-notes"),
                   .screenshots = field<Lines>(row, "screenshots")};
    for (const auto& link : field<std::vector<sdbus::Struct<std::string, std::string>>>(row, "links")) {
      page.links.emplace_back(link.get<0>(), link.get<1>());
    }
    done(std::move(page));
  }, id);
}

void StoreBusService::picture(const std::string& address, std::function<void(std::string)> done) {
  ask<std::string>("Picture", kPictureTimeout, [done](const auto& /*error*/, const std::string& file) { done(file); }, address);
}

void StoreBusService::installed(std::function<void(std::optional<std::vector<StoreInstalled>>)> done) {
  ask<std::vector<VariantMap>>("Yours", kSearchTimeout, [done](const auto& error, const std::vector<VariantMap>& rows) {
    if (error.has_value()) {
      done(std::nullopt);
      return;
    }
    std::vector<StoreInstalled> apps;
    for (const VariantMap& row : rows) {
      apps.push_back({.app = appFrom(row), .mine = field<bool>(row, "mine"), .bytes = field<std::uint64_t>(row, "bytes"),
                      .permissions = field<std::vector<std::string>>(row, "permissions"),
                      .since = field<std::int64_t>(row, "since"), .source = sourceOf(row),
                      .launch = field<std::string>(row, "launch"), .until = field<std::int64_t>(row, "until")});
      if (apps.back().launch.empty()) {
        apps.back().launch = apps.back().app.id;
      }
    }
    done(std::move(apps));
  });
}

void StoreBusService::sources(const std::string& id, std::function<void(std::vector<StoreSource>)> done) {
  ask<std::vector<VariantMap>>("Sources", kSearchTimeout, [done](const auto& /*error*/, const std::vector<VariantMap>& rows) {
    std::vector<StoreSource> sources;
    for (const VariantMap& row : rows) {
      sources.push_back(sourceFrom(row));
    }
    done(std::move(sources));
  }, id);
}

std::uint64_t StoreRatings::count() const noexcept { return std::accumulate(stars.begin(), stars.end(), std::uint64_t{0}); }

double StoreRatings::average() const noexcept {
  double sum = 0.0;
  for (std::size_t i = 0; i < stars.size(); ++i) {
    sum += static_cast<double>(stars[i]) * static_cast<double>(i + 1);
  }
  return count() == 0 ? 0.0 : sum / static_cast<double>(count());
}

void StoreBusService::opinions(std::function<void(std::string)> done) {
  ask<std::string>("Opinions", kSearchTimeout, [done](const auto& /*error*/, const std::string& answer) { done(answer); });
}

void StoreBusService::allowOpinions(bool yes, std::function<void()> done) {
  ask<>("AllowOpinions", kSearchTimeout, [done](const auto& /*error*/) { done(); }, yes);
}

void StoreBusService::downloads(const std::string& id, std::function<void(std::optional<StoreDownloads>)> done) {
  ask<std::uint64_t, std::uint64_t>("Downloads", kOfferTimeout, [done](const auto& error, std::uint64_t month, std::uint64_t all) {
    done(error.has_value() ? std::nullopt : std::optional(StoreDownloads{.month = month, .all = all}));
  }, id);
}

void StoreBusService::reviews(const std::string& id, std::function<void(std::optional<StoreRatings>)> done) {
  using Stars = std::vector<std::uint64_t>;
  using Rows = std::vector<VariantMap>;
  ask<Stars, Rows>("Reviews", kOfferTimeout, [done](const auto& error, const Stars& stars, const Rows& rows) {
    if (error.has_value()) {
      done(std::nullopt);
      return;
    }
    StoreRatings ratings;
    std::copy_n(stars.begin(), std::min(stars.size(), ratings.stars.size()), ratings.stars.begin());
    for (const VariantMap& row : rows) {
      ratings.reviews.push_back({.stars = field<std::uint32_t>(row, "stars"), .title = field<std::string>(row, "title"),
                                 .text = field<std::string>(row, "text"), .name = field<std::string>(row, "name"),
                                 .version = field<std::string>(row, "version"), .at = field<std::int64_t>(row, "at"),
                                 .mine = field<bool>(row, "mine")});
    }
    done(std::move(ratings));
  }, id);
}

void StoreBusService::writeReview(const std::string& id, const StoreReview& review, Failed done) {
  ask<>("WriteReview", kOfferTimeout, [done](const auto& error) {
    done(error.has_value() ? reasonOf(error->getName(), error->getMessage()) : std::string());
  }, id, review.stars, review.title, review.text, review.name);
}

void StoreBusService::takeBackReview(const std::string& id, Failed done) {
  ask<>("TakeBackReview", kOfferTimeout, [done](const auto& error) {
    done(error.has_value() ? reasonOf(error->getName(), error->getMessage()) : std::string());
  }, id);
}

void StoreBusService::snapOffer(const std::string& id, std::function<void(std::optional<StoreSource>)> done) {
  ask<VariantMap>("SnapOffer", kOfferTimeout, [done](const auto& error, const VariantMap& row) {
    if (error.has_value() || row.empty()) {
      done(std::nullopt);
      return;
    }
    StoreSource snap = sourceFrom(row);
    snap.source = "snap";
    done(std::move(snap));
  }, id);
}

void StoreBusService::installFrom(const std::string& id, const std::string& source, Failed failed) {
  // A snap is looked up in the Snap Store first.
  ask<std::uint32_t>("InstallFrom", kOfferTimeout, [failed](const auto& error, std::uint32_t /*job*/) {
    if (error.has_value()) {
      failed(reasonOf(error->getName(), error->getMessage()));
    }
  }, id, source);
}

void StoreBusService::removeSoon(
    const std::vector<std::string>& ids, bool ownFiles, std::chrono::seconds wait, Failed failed
) {
  ask<std::vector<std::uint32_t>>("RemoveSoon", kSearchTimeout, [failed](const auto& error, const auto& /*jobs*/) {
    if (error.has_value()) {
      failed(reasonOf(error->getName(), error->getMessage()));
    }
  }, ids, ownFiles, static_cast<std::uint32_t>(wait.count()));
}

void StoreBusService::ownFiles(const std::vector<std::string>& ids, std::function<void(std::vector<std::uint64_t>)> done) {
  ask<std::vector<std::uint64_t>>(
      "OwnFiles", kUpdatesTimeout,
      [done](const auto& /*error*/, const std::vector<std::uint64_t>& bytes) { done(bytes); }, ids
  );
}

void StoreBusService::refused(const std::string& id, std::function<void(std::vector<std::string>)> done) {
  using Words = std::vector<std::string>;
  ask<Words>("Refused", kSearchTimeout, [done](const auto& /*error*/, const Words& words) { done(words); }, id);
}

void StoreBusService::refuse(const std::string& id, const std::string& permission, bool refuse, Failed failed) {
  ask<>("Refuse", kSearchTimeout, [failed](const auto& error) {
    if (error.has_value()) {
      failed(reasonOf(error->getName(), error->getMessage()));
    }
  }, id, permission, refuse);
}

void StoreBusService::updates(std::function<void(std::optional<StoreUpdates>, std::string)> done) {
  ask<std::vector<VariantMap>, std::uint32_t, std::uint64_t>(
      "Updates", kUpdatesTimeout,
      [done](const auto& error, const std::vector<VariantMap>& rows, std::uint32_t parts, std::uint64_t bytes) {
        if (error.has_value()) {
          done(std::nullopt, reasonOf(error->getName(), error->getMessage()));
          return;
        }
        using Lines = std::vector<std::string>;
        StoreUpdates found{.sharedParts = parts, .sharedBytes = bytes};
        for (const VariantMap& row : rows) {
          found.apps.push_back({.app = appFrom(row), .here = field<std::string>(row, "here"),
                                .downloadBytes = field<std::uint64_t>(row, "download"), .wants = field<Lines>(row, "wants"),
                                .open = field<bool>(row, "open"), .kept = field<bool>(row, "kept"),
                                .news = field<Lines>(row, "news")});
        }
        done(std::move(found), {});
      }
  );
}

void StoreBusService::updated(std::function<void(std::vector<StoreUpdated>)> done) {
  ask<std::vector<VariantMap>>("Updated", kSearchTimeout, [done](const auto& /*error*/, const std::vector<VariantMap>& rows) {
    std::vector<StoreUpdated> apps;
    for (const VariantMap& row : rows) {
      apps.push_back({.app = appFrom(row), .before = field<std::string>(row, "before"),
                      .back = !row.contains("back") || field<bool>(row, "back"), .at = field<std::int64_t>(row, "at"),
                      .news = field<std::vector<std::string>>(row, "news")});
    }
    done(std::move(apps));
  });
}

void StoreBusService::enqueue(const char* method, const std::string& id, Failed failed) {
  ask<std::uint32_t>(method, kSearchTimeout, [failed](const auto& error, std::uint32_t /*job*/) {
    if (error.has_value()) {
      failed(reasonOf(error->getName(), error->getMessage()));
    }
  }, id);
}

void StoreBusService::tryOut(const std::string& id, Failed failed) { enqueue("TryOut", id, std::move(failed)); }

void StoreBusService::keepTried(const std::string& id, Failed failed) {
  ask<bool>("KeepTried", kSearchTimeout, [failed](const auto& error, bool /*was*/) {
    if (error.has_value()) {
      failed(reasonOf(error->getName(), error->getMessage()));
    }
  }, id);
}

void StoreBusService::sets(std::function<void(std::vector<StoreSet>)> done) {
  using Rows = std::vector<sdbus::Struct<std::string, std::vector<std::string>>>;
  ask<Rows>("Sets", kSearchTimeout, [done](const auto& /*error*/, const Rows& rows) {
    std::vector<StoreSet> sets;
    for (const auto& row : rows) {
      sets.push_back({.id = row.template get<0>(), .apps = row.template get<1>()});
    }
    done(std::move(sets));
  });
}

void StoreBusService::standIns(std::function<void(std::vector<std::pair<std::string, std::string>>)> done) {
  using Rows = std::vector<sdbus::Struct<std::string, std::string>>;
  ask<Rows>("StandIns", kSearchTimeout, [done](const auto& /*error*/, const Rows& rows) {
    std::vector<std::pair<std::string, std::string>> programs;
    for (const auto& row : rows) {
      programs.emplace_back(row.template get<0>(), row.template get<1>());
    }
    done(std::move(programs));
  });
}

void StoreBusService::together(const std::vector<std::string>& ids, std::function<void(std::optional<std::uint64_t>)> done) {
  ask<std::uint64_t, std::uint64_t>(
      "Together", kUpdatesTimeout, [done](const auto& error, std::uint64_t download, std::uint64_t /*installed*/) {
        done(error.has_value() ? std::nullopt : std::optional(download));
      }, ids
  );
}

void StoreBusService::update(const std::string& id, const std::vector<std::string>& accepted, Failed failed) {
  ask<std::uint32_t>("Update", kSearchTimeout, [failed](const auto& error, std::uint32_t /*job*/) {
    if (error.has_value()) {
      failed(reasonOf(error->getName(), error->getMessage()));
    }
  }, id, accepted);
}

void StoreBusService::goBack(const std::string& id, Failed failed) { enqueue("GoBack", id, std::move(failed)); }

void StoreBusService::updateShared(Failed failed) {
  ask<std::uint32_t>("UpdateShared", kSearchTimeout, [failed](const auto& error, std::uint32_t /*job*/) {
    if (error.has_value()) {
      failed(reasonOf(error->getName(), error->getMessage()));
    }
  });
}

void StoreBusService::Batch::failed(const std::string& why, const std::string& text) {
  if (reason.empty()) {
    reason = why;
    message = text;
  }
}

void StoreBusService::updateAll(
    const std::vector<Accepted>& apps, bool shared, std::function<void(std::string, std::string)> done
) {
  const auto batch = std::make_shared<Batch>();
  batch->unanswered = apps.size() + (shared ? 1 : 0);
  batch->done = std::move(done);
  m_batches.push_back(batch);
  const auto answered = [this, batch](const auto& error, std::uint32_t job) {
    --batch->unanswered;
    if (error.has_value()) {
      batch->failed(reasonOf(error->getName(), error->getMessage()), error->getMessage());
    } else {
      batch->jobs.push_back(job);
    }
    settleBatches();
  };
  for (const auto& [id, accepted] : apps) {
    ask<std::uint32_t>("Update", kSearchTimeout, answered, id, accepted);
  }
  if (shared) {
    ask<std::uint32_t>("UpdateShared", kSearchTimeout, answered);
  }
  settleBatches();
}

void StoreBusService::settleBatches() {
  const std::uint32_t newest = m_jobs.empty() ? 0 : std::ranges::max(m_jobs, {}, &StoreJob::number).number;
  std::vector<std::shared_ptr<Batch>> over;
  std::erase_if(m_batches, [&](const std::shared_ptr<Batch>& batch) {
    std::erase_if(batch->jobs, [&](std::uint32_t number) {
      const auto job = std::ranges::find(m_jobs, number, &StoreJob::number);
      if (job == m_jobs.end()) {
        // The store lists every job in line, so one that is older than its list and not in it ended long ago.
        return number < newest;
      }
      if (job->state == "failed") {
        batch->failed(job->reason, job->message);
      }
      return job->ended();
    });
    if (batch->unanswered > 0 || !batch->jobs.empty()) {
      return false;
    }
    over.push_back(batch);
    return true;
  });
  // Last: what they call may ask for the next batch.
  for (const auto& batch : over) {
    batch->done(batch->reason, batch->message);
  }
}

void StoreBusService::keep(const std::string& id, bool keep, std::function<void()> done) {
  ask<>("Keep", kUpdatesTimeout, [done](const auto& /*error*/) { done(); }, id, keep);
}

void StoreBusService::lookAt(const std::string& path, File done) {
  ask<VariantMap>("LookAt", kSearchTimeout, [done](const auto& error, const VariantMap& row) {
    error.has_value() ? done(std::nullopt, reasonOf(error->getName(), error->getMessage())) : done(fileFrom(row), {});
  }, path);
}

void StoreBusService::lookInside(const std::string& path, File done) {
  ask<VariantMap>("LookInside", kUpdatesTimeout, [done](const auto& error, const VariantMap& row) {
    error.has_value() ? done(std::nullopt, reasonOf(error->getName(), error->getMessage())) : done(fileFrom(row), {});
  }, path);
}

void StoreBusService::installFile(
    const std::string& path, const StoreFile& file, const std::vector<std::string>& accepted,
    std::function<void(std::uint32_t, std::string)> done
) {
  ask<std::uint32_t>("InstallFile", kUpdatesTimeout, [done](const auto& error, std::uint32_t job) {
    done(job, error.has_value() ? reasonOf(error->getName(), error->getMessage()) : std::string());
  }, path, file.stamp, accepted);
}

void StoreBusService::openOnce(
    const std::string& path, const StoreFile& file, const std::string& activationToken, Failed done
) {
  ask<>("OpenOnce", kUpdatesTimeout, [done](const auto& error) {
    done(error.has_value() ? reasonOf(error->getName(), error->getMessage()) : std::string());
  }, path, file.stamp, activationToken);
}

void StoreBusService::refresh() {
  ask<>("Refresh", kSearchTimeout, [](const auto& /*error*/) {});
}
