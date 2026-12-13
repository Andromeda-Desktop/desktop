#pragma once

#include "calculator/calculation_worker.h"
#include "core/files/directory_watcher.h"

class ConfigService;
class HttpClient;

class CalculatorService {
public:
  CalculatorService(ConfigService* config, HttpClient* http, DirectoryWatcher* directories);
  ~CalculatorService();

  void submit(desk_calc::Consumer consumer, desk_calc::Request request, desk_calc::Worker::Complete complete);
  void cancel(desk_calc::Consumer consumer);
  void syncDefinitions();
  void refreshRates(std::function<void(desk_calc::RateStatus)> complete = {});

private:
  void watchDefinitions();
  void fetchRateSource(std::filesystem::path path, std::vector<std::string> urls, std::function<void(bool)> complete);
  void ratesFinished(desk_calc::RateStatus status);

  ConfigService* m_config;
  HttpClient* m_http;
  DirectoryWatcher* m_directories;
  desk_calc::Worker m_worker;
  std::filesystem::path m_definitions;
  DirectoryWatcher::WatchId m_watch = -1;
  bool m_definitionsChanged = false;
  bool m_launcherRatesChecked = false;
  bool m_refreshing = false;
  std::vector<std::function<void(desk_calc::RateStatus)>> m_rateWaiters;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
