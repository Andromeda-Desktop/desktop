#include "calculator/calculation_worker.h"

#include "core/deferred_call.h"
#include "core/log.h"

#include <dlfcn.h>

#include <algorithm>
#include <cstring>
#include <memory>

namespace {
  constexpr Logger kLog("calculator");
  constexpr std::size_t indexOf(desk_calc::Consumer consumer) { return static_cast<std::size_t>(consumer); }

  class Module {
  public:
    ~Module() {
      if (m_handle != nullptr) {
        dlclose(m_handle);
      }
    }

    desk_calc::CreateEngine load(const std::vector<std::filesystem::path>& paths) {
      for (const auto& path : paths) {
        void* handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (handle == nullptr) {
          continue;
        }
        if (void* symbol = dlsym(handle, desk_calc::kEngineCreateSymbol)) {
          desk_calc::CreateEngine function = nullptr;
          static_assert(sizeof(function) == sizeof(symbol));
          std::memcpy(&function, &symbol, sizeof(function));
          m_handle = handle;
          return function;
        }
        kLog.warn("calculator module has an incompatible ABI: {}", path.string());
        dlclose(handle);
      }
      kLog.warn("calculator engine module is not available");
      return nullptr;
    }
  private:
    void* m_handle = nullptr;
  };
} // namespace

namespace desk_calc {
  Worker::Worker(std::vector<std::filesystem::path> paths) : m_paths(std::move(paths)) {}

  Worker::~Worker() {
    {
      const std::scoped_lock lock(m_mutex);
      m_stopping = true;
    }
    m_ready.notify_one();
    if (m_thread.joinable()) {
      m_thread.join();
    }
  }

  void Worker::start() {
    if (!m_thread.joinable()) {
      m_thread = std::thread([this] { run(); });
    }
  }

  void Worker::finish(Job job, Result result, std::weak_ptr<Epochs> epochs) {
    DeferredCall::callLater([job = std::move(job), result = std::move(result), epochs = std::move(epochs)]() mutable {
      if (auto live = epochs.lock()) {
        if (job.epoch != live->current[indexOf(job.consumer)]) {
          result = {.status = Status::Superseded};
        } else if (result.status == Status::Success && Clock::now() >= job.deadline) {
          result = {.status = Status::Timeout};
        }
        job.complete(std::move(result));
      }
    });
  }

  void Worker::submit(Consumer consumer, Request request, Complete complete) {
    const auto index = indexOf(consumer);
    const auto deadline = Clock::now() + kDeadline;
    {
      const std::scoped_lock lock(m_mutex);
      auto& pending = m_pending[index];
      if (pending && pending->request.commit && !request.commit) {
        finish({consumer, std::move(request), std::move(complete), deadline, m_epochs->current[index]},
            {.status = Status::Superseded}, m_epochs);
        return;
      }
      const auto epoch = ++m_epochs->current[index];
      if (pending) {
        finish(std::move(*pending), {.status = Status::Superseded}, m_epochs);
      }
      pending = Job{consumer, std::move(request), std::move(complete), deadline, epoch};
      start();
    }
    m_ready.notify_one();
  }

  void Worker::cancel(Consumer consumer) {
    const auto index = indexOf(consumer);
    const std::scoped_lock lock(m_mutex);
    ++m_epochs->current[index];
    auto& pending = m_pending[index];
    if (pending) {
      finish(std::move(*pending), {.status = Status::Superseded}, m_epochs);
      pending.reset();
    }
  }

  void Worker::resetDefinitions() {
    const std::scoped_lock lock(m_mutex);
    m_reset = true;
  }

  void Worker::queryRateSources(SourcesReady ready) {
    {
      const std::scoped_lock lock(m_mutex);
      m_ratesReady = std::move(ready);
      start();
    }
    m_ready.notify_one();
  }

  void Worker::reloadRates(std::function<void(bool)> ready) {
    {
      const std::scoped_lock lock(m_mutex);
      m_reload = std::move(ready);
    }
    m_ready.notify_one();
  }

  void Worker::run() {
    Module module;
    CreateEngine create = nullptr;
    std::unique_ptr<Engine> engine;
    Clock::time_point lastLoad{};
    auto ensureEngine = [&] {
      if (!create && Clock::now() - lastLoad >= std::chrono::seconds(1)) {
        lastLoad = Clock::now();
        create = module.load(m_paths);
      }
      if (create != nullptr && !engine) {
        engine.reset(create());
      }
    };
    auto loadEngine = [&](bool fresh) {
      try {
        if (fresh) {
          engine.reset();
        }
        ensureEngine();
      } catch (const std::exception& error) {
        kLog.warn("calculator engine failed to load: {}", error.what());
      }
    };

    for (;;) {
      std::optional<Job> job;
      SourcesReady rateSources;
      std::function<void(bool)> reload;
      bool reset;
      {
        std::unique_lock lock(m_mutex);
        m_ready.wait(lock, [this] { return m_stopping || m_pending[0] || m_pending[1] || m_ratesReady || m_reload; });
        if (m_stopping) {
          return;
        }
        reset = std::exchange(m_reset, false);
        if ((m_pending[0] || m_pending[1]) && (reset || !engine)) {
          lock.unlock();
          loadEngine(std::exchange(reset, false));
          lock.lock();
          if (m_stopping) {
            return;
          }
          // The limit is for the calculation: what waited for the engine gets its whole time.
          for (auto& pending : m_pending) {
            if (pending) {
              pending->deadline = Clock::now() + kDeadline;
            }
          }
        }
        reload = std::exchange(m_reload, {});
        auto& app = m_pending[indexOf(Consumer::App)];
        auto& launcher = m_pending[indexOf(Consumer::Launcher)];
        if (auto& next = app && (app->request.commit || !launcher) ? app : launcher; next) {
          job = std::exchange(next, {});
        } else {
          rateSources = std::move(m_ratesReady);
        }
      }

      try {
        if (reset) {
          engine.reset();
        }
        if (reload) {
          const bool ok = engine && engine->loadExchangeRates();
          DeferredCall::callLaterIfAlive(m_epochs, [ready = std::move(reload), ok] { ready(ok); });
        }
        if (rateSources) {
          ensureEngine();
          auto sources = engine ? engine->exchangeRateSources() : RateSources{};
          DeferredCall::callLaterIfAlive(m_epochs, [ready = std::move(rateSources), sources = std::move(sources)]() mutable {
            ready(std::move(sources));
          });
        }
        if (job) {
          Result result{.status = Status::Missing};
          const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(job->deadline - Clock::now());
          if (left.count() <= 0) {
            result.status = Status::Timeout;
          } else if (engine) {
            const auto dispatchReserve = std::chrono::milliseconds(16);
            const auto budget = job->request.commit ? left - dispatchReserve : std::min(left, std::chrono::milliseconds(200));
            result = budget.count() > 0 ? engine->evaluate(job->request, budget) : Result{.status = Status::Timeout};
          }
          finish(std::move(*job), std::move(result), m_epochs);
        }
      } catch (const std::exception& error) {
        kLog.warn("calculator request failed: {}", error.what());
        if (job) {
          finish(std::move(*job), {.status = Status::Invalid}, m_epochs);
        }
        if (rateSources) {
          DeferredCall::callLaterIfAlive(m_epochs, [ready = std::move(rateSources)] { ready({}); });
        }
        if (reload) {
          DeferredCall::callLaterIfAlive(m_epochs, [ready = std::move(reload)] { ready(false); });
        }
      }
    }
  }
} // namespace desk_calc
