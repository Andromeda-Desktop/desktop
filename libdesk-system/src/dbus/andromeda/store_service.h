#pragma once

#include "dbus/name_owner_watch.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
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
  // The program without a Linux version that this app stands in for ("Photoshop"); empty for a plain match.
  std::string insteadOf;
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

struct StoreJob {
  std::uint32_t number = 0;
  // install or remove.
  std::string kind;
  std::string app;
  // waiting, running, done, failed or cancelled.
  std::string state;
  std::uint64_t bytesDone = 0;
  std::uint64_t bytesTotal = 0;
  // Of a failure: network, timeout, space, signature, denied, gone, old or other, and the tool's own message.
  std::string reason;
  std::string message;

  [[nodiscard]] bool ended() const noexcept { return state != "waiting" && state != "running"; }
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

private:
  void loadJobs();
  void setJobs(std::vector<StoreJob> jobs);

  std::unique_ptr<sdbus::IProxy> m_proxy;
  NameOwnerWatch m_owner;
  std::vector<StoreJob> m_jobs;
  std::function<void()> m_onJobs;
  std::function<void(const StoreCatalogue&)> m_onCatalogue;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
