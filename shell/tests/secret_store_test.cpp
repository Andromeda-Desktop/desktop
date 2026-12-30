#include "security/secret_store.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "tests/test_deferred.h"
#include "tests/test_main.h"

#include <array>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <poll.h>
#include <print>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {
  using security::SecretStoreBackendResult;
  using security::SecretStoreErrorCategory;
  using security::SecretStoreStatus;

  bool expect(bool condition, std::string_view message) {
    if (!condition) {
      std::println(stderr, "secret_store_test: {}", message);
    }
    return condition;
  }

  std::string keyFor(const security::SecretStoreAttributes& attributes) {
    return attributes.schema
        + '\x1f'
        + attributes.application
        + '\x1f'
        + attributes.scope
        + '\x1f'
        + attributes.owner
        + '\x1f'
        + attributes.name
        + '\x1f'
        + attributes.version;
  }

  class FakeSecretStoreBackend final : public security::SecretStoreBackend {
  public:
    SecretStoreBackendResult probe(security::SecretStoreCancellation& cancellation) override {
      if (auto forced = prepare(cancellation)) {
        return std::move(*forced);
      }
      return success();
    }

    SecretStoreBackendResult lookup(
        const security::SecretStoreAttributes& attributes, security::SecretStoreCancellation& cancellation
    ) override {
      recordAttributes(attributes);
      if (auto forced = prepare(cancellation)) {
        return std::move(*forced);
      }
      std::scoped_lock lock(m_mutex);
      const auto it = m_values.find(keyFor(attributes));
      if (it == m_values.end()) {
        return {
            .status = SecretStoreStatus::NotFound,
            .errorCategory = SecretStoreErrorCategory::None,
            .defaultCollectionState = security::SecretStoreCollectionState::Unlocked,
        };
      }
      return {
          .status = SecretStoreStatus::Success,
          .errorCategory = SecretStoreErrorCategory::None,
          .value = security::SecureBuffer(it->second),
      };
    }

    SecretStoreBackendResult store(
        const security::SecretStoreAttributes& attributes, std::span<const std::uint8_t> value,
        const std::string& label, security::SecretStoreCancellation& cancellation
    ) override {
      recordAttributes(attributes);
      {
        std::scoped_lock lock(m_mutex);
        m_lastLabel = label;
      }
      if (auto forced = prepare(cancellation)) {
        return std::move(*forced);
      }
      std::scoped_lock lock(m_mutex);
      m_values.insert_or_assign(keyFor(attributes), std::vector<std::uint8_t>(value.begin(), value.end()));
      return success();
    }

    SecretStoreBackendResult
    erase(const security::SecretStoreAttributes& attributes, security::SecretStoreCancellation& cancellation) override {
      recordAttributes(attributes);
      if (auto forced = prepare(cancellation)) {
        return std::move(*forced);
      }
      std::scoped_lock lock(m_mutex);
      if (m_values.erase(keyFor(attributes)) == 0) {
        return {
            .status = SecretStoreStatus::NotFound,
            .errorCategory = SecretStoreErrorCategory::None,
        };
      }
      return success();
    }

    void force(SecretStoreStatus status, SecretStoreErrorCategory category) {
      std::scoped_lock lock(m_mutex);
      m_forced = SecretStoreBackendResult{.status = status, .errorCategory = category};
    }

    void clearForced() {
      std::scoped_lock lock(m_mutex);
      m_forced.reset();
    }

    // Fails the call that comes after this many more; nullopt clears a failure that did not happen yet.
    void failCall(std::optional<std::size_t> callsBefore) {
      std::scoped_lock lock(m_mutex);
      m_failAt = callsBefore.has_value() ? m_calls + *callsBefore + 1 : 0;
    }

    void put(const security::SecretStoreAttributes& attributes, std::uint8_t value) {
      std::scoped_lock lock(m_mutex);
      m_values.insert_or_assign(keyFor(attributes), std::vector<std::uint8_t>{value});
    }

    bool holds(const security::SecretStoreAttributes& attributes) const {
      std::scoped_lock lock(m_mutex);
      return m_values.contains(keyFor(attributes));
    }

    void setBlocked(bool blocked) {
      {
        std::scoped_lock lock(m_mutex);
        m_blocked = blocked;
      }
      m_cv.notify_all();
    }

    bool waitForCalls(std::size_t expected) {
      std::unique_lock lock(m_mutex);
      return m_cv.wait_for(lock, std::chrono::seconds(2), [this, expected]() { return m_calls >= expected; });
    }

    [[nodiscard]] std::size_t calls() const {
      std::scoped_lock lock(m_mutex);
      return m_calls;
    }

    [[nodiscard]] std::optional<security::SecretStoreAttributes> lastAttributes() const {
      std::scoped_lock lock(m_mutex);
      return m_lastAttributes;
    }

    [[nodiscard]] std::thread::id workerThread() const {
      std::scoped_lock lock(m_mutex);
      return m_workerThread;
    }

  private:
    static SecretStoreBackendResult success() {
      return {
          .status = SecretStoreStatus::Success,
          .errorCategory = SecretStoreErrorCategory::None,
      };
    }

    void recordAttributes(const security::SecretStoreAttributes& attributes) {
      std::scoped_lock lock(m_mutex);
      m_lastAttributes = attributes;
    }

    std::optional<SecretStoreBackendResult> prepare(security::SecretStoreCancellation& cancellation) {
      cancellation.setCancelCallback([this]() { m_cv.notify_all(); });
      std::unique_lock lock(m_mutex);
      ++m_calls;
      m_workerThread = std::this_thread::get_id();
      m_cv.notify_all();
      m_cv.wait(lock, [this, &cancellation]() { return !m_blocked || cancellation.cancelled(); });
      std::optional<SecretStoreBackendResult> result;
      if (cancellation.cancelled()) {
        result = SecretStoreBackendResult{
            .status = SecretStoreStatus::Cancelled,
            .errorCategory = SecretStoreErrorCategory::Cancelled,
        };
      } else if (m_forced.has_value()) {
        result = SecretStoreBackendResult{
            .status = m_forced->status,
            .errorCategory = m_forced->errorCategory,
        };
      } else if (m_calls == m_failAt) {
        result = SecretStoreBackendResult{
            .status = SecretStoreStatus::DeniedOrLocked,
            .errorCategory = SecretStoreErrorCategory::Locked,
        };
      }
      lock.unlock();
      cancellation.clearCancelCallback();
      return result;
    }

    mutable std::mutex m_mutex;
    std::condition_variable m_cv;
    std::map<std::string, std::vector<std::uint8_t>> m_values;
    std::optional<SecretStoreBackendResult> m_forced;
    std::optional<security::SecretStoreAttributes> m_lastAttributes;
    std::string m_lastLabel;
    std::thread::id m_workerThread;
    std::size_t m_calls = 0;
    std::size_t m_failAt = 0;
    bool m_blocked = false;
  };

  bool waitCompletion() {
    pollfd pfd{.fd = DeferredCall::wakeFd(), .events = POLLIN, .revents = 0};
    return expect(::poll(&pfd, 1, 2000) == 1, "timed out waiting for SecretStore completion");
  }

  void runCompletions() {
    DeferredCall::drainWakeFd();
    for (auto& call : DeferredCall::takePending()) {
      call();
    }
  }

  bool dispatchCompletion(security::SecretStore& /*store*/) {
    return expect(runDeferredOnce(std::chrono::seconds(2)), "timed out waiting for SecretStore completion");
  }

  bool exactIdentityAndValidation() {
    const security::SecretId id{.scope = "calendar", .owner = "personal", .name = "refresh-token"};
    const auto attributes = security::secretStoreAttributes(id);
    bool ok = true;
    ok = expect(attributes.schema == "dev.andromeda.Secret", "schema name changed") && ok;
    ok = expect(attributes.application == "andromeda", "application attribute changed") && ok;
    const auto old = security::oldSecretStoreAttributes(id);
    ok = expect(old.schema == "dev.noctalia.Secret" && old.application == "noctalia", "old secrets no longer match") && ok;
    ok = expect(attributes.scope == "calendar", "scope attribute changed") && ok;
    ok = expect(attributes.owner == "personal", "owner attribute changed") && ok;
    ok = expect(attributes.name == "refresh-token", "name attribute changed") && ok;
    ok = expect(attributes.version == "1", "version attribute changed") && ok;
    ok = expect(security::isValidSecretId(id), "valid calendar id was rejected") && ok;
    ok = expect(
             security::isValidSecretId({.scope = "storage", .owner = "encrypted-state", .name = "master-key"}),
             "valid storage master key id was rejected"
         )
        && ok;
    ok = expect(
             !security::isValidSecretId({.scope = "cache", .owner = "clipboard-cache-v1", .name = "data-key"}),
             "obsolete clipboard key id was accepted"
         )
        && ok;
    ok = expect(
             !security::isValidSecretId({.scope = "calendar", .owner = "personal", .name = "access-token"}),
             "non-durable access token id was accepted"
         )
        && ok;
    ok = expect(
             !security::isValidSecretId({.scope = "cache", .owner = "", .name = "data-key"}), "empty owner was accepted"
         )
        && ok;

    auto backend = std::make_unique<FakeSecretStoreBackend>();
    auto* fake = backend.get();
    security::SecretStore store(std::move(backend));
    std::optional<SecretStoreStatus> status;
    store.lookup(
        {.scope = "calendar", .owner = "personal", .name = "access-token"},
        [&status](SecretStoreStatus value, security::SecureBuffer) { status = value; }
    );
    ok = dispatchCompletion(store) && ok;
    ok = expect(status == SecretStoreStatus::BackendError, "invalid id did not fail loudly") && ok;
    ok = expect(fake->calls() == 0, "invalid id reached the backend") && ok;
    return ok;
  }

  bool binaryReplacementAndDeletion() {
    auto backend = std::make_unique<FakeSecretStoreBackend>();
    auto* fake = backend.get();
    security::SecretStore store(std::move(backend));
    const security::SecretId id{.scope = "storage", .owner = "encrypted-state", .name = "master-key"};
    const std::array<std::uint8_t, 5> first = {1, 0, 2, 0, 3};
    const std::array<std::uint8_t, 4> replacement = {9, 0, 8, 7};
    bool ok = true;

    std::optional<SecretStoreStatus> status;
    store.store(id, security::SecureBuffer(first), "Noctalia clipboard key", [&status](SecretStoreStatus value) {
      status = value;
    });
    ok = dispatchCompletion(store) && ok;
    ok = expect(status == SecretStoreStatus::Success, "binary store failed") && ok;

    status.reset();
    store.store(id, security::SecureBuffer(replacement), "Noctalia clipboard key", [&status](SecretStoreStatus value) {
      status = value;
    });
    ok = dispatchCompletion(store) && ok;
    ok = expect(status == SecretStoreStatus::Success, "replacement store failed") && ok;

    std::optional<SecretStoreStatus> lookupStatus;
    std::vector<std::uint8_t> loaded;
    store.lookup(id, [&lookupStatus, &loaded](SecretStoreStatus value, security::SecureBuffer secret) {
      lookupStatus = value;
      loaded.assign(secret.bytes().begin(), secret.bytes().end());
    });
    ok = dispatchCompletion(store) && ok;
    ok = expect(lookupStatus == SecretStoreStatus::Success, "binary lookup failed") && ok;
    ok = expect(
             loaded == std::vector<std::uint8_t>(replacement.begin(), replacement.end()),
             "binary value containing NUL did not round-trip"
         )
        && ok;

    status.reset();
    store.erase(id, [&status](SecretStoreStatus value) { status = value; });
    ok = dispatchCompletion(store) && ok;
    ok = expect(status == SecretStoreStatus::Success, "exact-match erase failed") && ok;
    status.reset();
    store.erase(id, [&status](SecretStoreStatus value) { status = value; });
    ok = dispatchCompletion(store) && ok;
    ok = expect(status == SecretStoreStatus::NotFound, "missing erase did not report not-found") && ok;

    const auto recorded = fake->lastAttributes();
    ok = expect(recorded.has_value(), "backend did not receive attributes") && ok;
    ok = expect(recorded == security::secretStoreAttributes(id), "backend attributes were not exact") && ok;
    return ok;
  }

  // Random saves, lookups and deletes over a secret an older version saved, with one backend call failing now and then.
  bool oldNameNeverLosesOrRevivesASecret() {
    const security::SecretId id{.scope = "storage", .owner = "encrypted-state", .name = "master-key"};
    std::mt19937 random(20261223);
    const auto pick = [&random](unsigned count) { return static_cast<unsigned>(random() % count); };

    for (int run = 0; run < 400; ++run) {
      auto backend = std::make_unique<FakeSecretStoreBackend>();
      auto* fake = backend.get();
      security::SecretStore store(std::move(backend));
      std::optional<std::uint8_t> saved;
      if (pick(4) != 0) {
        saved = 200;
        fake->put(security::oldSecretStoreAttributes(id), *saved);
      }

      for (int step = 0; step < 12; ++step) {
        const bool failing = pick(3) == 0;
        fake->failCall(failing ? std::optional<std::size_t>(pick(3)) : std::nullopt);
        SecretStoreStatus status = SecretStoreStatus::BackendError;
        std::optional<std::uint8_t> found;
        const unsigned action = pick(4);
        const auto value = static_cast<std::uint8_t>(step + 1);
        if (action == 0) {
          store.store(id, security::SecureBuffer(std::array{value}), "label", [&](SecretStoreStatus s) { status = s; });
        } else if (action == 1) {
          store.erase(id, [&](SecretStoreStatus s) { status = s; });
        } else {
          store.lookup(id, [&](SecretStoreStatus s, security::SecureBuffer secret) {
            status = s;
            if (!secret.bytes().empty()) {
              found = secret.bytes().front();
            }
          });
        }
        if (!dispatchCompletion(store)) {
          return false;
        }

        const bool done = status == SecretStoreStatus::Success || status == SecretStoreStatus::NotFound;
        if (action == 0 && done) {
          saved = value;
        } else if (action == 1 && done) {
          saved.reset();
        } else if (action == 1 && !fake->holds(security::secretStoreAttributes(id))
                   && !fake->holds(security::oldSecretStoreAttributes(id))) {
          saved.reset(); // the delete reported a failure after the last copy was gone
        } else if (action >= 2 && !expect(done ? found == saved : failing, "a lookup lost, revived or aged a secret")) {
          return false;
        }
      }
    }
    return true;
  }

  bool lookupCopiesAnOldSecretToItsNewName() {
    const security::SecretId id{.scope = "calendar", .owner = "work", .name = "password"};
    auto backend = std::make_unique<FakeSecretStoreBackend>();
    auto* fake = backend.get();
    security::SecretStore store(std::move(backend));
    fake->put(security::oldSecretStoreAttributes(id), 7);
    store.lookup(id, [](SecretStoreStatus, security::SecureBuffer) {});
    bool ok = dispatchCompletion(store);
    ok = expect(fake->holds(security::secretStoreAttributes(id)), "the secret kept only its old name") && ok;
    ok = expect(fake->holds(security::oldSecretStoreAttributes(id)), "a downgrade no longer finds the secret") && ok;
    return ok;
  }

  bool statusAndThreadDispatch() {
    auto backend = std::make_unique<FakeSecretStoreBackend>();
    auto* fake = backend.get();
    security::SecretStore store(std::move(backend));
    const auto mainThread = std::this_thread::get_id();
    const security::SecretId id{.scope = "calendar", .owner = "work", .name = "password"};
    const std::array cases = {
        std::pair{SecretStoreStatus::NotFound, SecretStoreErrorCategory::None},
        std::pair{SecretStoreStatus::Unavailable, SecretStoreErrorCategory::ProviderUnavailable},
        std::pair{SecretStoreStatus::Cancelled, SecretStoreErrorCategory::Cancelled},
        std::pair{SecretStoreStatus::DeniedOrLocked, SecretStoreErrorCategory::Locked},
        std::pair{SecretStoreStatus::BackendError, SecretStoreErrorCategory::Protocol},
    };

    bool ok = true;
    for (const auto& [expected, category] : cases) {
      fake->force(expected, category);
      std::optional<SecretStoreStatus> received;
      std::thread::id callbackThread;
      store.lookup(id, [&received, &callbackThread](SecretStoreStatus status, security::SecureBuffer) {
        received = status;
        callbackThread = std::this_thread::get_id();
      });
      ok = dispatchCompletion(store) && ok;
      ok = expect(received == expected, "backend status was not preserved") && ok;
      ok = expect(callbackThread == mainThread, "callback did not run on dispatching thread") && ok;
      ok = expect(fake->workerThread() != mainThread, "backend operation ran on main thread") && ok;
    }

    fake->clearForced();
    std::optional<SecretStoreStatus> probeStatus;
    store.retryAvailabilityCheck([&probeStatus](SecretStoreStatus status) { probeStatus = status; });
    ok = dispatchCompletion(store) && ok;
    ok = expect(probeStatus == SecretStoreStatus::Success, "availability probe failed") && ok;
    ok = expect(store.availabilityStatus() == SecretStoreStatus::Success, "availability state was not updated") && ok;
    return ok;
  }

  bool cancellationAndDestruction() {
    bool ok = true;
    {
      auto backend = std::make_unique<FakeSecretStoreBackend>();
      auto* fake = backend.get();
      fake->setBlocked(true);
      security::SecretStore store(std::move(backend));
      bool callbackCalled = false;
      auto operation = store.lookup(
          {.scope = "calendar", .owner = "personal", .name = "password"},
          [&callbackCalled](SecretStoreStatus, security::SecureBuffer) { callbackCalled = true; }
      );
      ok = expect(fake->waitForCalls(1), "blocked backend was not entered") && ok;
      operation.cancel();
      ok = dispatchCompletion(store) && ok;
      ok = expect(operation.cancelled(), "operation did not retain cancelled state") && ok;
      ok = expect(!callbackCalled, "cancelled operation invoked its callback") && ok;
    }

    bool callbackCalled = false;
    auto backend = std::make_unique<FakeSecretStoreBackend>();
    auto* fake = backend.get();
    fake->setBlocked(true);
    {
      security::SecretStore store(std::move(backend));
      store.lookup(
          {.scope = "calendar", .owner = "personal", .name = "password"},
          [&callbackCalled](SecretStoreStatus, security::SecureBuffer) { callbackCalled = true; }
      );
      ok = expect(fake->waitForCalls(1), "destruction test backend was not entered") && ok;
    }
    ok = expect(!callbackCalled, "SecretStore destruction invoked a pending callback") && ok;
    return ok;
  }

  bool failureLogsExcludeSecretMaterial() {
    auto backend = std::make_unique<FakeSecretStoreBackend>();
    auto* fake = backend.get();
    fake->force(SecretStoreStatus::BackendError, SecretStoreErrorCategory::Protocol);
    security::SecretStore store(std::move(backend));
    const std::string secretMarker = "secret-value-marker-4815162342";
    const std::string labelMarker = "secret-label-marker-108";
    const auto markerBytes = std::span(reinterpret_cast<const std::uint8_t*>(secretMarker.data()), secretMarker.size());
    store.store(
        {.scope = "calendar", .owner = "logging-test", .name = "password"}, security::SecureBuffer(markerBytes),
        labelMarker, [](SecretStoreStatus) {}
    );

    if (!waitCompletion()) {
      return false;
    }

    std::array<int, 2> pipeFds{-1, -1};
    if (!expect(::pipe(pipeFds.data()) == 0, "failed to create stderr capture pipe")) {
      return false;
    }
    std::fflush(stderr);
    const int savedStderr = ::dup(STDERR_FILENO);
    if (!expect(savedStderr >= 0 && ::dup2(pipeFds[1], STDERR_FILENO) >= 0, "failed to redirect stderr")) {
      ::close(pipeFds[0]);
      ::close(pipeFds[1]);
      if (savedStderr >= 0) {
        ::close(savedStderr);
      }
      return false;
    }

    runCompletions();
    flushLogs(); // log lines reach stderr on the writer thread
    std::fflush(stderr);
    (void)::dup2(savedStderr, STDERR_FILENO);
    ::close(savedStderr);
    ::close(pipeFds[1]);

    std::string captured;
    std::array<char, 512> buffer{};
    ssize_t count = 0;
    while ((count = ::read(pipeFds[0], buffer.data(), buffer.size())) > 0) {
      captured.append(buffer.data(), static_cast<std::size_t>(count));
    }
    ::close(pipeFds[0]);

    bool ok = true;
    ok = expect(captured.contains("backend-error"), "sanitized backend category was not logged") && ok;
    ok = expect(!captured.contains(secretMarker), "secret bytes appeared in logs") && ok;
    ok = expect(!captured.contains(labelMarker), "secret label appeared in logs") && ok;
    return ok;
  }
} // namespace

TEST_MAIN(secret_store) {
  bool ok = true;
  ok = exactIdentityAndValidation() && ok;
  ok = binaryReplacementAndDeletion() && ok;
  ok = lookupCopiesAnOldSecretToItsNewName() && ok;
  ok = oldNameNeverLosesOrRevivesASecret() && ok;
  ok = statusAndThreadDispatch() && ok;
  ok = cancellationAndDestruction() && ok;
  ok = failureLogsExcludeSecretMaterial() && ok;
  return ok ? 0 : 1;
}
