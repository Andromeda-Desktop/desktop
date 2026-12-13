#include "config/config_types.h"
#include "system/system_monitor_service.h"

#include <chrono>
#include <filesystem>
#include <print>
#include <string>
#include <thread>

namespace {

  int g_failures = 0;

  void expect(bool condition, const std::string& message) {
    if (!condition) {
      std::println(stderr, "system_monitor_service_test: FAIL: {}", message);
      ++g_failures;
    }
  }

  void testDiskSnapshot(SystemMonitorService& monitor) {
    const std::string path = std::filesystem::temp_directory_path().string();
    monitor.retainDiskPath(path);

    const auto disk = monitor.diskStats(path);
    expect(disk.has_value(), "a valid path should produce a disk snapshot");
    if (disk.has_value()) {
      expect(disk->totalBytes > 0, "disk total should be populated");
      expect(disk->freeBytes <= disk->totalBytes, "disk free bytes should not exceed the total");
      expect(disk->availableBytes <= disk->freeBytes, "available bytes should not exceed free bytes");
      expect(disk->usagePercent >= 0.0F && disk->usagePercent <= 100.0F, "disk usage should be a percentage");
    }
    monitor.releaseDiskPath(path);

    const std::string missingPath = path + "/definitely-not-a-noctalia-filesystem";
    monitor.retainDiskPath(missingPath);
    expect(!monitor.diskStats(missingPath).has_value(), "an unavailable path should not produce a zero snapshot");
    monitor.releaseDiskPath(missingPath);
  }

  void testSampleTimestamp(SystemMonitorService& monitor) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    SystemStats stats;
    do {
      stats = monitor.latest();
      if (stats.sampledAtWall != std::chrono::system_clock::time_point{}) {
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    } while (std::chrono::steady_clock::now() < deadline);

    expect(stats.sampledAtWall != std::chrono::system_clock::time_point{}, "a completed sample should carry wall time");
    expect(stats.sampledAtWall <= std::chrono::system_clock::now(), "sample wall time should not be in the future");
  }

  void testFreshSampleAfterReopen() {
    SystemConfig::MonitorConfig config;
    config.cpuPollSeconds = 60.0F;
    config.gpuPollSeconds = config.memoryPollSeconds = config.networkPollSeconds = config.diskPollSeconds = 0.0F;
    SystemMonitorService monitor(config);
    monitor.retainSampling();
    testSampleTimestamp(monitor);
    const auto previous = monitor.latest().sampledAt;
    monitor.releaseSampling();

    // Reopening after the worker parks must not wait for the previous window's 60 s poll.
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    monitor.retainSampling();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (monitor.latest().sampledAt == previous && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    expect(monitor.latest().sampledAt > previous, "reopening a monitor should immediately refresh stale statistics");
    monitor.releaseSampling();
  }

  void testMmStat() {
    const auto used = parseMmStatMemUsedTotal("25019691008 7721922560 7899881472        0 9261350912   580354   109321   220\n");
    expect(used == 7'899'881'472ULL, "mem_used_total is the third mm_stat field");
    expect(!parseMmStatMemUsedTotal("1 2").has_value(), "a short mm_stat has no mem_used_total");
    expect(!parseMmStatMemUsedTotal("").has_value(), "an empty mm_stat has no mem_used_total");
    expect(!parseMmStatMemUsedTotal("1 2 x 4").has_value(), "a non-numeric mem_used_total is rejected");
  }

} // namespace

int main() {
  testMmStat();
  SystemConfig::MonitorConfig config;
  config.cpuPollSeconds = 1.0F;
  config.gpuPollSeconds = 0.0F;
  config.memoryPollSeconds = 0.0F;
  config.networkPollSeconds = 0.0F;
  config.diskPollSeconds = 1.0F;

  SystemMonitorService monitor(config);
  monitor.retainSampling();
  testDiskSnapshot(monitor);
  testSampleTimestamp(monitor);
  testFreshSampleAfterReopen();
  return g_failures == 0 ? 0 : 1;
}
