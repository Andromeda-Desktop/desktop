#include "calculator/calculator_service.h"

#include "config/config_service.h"
#include "net/http_client.h"
#include "protocols/xdg_dirs.h"
#include "protocols/async_file_writer.h"

#include <glib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdlib>

namespace {
  bool validRateTable(const std::filesystem::path& path, const std::string& data) {
    if (data.empty() || data.size() > 2 * 1024 * 1024) {
      return false;
    }
    if (path.extension() == ".xml") {
      struct Ecb {
        bool dated = false;
        bool rates = false;
      } parsed;
      const GMarkupParser parser{.start_element = [](GMarkupParseContext*, const gchar* element,
          const gchar** names, const gchar** values, gpointer user, GError**) {
        if (std::string_view(element) != "Cube") {
          return;
        }
        auto& result = *static_cast<Ecb*>(user);
        std::string_view currency;
        std::string_view rate;
        for (unsigned i = 0; names[i] != nullptr; ++i) {
          std::string_view name(names[i]);
          if (name == "time") {
            result.dated |= std::string_view(values[i]).size() == 10;
          } else if (name == "currency") {
            currency = values[i];
          } else if (name == "rate") {
            rate = values[i];
          }
        }
        result.rates |= currency.size() == 3 && !rate.empty()
            && std::ranges::all_of(rate, [](char c) { return c == '.' || (c >= '0' && c <= '9'); });
      }};
      auto* context = g_markup_parse_context_new(&parser, G_MARKUP_TREAT_CDATA_AS_TEXT, &parsed, nullptr);
      const bool ok = g_markup_parse_context_parse(context, data.data(), static_cast<gssize>(data.size()), nullptr)
          && g_markup_parse_context_end_parse(context, nullptr) && parsed.dated && parsed.rates;
      g_markup_parse_context_free(context);
      return ok;
    }

    const auto parsed = nlohmann::json::parse(data, nullptr, false);
    if (path.filename() == "btc.json") {
      return parsed.is_object() && parsed.contains("data") && parsed["data"].is_object()
          && parsed["data"].contains("amount") && parsed["data"].contains("currency")
          && parsed["data"]["currency"] == "EUR";
    }
    if (path.filename() == "nrby.json") {
      return (parsed.is_array() && !parsed.empty() && parsed[0].contains("Cur_OfficialRate"))
          || (parsed.is_object() && parsed.contains("Cur_OfficialRate"));
    }
    return parsed.is_object() && ((parsed.contains("eur") && parsed["eur"].is_object())
        || (parsed.contains("usd") && parsed["usd"].is_object() && parsed["usd"].contains("alphaCode"))
        || (parsed.contains("baseCurrency") && parsed["baseCurrency"] == "EUR" && data.contains("currency_code")));
  }

  std::vector<std::string> providers(std::string preferred, const std::filesystem::path& path) {
    std::vector<std::string> urls{std::move(preferred)};
    if (path.filename() == "rates.json") {
      for (const auto* candidate : {"https://cdn.jsdelivr.net/npm/@fawazahmed0/currency-api@latest/v1/currencies/eur.json",
          "https://www.mycurrency.net/FR.json", "https://www.floatrates.com/daily/eur.json"}) {
        if (!std::ranges::contains(urls, candidate)) {
          urls.emplace_back(candidate);
        }
      }
    }
    return urls;
  }

  std::filesystem::path definitionsPath() {
    if (const char* dir = std::getenv("QALCULATE_USER_DIR"); dir != nullptr && *dir != '\0') {
      return std::filesystem::path(dir) / "definitions";
    }
    return std::filesystem::path(xdg::dataHome()) / "qalculate/definitions";
  }

  std::vector<std::filesystem::path> modulePaths() {
    std::error_code ec;
    const auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    std::vector<std::filesystem::path> paths;
    if (!ec) {
      paths.emplace_back(exe.parent_path() / "subprojects/libdesk-system/noctalia-calc.so");
    }
    paths.emplace_back(std::filesystem::path(NOCTALIA_INSTALL_PREFIX) / NOCTALIA_INSTALL_LIBDIR / "noctalia/noctalia-calc.so");
    return paths;
  }
} // namespace

CalculatorService::CalculatorService(ConfigService* config, HttpClient* http, DirectoryWatcher* directories)
    : m_config(config), m_http(http), m_directories(directories), m_worker(modulePaths()), m_definitions(definitionsPath()) {}

CalculatorService::~CalculatorService() {
  if (m_watch >= 0) {
    m_directories->unwatch(m_watch);
  }
}

void CalculatorService::submit(
    desk_calc::Consumer consumer, desk_calc::Request request, desk_calc::Worker::Complete complete
) {
  if (request.expression.empty() || request.expression.size() > 4096 || request.expression.contains('\0')) {
    cancel(consumer);
    complete({});
    return;
  }
  m_worker.submit(consumer, std::move(request), [this, consumer, complete = std::move(complete)](desk_calc::Result result) {
    if (consumer == desk_calc::Consumer::Launcher && result.status == desk_calc::Status::Success
        && result.value != result.normalizedExpression) {
      if (!std::exchange(m_launcherRatesChecked, true)) {
        refreshRates();
      }
    }
    complete(std::move(result));
  });
}

void CalculatorService::cancel(desk_calc::Consumer consumer) { m_worker.cancel(consumer); }

void CalculatorService::watchDefinitions() {
  std::error_code ec;
  if (m_directories != nullptr && m_watch < 0 && std::filesystem::is_directory(m_definitions, ec)) {
    m_watch = m_directories->watch(m_definitions, [this](DirectoryWatcher::Event event, const std::string&, const std::string&) {
      m_definitionsChanged = true;
      if (event == DirectoryWatcher::Event::Gone) {
        m_directories->unwatch(std::exchange(m_watch, -1));
      }
    });
    m_definitionsChanged |= m_watch >= 0;
  }
}

void CalculatorService::syncDefinitions() {
  watchDefinitions();
  if (std::exchange(m_definitionsChanged, false)) {
    m_worker.resetDefinitions();
  }
}

void CalculatorService::refreshRates(std::function<void(desk_calc::RateStatus)> complete) {
  using desk_calc::RateStatus;
  if (m_http == nullptr || m_config == nullptr || m_config->config().shell.offlineMode
      || !m_config->config().shell.launcher.fetchExchangeRates) {
    if (complete) {
      complete(RateStatus::Offline);
    }
    return;
  }
  if (complete) {
    if (m_rateWaiters.size() >= 16) {
      complete(RateStatus::Failed);
      return;
    }
    m_rateWaiters.push_back(std::move(complete));
  }
  if (std::exchange(m_refreshing, true)) {
    return;
  }
  m_worker.queryRateSources([this](desk_calc::RateSources sources) {
    if (m_config->config().shell.offlineMode || !m_config->config().shell.launcher.fetchExchangeRates) {
      ratesFinished(RateStatus::Offline);
      return;
    }
    if (sources.empty()) {
      ratesFinished(RateStatus::Failed);
      return;
    }
    std::erase_if(sources, [](const auto& source) { return HttpClient::isFresh(source.second, std::chrono::hours(24)); });
    if (sources.empty()) {
      ratesFinished(RateStatus::Current);
      return;
    }
    struct Group {
      std::size_t remaining = 0;
      bool any = false;
    };
    auto group = std::make_shared<Group>(Group{.remaining = sources.size()});
    for (auto& [url, file] : sources) {
      auto urls = providers(std::move(url), file);
      fetchRateSource(std::move(file), std::move(urls), [this, group](bool ok) {
        group->any |= ok;
        if (--group->remaining != 0) {
          return;
        }
        if (group->any) {
          m_worker.reloadRates([this](bool loaded) { ratesFinished(loaded ? RateStatus::Updated : RateStatus::Failed); });
        } else {
          ratesFinished(RateStatus::Failed);
        }
      });
    }
  });
}

void CalculatorService::fetchRateSource(
    std::filesystem::path path, std::vector<std::string> urls, std::function<void(bool)> complete
) {
  if (urls.empty() || m_config->config().shell.offlineMode || !m_config->config().shell.launcher.fetchExchangeRates) {
    complete(false);
    return;
  }
  auto url = std::move(urls.front());
  urls.erase(urls.begin());
  m_http->request({.url = std::move(url), .followRedirects = true},
      [this, alive = std::weak_ptr<int>(m_alive), path = std::move(path), urls = std::move(urls),
       complete = std::move(complete)](HttpResponse response) mutable {
        if (alive.expired()) {
          return;
        }
        if (!response.transportOk || response.status != 200) {
          fetchRateSource(std::move(path), std::move(urls), std::move(complete));
          return;
        }
        auto writePath = path;
        andromeda::runFileOpAsync([path = std::move(writePath), data = std::move(response.body)] {
          return validRateTable(path, data) && andromeda::writeFileReplacing(path, data);
        }, [this, alive, path = std::move(path), urls = std::move(urls), complete = std::move(complete)](bool ok) mutable {
          if (alive.expired()) {
            return;
          }
          if (ok) {
            complete(true);
          } else {
            fetchRateSource(std::move(path), std::move(urls), std::move(complete));
          }
        });
      });
}

void CalculatorService::ratesFinished(desk_calc::RateStatus status) {
  m_refreshing = false;
  auto waiters = std::exchange(m_rateWaiters, {});
  for (const auto& callback : waiters) {
    callback(status);
  }
}
