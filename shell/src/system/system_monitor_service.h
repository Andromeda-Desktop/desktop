#pragma once


#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

struct SystemStats {
  struct NetThroughput {
    double rxBytesPerSec{0.0};
    double txBytesPerSec{0.0};
  };

  std::chrono::steady_clock::time_point sampledAt;
  std::chrono::system_clock::time_point sampledAtWall;
  double cpuUsagePercent{0.0};
  bool cpuUsageAvailable{false}; // two samples were taken
  double cpuUserPercent{0.0};   // user + nice share of cpuUsagePercent
  double cpuSystemPercent{0.0}; // system + irq + softirq share
  // Per-core usage in /proc/stat order. Empty unless a consumer holds a retainCpuCores()
  // reference; sampled on its own fixed 1s cadence. Offline cores are absent from /proc/stat,
  // so the length can change and an entry's position is not its core id.
  std::vector<double> cpuCoreUsagePercent;
  double ramUsagePercent{0.0};
  std::uint64_t ramUsedMb{0};
  std::uint64_t ramTotalMb{0};
  std::uint64_t cachedMb{0};     // meminfo Active(file) + Inactive(file)
  std::uint64_t swapUsedMb{0};
  std::uint64_t swapTotalMb{0};
  bool zramAvailable{false};     // a zram device exists
  std::uint64_t zramUsedMb{0};   // RAM the zram devices hold for their compressed pages
  std::optional<double> cpuTempC;
  bool cpuTempAvailable{false};
  double cpuFreqMhz{0.0};
  std::optional<double> cpuMaxFreqMhz;
  bool cpuThrottled{false}; // for heat, a moment ago; Intel only, read with the temperature
  bool cpuFreqAvailable{false};
  std::optional<double> gpuTempC;
  std::optional<double> gpuUsagePercent;
  bool gpuUsageAvailable{false}; // a source exists; its first percent can take two readings
  std::optional<std::uint64_t> gpuVramUsedBytes;
  std::optional<std::uint64_t> gpuVramTotalBytes;
  double netRxBytesPerSec{0.0};
  double netTxBytesPerSec{0.0};
  std::unordered_map<std::string, NetThroughput> netThroughputByInterface;
  double loadAvg1{0.0};
  double loadAvg5{0.0};
  double loadAvg15{0.0};
};

struct DiskStats {
  float usagePercent{0.0F};
  std::uint64_t totalBytes{0};
  std::uint64_t freeBytes{0};
  std::uint64_t availableBytes{0};
};

// mem_used_total (third field, bytes) of one /sys/block/zram<N>/mm_stat; nullopt when the line has fewer fields.
[[nodiscard]] std::optional<std::uint64_t> parseMmStatMemUsedTotal(std::string_view mmStat);

class SystemMonitorService {
public:
  SystemMonitorService();
  ~SystemMonitorService();

  SystemMonitorService(const SystemMonitorService&) = delete;
  SystemMonitorService& operator=(const SystemMonitorService&) = delete;

  static constexpr int kHistorySize = 120;
  // Memory a new process can still take, in KiB, read now (no sampling needed); nullopt when it cannot be read.
  [[nodiscard]] static std::optional<std::uint64_t> availableMemoryKb();
  // Per-core CPU sampling cadence. Fixed rather than configurable: it is opt-in via
  // retainCpuCores(), and its only consumers want per-second resolution.
  static constexpr std::chrono::seconds kCpuCoreInterval{1};

  // The sampling thread runs only while a reference or a touchSampling() lease is held.
  void retainSampling();
  void releaseSampling();
  // For a reader that is always on screen. With only these references every reading is at least restingInterval()
  // apart, so the numbers in the bar cost next to nothing; a full reference brings back the usual pace at once.
  void retainResting();
  void releaseResting();
  // 4 s on mains and 10 s on battery.
  [[nodiscard]] static constexpr std::chrono::seconds restingInterval(bool onBattery) noexcept {
    return std::chrono::seconds(onBattery ? 10 : 4);
  }
  void setOnBattery(bool onBattery);
  // Keeps sampling for 10 s, for readers with no lifetime to tie a reference to.
  void touchSampling();
  // From false to true no GPU driver session is open: a query blocks in a driver that suspends or resumes.
  void setDriversAwake(bool awake);
  [[nodiscard]] SystemStats latest() const;
  [[nodiscard]] std::vector<SystemStats> history(int windowSize = kHistorySize) const;
  [[nodiscard]] std::chrono::steady_clock::duration historySampleInterval() const noexcept;
  [[nodiscard]] double netRxBytesPerSec(std::string_view interfaceName = {}) const;
  [[nodiscard]] double netTxBytesPerSec(std::string_view interfaceName = {}) const;

  void retainCpuTemp();
  void releaseCpuTemp();
  void retainCpuCores();
  void releaseCpuCores();
  void retainGpuTemp();
  void releaseGpuTemp();
  void retainGpuUsage();
  void releaseGpuUsage();
  void retainGpuVram();
  void releaseGpuVram();
  void retainDiskPath(const std::string& path);
  void releaseDiskPath(const std::string& path);
  [[nodiscard]] float diskUsagePercent(const std::string& path) const;
  [[nodiscard]] std::optional<DiskStats> diskStats(const std::string& path) const;
  [[nodiscard]] std::vector<float> diskHistory(const std::string& path, int windowSize = kHistorySize) const;
  [[nodiscard]] std::uint64_t diskTotalBytes(const std::string& path) const;
  [[nodiscard]] std::uint64_t diskFreeBytes(const std::string& path) const;
  [[nodiscard]] std::uint64_t diskAvailBytes(const std::string& path) const;

private:
  struct NvidiaNvmlReader;
  struct AmdRsmiReader;
  struct IntelGpuReader;

  struct DiskHistory {
    int refs = 0;
    float latestPercent = 0.0F;
    std::uint64_t latestTotalBytes = 0;
    std::uint64_t latestFreeBytes = 0;
    std::uint64_t latestAvailBytes = 0;
    std::array<float, kHistorySize> history{};
  };

  struct GpuVramData {
    std::uint64_t usedBytes{0};
    std::uint64_t totalBytes{0};
    std::string source;
  };

  enum class NvidiaDisplayDeviceState { None, InactiveOnly, Active };

  struct GpuTempData {
    std::optional<double> tempC;
    std::string source;
    std::string detail;
  };

  struct GpuUsageData {
    std::optional<double> percent;
    std::string source;
  };

  void start();
  void stop();
  void samplingLoop();
  void logDetectedSources();
  void releaseGpuReaders();

  struct MemData {
    std::uint64_t totalKb{0};
    std::uint64_t usedKb{0};
    std::uint64_t cachedKb{0};
    std::uint64_t swapTotalKb{0};
    std::uint64_t swapUsedKb{0};
  };
  [[nodiscard]] static std::optional<MemData> readMemoryKb();
  // Sum of mem_used_total over /sys/block/zram*, in bytes; nullopt when no zram device reports.
  [[nodiscard]] static std::optional<std::uint64_t> readZramUsedBytes();
  [[nodiscard]] static std::optional<double> readCpuTempCelsius();
  [[nodiscard]] static NvidiaDisplayDeviceState detectNvidiaPciDisplayDeviceState();
  [[nodiscard]] NvidiaNvmlReader& ensureNvmlReader();
  [[nodiscard]] AmdRsmiReader& ensureAmdRsmiReader();
  [[nodiscard]] IntelGpuReader& ensureIntelGpuReader();
  [[nodiscard]] GpuTempData readGpuTempData(NvidiaDisplayDeviceState nvidiaDisplayState);
  [[nodiscard]] GpuUsageData readGpuUsageData(NvidiaDisplayDeviceState nvidiaDisplayState);
  [[nodiscard]] GpuUsageData readIntelGpuUsageData();
  [[nodiscard]] std::optional<GpuVramData> readIntelGpuVram();
  [[nodiscard]] std::optional<GpuVramData> readGpuVramData(NvidiaDisplayDeviceState nvidiaDisplayState);
  [[nodiscard]] std::optional<double> readGpuTempCelsius();
  [[nodiscard]] std::optional<double> readGpuUsagePercent();
  [[nodiscard]] std::optional<GpuVramData> readGpuVram();

  struct NetIfaceBytes {
    std::uint64_t rx{0};
    std::uint64_t tx{0};
  };
  [[nodiscard]] static std::optional<std::unordered_map<std::string, NetIfaceBytes>> readNetBytes();
  [[nodiscard]] static std::optional<std::array<double, 3>> readLoadAvg();

  std::atomic<bool> m_running{false};
  int m_samplingRefs = 0;                                   // guarded by m_wakeMutex
  int m_restingRefs = 0;                                    // guarded by m_wakeMutex
  bool m_onBattery = false;                                 // guarded by m_wakeMutex
  std::chrono::steady_clock::time_point m_samplingLeaseEnd; // guarded by m_wakeMutex
  std::atomic<bool> m_driversAwake{true};
  std::atomic<int> m_cpuTempRefs{0};
  std::atomic<int> m_cpuCoreRefs{0};
  std::atomic<int> m_gpuTempRefs{0};
  std::atomic<int> m_gpuUsageRefs{0};
  std::atomic<int> m_gpuVramRefs{0};
  std::thread m_thread;
  std::mutex m_wakeMutex;
  std::condition_variable m_wakeCv;
  // Bumped under m_wakeMutex so a metric being retained for the first time
  // interrupts the sampling loop's wait instead of leaving it parked on a stale deadline.
  std::atomic<std::uint64_t> m_wakeGeneration{0};

  mutable std::mutex m_statsMutex;
  SystemStats m_latest;
  std::array<SystemStats, kHistorySize> m_history{};
  int m_historyHead = 0;
  std::unordered_map<std::string, DiskHistory> m_diskHistories;
  std::unordered_map<std::string, NetIfaceBytes> m_prevNetBytes;
  // Sampling thread only.
  bool m_gpuSourcesLogged = false;
  std::unique_ptr<NvidiaNvmlReader> m_nvidiaNvmlReader;
  std::unique_ptr<AmdRsmiReader> m_amdRsmiReader;
  std::unique_ptr<IntelGpuReader> m_intelGpuReader;
};
