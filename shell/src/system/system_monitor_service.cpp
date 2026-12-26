#include "system/system_monitor_service.h"
#include "protocols/crash_capture.h"
#include "util/thread_name.h"

#include "core/log.h"
#include "system/cpu_freq.h"
#include "system/cpu_stat.h"
#include "system/cpu_temp_sensor.h"
#include "system/format_units.h"
#include "system/intel_gpu.h"
#include "util/file_utils.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/statvfs.h>
#include <unordered_map>
#include <vector>

namespace {

  [[nodiscard]] SystemStats makeInitialHistoryStats() {
    SystemStats stats;
    stats.cpuTempC = 40.0;
    return stats;
  }

  template <typename T, std::size_t N>
  [[nodiscard]] std::vector<T> historyWindowFromRing(const std::array<T, N>& ring, int head, int windowSize) {
    if (windowSize <= 0) {
      return {};
    }

    const int ringSize = static_cast<int>(N);
    const int clampedWindow = std::min(windowSize, ringSize);
    std::vector<T> result;
    result.reserve(static_cast<std::size_t>(clampedWindow));
    const int start = (head - clampedWindow + ringSize) % ringSize;
    for (int i = 0; i < clampedWindow; ++i) {
      const int idx = (start + i) % ringSize;
      result.push_back(ring[static_cast<std::size_t>(idx)]);
    }
    return result;
  }

  std::optional<double> readTempInputCelsius(const std::filesystem::path& path) {
    std::ifstream file{path};
    if (!file.is_open()) {
      return std::nullopt;
    }

    long long raw = 0;
    file >> raw;
    if (file.fail() || raw <= 0) {
      return std::nullopt;
    }

    // Most Linux temp files are millidegrees Celsius.
    if (raw >= 1000) {
      return static_cast<double>(raw) / 1000.0;
    }
    return static_cast<double>(raw);
  }

  std::optional<std::uint64_t> readUint64File(const std::filesystem::path& path) {
    std::ifstream file{path};
    if (!file.is_open()) {
      return std::nullopt;
    }

    std::uint64_t value = 0;
    file >> value;
    if (file.fail()) {
      return std::nullopt;
    }
    return value;
  }

  struct TempSensorReading {
    double tempC = 0.0;
    int score = -1;
    std::string source;
    bool isNvidia = false;
  };

  struct GpuHwmonProbe {
    std::optional<TempSensorReading> reading;
    bool foundNvidia = false;
  };

  struct GpuVramReading {
    std::uint64_t usedBytes = 0;
    std::uint64_t totalBytes = 0;
    std::string source;
    bool isNvidia = false;
  };

  struct AmdGpuSysfsDevice {
    std::filesystem::path devicePath;
    std::filesystem::path hwmonPath;
    bool hasBusy = false;
    bool hasTemp = false;
    bool hasVram = false;
  };

  [[nodiscard]] bool hasUsableVram(const GpuVramReading& reading) {
    return reading.totalBytes > 0 && reading.usedBytes <= reading.totalBytes;
  }

  constexpr auto kSamplingLease = std::chrono::seconds(10);

  constexpr auto kCpuInterval = std::chrono::seconds(2);
  constexpr auto kGpuInterval = std::chrono::seconds(5);
  constexpr auto kMemoryInterval = std::chrono::seconds(2);
  constexpr auto kNetworkInterval = std::chrono::seconds(3);
  constexpr auto kDiskInterval = std::chrono::seconds(10);
  // Graph history snapshots and scroll timing follow the fastest metric poll.
  constexpr auto kHistoryInterval = std::min({kCpuInterval, kGpuInterval, kMemoryInterval, kNetworkInterval, kDiskInterval});

  [[nodiscard]] double netRxFromStats(const SystemStats& stats, std::string_view interfaceName) {
    if (interfaceName.empty()) {
      return stats.netRxBytesPerSec;
    }
    if (const auto it = stats.netThroughputByInterface.find(std::string(interfaceName));
        it != stats.netThroughputByInterface.end()) {
      return it->second.rxBytesPerSec;
    }
    return 0.0;
  }

  [[nodiscard]] double netTxFromStats(const SystemStats& stats, std::string_view interfaceName) {
    if (interfaceName.empty()) {
      return stats.netTxBytesPerSec;
    }
    if (const auto it = stats.netThroughputByInterface.find(std::string(interfaceName));
        it != stats.netThroughputByInterface.end()) {
      return it->second.txBytesPerSec;
    }
    return 0.0;
  }

  void mergeGpuVram(GpuVramReading& target, const GpuVramReading& source) {
    if (!hasUsableVram(source)) {
      return;
    }
    target.usedBytes += source.usedBytes;
    target.totalBytes += source.totalBytes;
    if (target.source.empty()) {
      target.source = source.source;
    } else if (!source.source.empty()) {
      target.source += " + " + source.source;
    }
    target.isNvidia = target.isNvidia || source.isNvidia;
  }

  std::string formatHwmonTempSource(
      const std::string& hwmonName, const std::string& label, const std::filesystem::path& inputPath
  ) {
    const std::string name = hwmonName.empty() ? "unknown" : hwmonName;
    if (label.empty()) {
      return std::format("hwmon:{} {}", name, inputPath.string());
    }
    return std::format("hwmon:{} label=\"{}\" {}", name, label, inputPath.string());
  }

  bool isBetterHwmonSensor(int score, double tempC, int bestScore, const std::optional<double>& bestTemp) {
    return score > bestScore || (score == bestScore && (!bestTemp.has_value() || tempC > *bestTemp));
  }

  int scoreGpuHwmonSensor(const std::string& hwmonName, const std::string& label) {
    const std::string name = StringUtils::toLower(hwmonName);
    const std::string lbl = StringUtils::toLower(label);

    int score = 0;
    if (name == "amdgpu" || name.contains("nvidia") || name == "i915" || name == "xe") {
      score += 20;
    } else if (name == "nouveau") {
      score += 10;
    } else {
      return -1;
    }

    if (lbl.contains("junction") || lbl.contains("edge")) {
      score += 30;
    } else if (lbl.contains("gpu") || lbl.contains("mem")) {
      score += 25;
    }

    return score;
  }

  bool isInactiveRuntimeStatus(const std::string& status) {
    const std::string normalized = StringUtils::toLower(status);
    return normalized == "suspended" || normalized == "suspending";
  }

  // A runtime-suspended GPU has no reading to give, and a sysfs attribute that goes through the
  // driver resumes it. power/runtime_status is served by the PM core, so asking never wakes it.
  // Devices without runtime PM report "unsupported" and are read normally.
  bool isDeviceRuntimeSuspended(const std::filesystem::path& devicePath) {
    const auto status = FileUtils::readSmallTextFile(devicePath / "power" / "runtime_status");
    return status.has_value() && isInactiveRuntimeStatus(*status);
  }

  bool isGpuHwmonAwake(const std::filesystem::path& hwmonPath) {
    const auto deviceLink = hwmonPath / "device";
    if (!std::filesystem::exists(deviceLink)) {
      return true;
    }
    return !isDeviceRuntimeSuspended(deviceLink);
  }

  bool isDrmCardName(const std::string& name) {
    if (!name.starts_with("card") || name.size() == 4) {
      return false;
    }
    return std::all_of(name.begin() + 4, name.end(), [](char ch) { return ch >= '0' && ch <= '9'; });
  }

  std::filesystem::path findAmdGpuHwmonPath(const std::filesystem::path& devicePath) {
    namespace fs = std::filesystem;

    const fs::path hwmonDir = devicePath / "hwmon";
    std::error_code ec;
    if (!fs::is_directory(hwmonDir, ec)) {
      return {};
    }

    for (fs::directory_iterator it{hwmonDir, ec}, end; !ec && it != end; it.increment(ec)) {
      std::error_code entryError;
      if (it->is_directory(entryError)) {
        return it->path();
      }
    }
    return {};
  }

  std::vector<AmdGpuSysfsDevice> findAmdGpuSysfsDevices() {
    namespace fs = std::filesystem;

    std::vector<AmdGpuSysfsDevice> devices;
    const fs::path drmRoot{"/sys/class/drm"};
    std::error_code ec;
    if (!fs::is_directory(drmRoot, ec)) {
      return devices;
    }

    for (fs::directory_iterator it{drmRoot, ec}, end; !ec && it != end; it.increment(ec)) {
      const fs::directory_entry& entry = *it;
      std::error_code entryError;
      if (!entry.is_directory(entryError) || !isDrmCardName(entry.path().filename().string())) {
        continue;
      }

      const fs::path devicePath = entry.path() / "device";
      if (!fs::exists(devicePath, entryError)) {
        continue;
      }

      if (FileUtils::readSmallTextFile(devicePath / "vendor").value_or("") != "0x1002") {
        continue;
      }

      const fs::path driverLink = fs::read_symlink(devicePath / "driver", entryError);
      if (entryError || driverLink.filename().string() != "amdgpu") {
        continue;
      }

      // Skipping a suspended card leaves multi-GPU systems reading the one that is awake, which is
      // the one doing the rendering.
      if (isDeviceRuntimeSuspended(devicePath)) {
        continue;
      }

      AmdGpuSysfsDevice device;
      device.devicePath = devicePath;
      device.hwmonPath = findAmdGpuHwmonPath(devicePath);
      device.hasBusy = fs::exists(devicePath / "gpu_busy_percent", entryError);
      device.hasVram = fs::exists(devicePath / "mem_info_vram_total", entryError);
      if (!device.hwmonPath.empty()) {
        device.hasTemp = fs::exists(device.hwmonPath / "temp1_input", entryError);
      }

      if (device.hasBusy || device.hasVram || device.hasTemp) {
        devices.push_back(std::move(device));
      }
    }

    return devices;
  }

  struct SysfsGpuUsageReading {
    double percent = 0.0;
    std::string source;
  };

  std::optional<SysfsGpuUsageReading> readAmdGpuSysfsUsage() {
    for (const auto& device : findAmdGpuSysfsDevices()) {
      if (!device.hasBusy) {
        continue;
      }
      const std::filesystem::path busyPath = device.devicePath / "gpu_busy_percent";
      const auto value = readUint64File(busyPath);
      if (!value.has_value()) {
        continue;
      }

      return SysfsGpuUsageReading{
          .percent = static_cast<double>(std::clamp<std::uint64_t>(*value, 0, 100)),
          .source = std::format("amdgpu sysfs:{}", busyPath.string()),
      };
    }

    return std::nullopt;
  }

  std::optional<TempSensorReading> readAmdGpuSysfsTempSensor() {
    for (const auto& device : findAmdGpuSysfsDevices()) {
      if (!device.hasTemp) {
        continue;
      }

      const std::filesystem::path tempPath = device.hwmonPath / "temp1_input";
      const auto tempC = readTempInputCelsius(tempPath);
      if (!tempC.has_value()) {
        continue;
      }

      return TempSensorReading{
          .tempC = *tempC, .score = 0, .source = std::format("amdgpu sysfs:{}", tempPath.string())
      };
    }

    return std::nullopt;
  }

  std::optional<GpuVramReading> readAmdGpuVram() {
    GpuVramReading total;
    int deviceCount = 0;
    std::string firstSource;

    for (const auto& device : findAmdGpuSysfsDevices()) {
      if (!device.hasVram) {
        continue;
      }

      const std::filesystem::path usedPath = device.devicePath / "mem_info_vram_used";
      const std::filesystem::path totalPath = device.devicePath / "mem_info_vram_total";
      const auto used = readUint64File(usedPath);
      const auto available = readUint64File(totalPath);
      if (!used.has_value() || !available.has_value() || *available == 0 || *used > *available) {
        continue;
      }

      ++deviceCount;
      if (firstSource.empty()) {
        firstSource = usedPath.string();
      }
      mergeGpuVram(
          total, GpuVramReading{.usedBytes = *used, .totalBytes = *available, .source = {}, .isNvidia = false}
      );
    }

    if (deviceCount <= 0 || !hasUsableVram(total)) {
      return std::nullopt;
    }

    total.source = deviceCount == 1 ? std::format("amdgpu:{}", firstSource)
                                    : std::format("amdgpu sysfs ({} devices)", deviceCount);
    return total;
  }

  noctalia::system::cpu_temp::ProbeResult readCpuTempSensor() {
    try {
      return noctalia::system::cpu_temp::read("/sys/class/hwmon", "/sys/class/thermal");
    } catch (const std::filesystem::filesystem_error&) {
      return noctalia::system::cpu_temp::ProbeResult{
          .reading = std::nullopt, .error = "CPU temperature sensor scan failed"
      };
    }
  }

  GpuHwmonProbe readGpuHwmonTempSensor() {
    namespace fs = std::filesystem;

    GpuHwmonProbe probe;
    const fs::path hwmonRoot{"/sys/class/hwmon"};
    // A hwmon device can unbind or suspend between the listing and a read: every step takes an error code.
    std::error_code rootError;
    if (!fs::is_directory(hwmonRoot, rootError)) {
      return probe;
    }

    int bestScore = -1;
    for (fs::directory_iterator it{hwmonRoot, rootError}, end; !rootError && it != end; it.increment(rootError)) {
      const fs::directory_entry& hwmonEntry = *it;
      std::error_code entryError;
      if (!hwmonEntry.is_directory(entryError)) {
        continue;
      }

      const std::string hwmonName = FileUtils::readSmallTextFile(hwmonEntry.path() / "name").value_or("");
      const int nameScore = scoreGpuHwmonSensor(hwmonName, "");
      if (nameScore < 0) {
        continue;
      }

      const std::string normalizedName = StringUtils::toLower(hwmonName);
      const bool isNvidia = normalizedName == "nvidia" || normalizedName.contains("nvidia");

      if (!isGpuHwmonAwake(hwmonEntry.path())) {
        continue;
      }

      std::error_code dirError;
      for (fs::directory_iterator file{hwmonEntry.path(), dirError}, fileEnd; !dirError && file != fileEnd;
           file.increment(dirError)) {
        const fs::directory_entry& fileEntry = *file;
        std::error_code fileError;
        if (!fileEntry.is_regular_file(fileError)) {
          continue;
        }

        const std::string fileName = fileEntry.path().filename().string();
        if (!fileName.starts_with("temp") || !fileName.ends_with("_input")) {
          continue;
        }

        const std::string base = fileName.substr(0, fileName.size() - 6);
        const std::string label = FileUtils::readSmallTextFile(hwmonEntry.path() / (base + "_label")).value_or("");
        const auto tempC = readTempInputCelsius(fileEntry.path());
        if (!tempC.has_value()) {
          continue;
        }

        const int score = scoreGpuHwmonSensor(hwmonName, label);
        if (isNvidia) {
          probe.foundNvidia = true;
        }
        if (isBetterHwmonSensor(
                score, *tempC, bestScore,
                probe.reading.has_value() ? std::optional<double>{probe.reading->tempC} : std::nullopt
            )) {
          bestScore = score;
          probe.reading = TempSensorReading{
              .tempC = *tempC,
              .score = score,
              .source = formatHwmonTempSource(hwmonName, label, fileEntry.path()),
              .isNvidia = isNvidia
          };
        }
      }
    }

    return probe;
  }

  constexpr int kNvmlSuccess = 0;
  constexpr unsigned int kNvmlTemperatureGpu = 0;

  using NvmlReturn = int;
  using NvmlDevice = struct nvmlDevice_st*;
  using NvmlInitFn = NvmlReturn (*)();
  using NvmlShutdownFn = NvmlReturn (*)();
  using NvmlDeviceGetCountFn = NvmlReturn (*)(unsigned int*);
  using NvmlDeviceGetHandleByIndexFn = NvmlReturn (*)(unsigned int, NvmlDevice*);
  using NvmlDeviceGetTemperatureFn = NvmlReturn (*)(NvmlDevice, unsigned int, unsigned int*);
  struct NvmlUsage {
    unsigned int gpu = 0;
    unsigned int memory = 0;
  };
  using NvmlDeviceGetUsageRatesFn = NvmlReturn (*)(NvmlDevice, NvmlUsage*);

  struct NvmlMemory {
    unsigned long long total = 0;
    unsigned long long free = 0;
    unsigned long long used = 0;
  };
  using NvmlDeviceGetMemoryInfoFn = NvmlReturn (*)(NvmlDevice, NvmlMemory*);

  template <typename T> bool loadDlsymFunction(void* library, const char* name, T& out) {
    void* symbol = dlsym(library, name);
    if (symbol == nullptr) {
      return false;
    }
    std::memcpy(&out, &symbol, sizeof(out));
    return true;
  }

  template <typename T> bool loadDlsymFunction(void* library, const char* preferred, const char* fallback, T& out) {
    return loadDlsymFunction(library, preferred, out) || loadDlsymFunction(library, fallback, out);
  }

  constexpr int kRsmiSuccess = 0;
  constexpr std::uint32_t kRsmiTempTypeEdge = 0;
  constexpr int kRsmiTempCurrent = 0;
  constexpr int kRsmiTempMax = 1;
  constexpr std::size_t kRsmiDeviceNameBufferSize = 128;
  constexpr std::uint32_t kRsmiMaxNumFrequenciesV5 = 32;
  constexpr std::uint32_t kRsmiMaxNumFrequenciesV6 = 33;

  using RsmiReturn = int;
  struct RsmiVersion {
    std::uint32_t major = 0;
    std::uint32_t minor = 0;
    std::uint32_t patch = 0;
    const char* build = nullptr;
  };
  struct RsmiFrequenciesV5 {
    std::uint32_t numSupported = 0;
    std::uint32_t current = 0;
    std::uint64_t frequency[kRsmiMaxNumFrequenciesV5]{};
  };
  struct RsmiFrequenciesV6 {
    bool hasDeepSleep = false;
    std::uint32_t numSupported = 0;
    std::uint32_t current = 0;
    std::uint64_t frequency[kRsmiMaxNumFrequenciesV6]{};
  };
  using RsmiInitFn = RsmiReturn (*)(std::uint64_t);
  using RsmiShutdownFn = RsmiReturn (*)();
  using RsmiVersionGetFn = RsmiReturn (*)(RsmiVersion*);
  using RsmiNumMonitorDevicesFn = RsmiReturn (*)(std::uint32_t*);
  using RsmiDevNameGetFn = RsmiReturn (*)(std::uint32_t, char*, std::size_t);
  using RsmiDevPowerCapGetFn = RsmiReturn (*)(std::uint32_t, std::uint32_t, std::uint64_t*);
  using RsmiDevTempMetricGetFn = RsmiReturn (*)(std::uint32_t, std::uint32_t, int, std::int64_t*);
  using RsmiDevBusyPercentGetFn = RsmiReturn (*)(std::uint32_t, std::uint32_t*);
  using RsmiDevMemoryBusyPercentGetFn = RsmiReturn (*)(std::uint32_t, std::uint32_t*);
  using RsmiDevGpuClockFreqGetV5Fn = RsmiReturn (*)(std::uint32_t, int, RsmiFrequenciesV5*);
  using RsmiDevGpuClockFreqGetV6Fn = RsmiReturn (*)(std::uint32_t, int, RsmiFrequenciesV6*);
  using RsmiDevPowerAverageGetFn = RsmiReturn (*)(std::uint32_t, std::uint32_t, std::uint64_t*);
  using RsmiDevMemoryTotalGetFn = RsmiReturn (*)(std::uint32_t, int, std::uint64_t*);
  using RsmiDevMemoryUsageGetFn = RsmiReturn (*)(std::uint32_t, int, std::uint64_t*);
  using RsmiDevPciThroughputGetFn = RsmiReturn (*)(std::uint32_t, std::uint64_t*, std::uint64_t*, std::uint64_t*);

  constexpr Logger kLog("sysmon");

  // Tunnels, bridges and VLANs have no device link; their traffic also crosses a physical interface.
  bool isPhysicalInterface(const std::string& iface) {
    std::error_code ec;
    return std::filesystem::exists(std::filesystem::path{"/sys/class/net"} / iface / "device", ec);
  }

  std::uint64_t readZfsEvictableArcKb() {
    std::ifstream file{"/proc/spl/kstat/zfs/arcstats"};
    if (!file.is_open()) {
      return 0;
    }

    std::uint64_t arcSize = 0;
    std::uint64_t arcMin = 0;
    std::string line;
    while (std::getline(file, line)) {
      std::string key;
      std::uint32_t type = 0;
      std::uint64_t value = 0;

      std::istringstream iss{line};
      if (iss >> key >> type >> value) {
        if (key == "size") {
          arcSize = value;
        } else if (key == "c_min") {
          arcMin = value;
        }
      }
    }

    if (arcSize > arcMin) {
      return (arcSize - arcMin) / 1024;
    }
    return 0;
  }

} // namespace

struct SystemMonitorService::AmdRsmiReader {
  ~AmdRsmiReader() { close(); }

  [[nodiscard]] bool ready() { return ensureReady(); }

  [[nodiscard]] std::optional<TempSensorReading> readTempSensor() {
    if (!ensureReady()) {
      return std::nullopt;
    }

    for (std::uint32_t i = 0; i < m_deviceCount; ++i) {
      std::int64_t temp = 0;
      if (m_tempMetricGet(i, kRsmiTempTypeEdge, kRsmiTempCurrent, &temp) != kRsmiSuccess || temp <= 0) {
        continue;
      }

      const double tempC = static_cast<double>(temp) / 1000.0;
      return TempSensorReading{
          .tempC = tempC,
          .score = 0,
          .source = m_deviceCount == 1 ? std::string{"rocm-smi"}
                                       : std::format("rocm-smi:device{}", static_cast<unsigned int>(i))
      };
    }

    return std::nullopt;
  }

  [[nodiscard]] std::optional<SysfsGpuUsageReading> readUsage() {
    if (!ensureReady()) {
      return std::nullopt;
    }

    for (std::uint32_t i = 0; i < m_deviceCount; ++i) {
      std::uint32_t usage = 0;
      if (m_busyPercentGet(i, &usage) != kRsmiSuccess) {
        continue;
      }

      return SysfsGpuUsageReading{
          .percent = static_cast<double>(usage),
          .source = m_deviceCount == 1 ? std::string{"rocm-smi"}
                                       : std::format("rocm-smi:device{}", static_cast<unsigned int>(i)),
      };
    }

    return std::nullopt;
  }

private:
  enum class State { Uninitialized, Unavailable, Ready };

  [[nodiscard]] bool ensureReady() {
    if (m_state == State::Ready) {
      return true;
    }
    if (m_state == State::Unavailable) {
      return false;
    }

    constexpr const char* kLibraries[] = {
        "/opt/rocm/lib/librocm_smi64.so", "librocm_smi64.so",   "librocm_smi64.so.5",
        "librocm_smi64.so.1.0",           "librocm_smi64.so.6", "librocm_smi64.so.7",
    };

    for (const char* library : kLibraries) {
      m_library = dlopen(library, RTLD_LAZY);
      if (m_library != nullptr) {
        break;
      }
    }
    if (m_library == nullptr) {
      m_state = State::Unavailable;
      return false;
    }

    if (!loadDlsymFunction(m_library, "rsmi_init", m_init)
        || !loadDlsymFunction(m_library, "rsmi_shut_down", m_shutdown)
        || !loadDlsymFunction(m_library, "rsmi_version_get", m_versionGet)
        || !loadDlsymFunction(m_library, "rsmi_num_monitor_devices", m_numMonitorDevices)
        || !loadDlsymFunction(m_library, "rsmi_dev_name_get", m_nameGet)
        || !loadDlsymFunction(m_library, "rsmi_dev_power_cap_get", m_powerCapGet)
        || !loadDlsymFunction(m_library, "rsmi_dev_temp_metric_get", m_tempMetricGet)
        || !loadDlsymFunction(m_library, "rsmi_dev_busy_percent_get", m_busyPercentGet)
        || !loadDlsymFunction(m_library, "rsmi_dev_memory_busy_percent_get", m_memoryBusyPercentGet)
        || !loadDlsymFunction(m_library, "rsmi_dev_power_ave_get", m_powerAverageGet)
        || !loadDlsymFunction(m_library, "rsmi_dev_memory_total_get", m_memoryTotalGet)
        || !loadDlsymFunction(m_library, "rsmi_dev_memory_usage_get", m_memoryUsageGet)
        || !loadDlsymFunction(m_library, "rsmi_dev_pci_throughput_get", m_pciThroughputGet)) {
      return failInit();
    }

    if (m_init(0) != kRsmiSuccess) {
      return failInit();
    }
    m_rsmiInitialized = true;

    RsmiVersion version;
    if (m_versionGet(&version) != kRsmiSuccess) {
      return failInit();
    }

    std::uint32_t effectiveMajor = version.major;
    if (version.major == 1) {
      const bool hasV6Symbol = dlsym(m_library, "rsmi_dev_activity_metric_get") != nullptr;
      (void)dlerror();
      effectiveMajor = hasV6Symbol ? 6U : 5U;
    }

    if (effectiveMajor == 5) {
      if (!loadDlsymFunction(m_library, "rsmi_dev_gpu_clk_freq_get", m_gpuClockFreqGetV5)) {
        return failInit();
      }
    } else if (effectiveMajor == 6 || effectiveMajor == 7) {
      if (!loadDlsymFunction(m_library, "rsmi_dev_gpu_clk_freq_get", m_gpuClockFreqGetV6)) {
        return failInit();
      }
    } else {
      return failInit();
    }

    if (m_numMonitorDevices(&m_deviceCount) != kRsmiSuccess || m_deviceCount == 0) {
      return failInit();
    }

    for (std::uint32_t i = 0; i < m_deviceCount; ++i) {
      char name[kRsmiDeviceNameBufferSize]{};
      (void)m_nameGet(i, name, kRsmiDeviceNameBufferSize);

      std::uint64_t maxPower = 0;
      (void)m_powerCapGet(i, 0, &maxPower);

      std::int64_t tempMax = 0;
      (void)m_tempMetricGet(i, kRsmiTempTypeEdge, kRsmiTempMax, &tempMax);
    }

    m_state = State::Ready;
    return true;
  }

  [[nodiscard]] bool failInit() {
    close();
    m_state = State::Unavailable;
    return false;
  }

  void close() {
    if (m_rsmiInitialized && m_shutdown != nullptr) {
      (void)m_shutdown();
    }
    m_rsmiInitialized = false;
    m_deviceCount = 0;

    if (m_library != nullptr) {
      (void)dlclose(m_library);
      m_library = nullptr;
    }
  }

  State m_state = State::Uninitialized;
  void* m_library = nullptr;
  bool m_rsmiInitialized = false;
  std::uint32_t m_deviceCount = 0;
  RsmiInitFn m_init = nullptr;
  RsmiShutdownFn m_shutdown = nullptr;
  RsmiVersionGetFn m_versionGet = nullptr;
  RsmiNumMonitorDevicesFn m_numMonitorDevices = nullptr;
  RsmiDevNameGetFn m_nameGet = nullptr;
  RsmiDevPowerCapGetFn m_powerCapGet = nullptr;
  RsmiDevTempMetricGetFn m_tempMetricGet = nullptr;
  RsmiDevBusyPercentGetFn m_busyPercentGet = nullptr;
  RsmiDevMemoryBusyPercentGetFn m_memoryBusyPercentGet = nullptr;
  RsmiDevGpuClockFreqGetV5Fn m_gpuClockFreqGetV5 = nullptr;
  RsmiDevGpuClockFreqGetV6Fn m_gpuClockFreqGetV6 = nullptr;
  RsmiDevPowerAverageGetFn m_powerAverageGet = nullptr;
  RsmiDevMemoryTotalGetFn m_memoryTotalGet = nullptr;
  RsmiDevMemoryUsageGetFn m_memoryUsageGet = nullptr;
  RsmiDevPciThroughputGetFn m_pciThroughputGet = nullptr;
};

struct SystemMonitorService::NvidiaNvmlReader {
  ~NvidiaNvmlReader() { close(); }

  [[nodiscard]] std::optional<TempSensorReading> readGpuTempSensor() {
    if (!ensureReady() || m_devices.empty()) {
      return std::nullopt;
    }

    std::optional<double> bestTemp;
    unsigned int bestIndex = 0;
    for (const auto& device : m_devices) {
      unsigned int tempC = 0;
      if (m_getTemperature(device.handle, kNvmlTemperatureGpu, &tempC) != kNvmlSuccess || tempC == 0) {
        continue;
      }
      if (!bestTemp.has_value() || static_cast<double>(tempC) > *bestTemp) {
        bestTemp = static_cast<double>(tempC);
        bestIndex = device.index;
      }
    }

    if (!bestTemp.has_value()) {
      return std::nullopt;
    }

    const std::string source = m_devices.size() == 1 ? std::string{"nvml"} : std::format("nvml:device{}", bestIndex);
    return TempSensorReading{.tempC = *bestTemp, .score = 0, .source = source, .isNvidia = true};
  }

  [[nodiscard]] std::optional<double> readGpuUsagePercent() {
    if (!ensureReady() || m_devices.empty()) {
      return std::nullopt;
    }

    double totalUsage = 0.0;
    std::size_t sampledDevices = 0;
    for (const auto& device : m_devices) {
      NvmlUsage usage{};
      if (m_getUsageRates == nullptr || m_getUsageRates(device.handle, &usage) != kNvmlSuccess || usage.gpu > 100U) {
        continue;
      }
      totalUsage += static_cast<double>(usage.gpu);
      ++sampledDevices;
    }

    if (sampledDevices == 0) {
      return std::nullopt;
    }

    return totalUsage / static_cast<double>(sampledDevices);
  }

  [[nodiscard]] std::optional<GpuVramReading> readGpuVram() {
    if (!ensureReady() || m_devices.empty()) {
      return std::nullopt;
    }

    GpuVramReading total{
        .source = m_devices.size() == 1 ? std::string{"nvml"} : std::format("nvml ({} devices)", m_devices.size()),
        .isNvidia = true
    };
    for (const auto& device : m_devices) {
      NvmlMemory memory{};
      if (m_getMemoryInfo(device.handle, &memory) != kNvmlSuccess || memory.total == 0 || memory.used > memory.total) {
        continue;
      }
      total.usedBytes += static_cast<std::uint64_t>(memory.used);
      total.totalBytes += static_cast<std::uint64_t>(memory.total);
    }

    return hasUsableVram(total) ? std::optional<GpuVramReading>{total} : std::nullopt;
  }

private:
  struct DeviceRef {
    unsigned int index = 0;
    NvmlDevice handle = nullptr;
  };

  enum class State { Uninitialized, Unavailable, Ready };

  [[nodiscard]] bool ensureReady() {
    if (m_state == State::Ready) {
      return true;
    }
    if (m_state == State::Unavailable) {
      return false;
    }

    m_library = dlopen("libnvidia-ml.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (m_library == nullptr) {
      m_state = State::Unavailable;
      return false;
    }

    if (!loadDlsymFunction(m_library, "nvmlInit_v2", "nvmlInit", m_init)
        || !loadDlsymFunction(m_library, "nvmlShutdown", m_shutdown)
        || !loadDlsymFunction(m_library, "nvmlDeviceGetCount_v2", "nvmlDeviceGetCount", m_getCount)
        || !loadDlsymFunction(m_library, "nvmlDeviceGetHandleByIndex_v2", "nvmlDeviceGetHandleByIndex", m_getHandle)
        || !loadDlsymFunction(m_library, "nvmlDeviceGetTemperature", m_getTemperature)
        || !loadDlsymFunction(m_library, "nvmlDeviceGetUtilizationRates", m_getUsageRates)
        || !loadDlsymFunction(m_library, "nvmlDeviceGetMemoryInfo", m_getMemoryInfo)) {
      close();
      m_state = State::Unavailable;
      return false;
    }

    if (m_init() != kNvmlSuccess) {
      close();
      m_state = State::Unavailable;
      return false;
    }
    m_nvmlInitialized = true;

    unsigned int count = 0;
    if (m_getCount(&count) != kNvmlSuccess) {
      close();
      m_state = State::Unavailable;
      return false;
    }

    m_devices.reserve(count);
    for (unsigned int i = 0; i < count; ++i) {
      NvmlDevice device = nullptr;
      if (m_getHandle(i, &device) == kNvmlSuccess && device != nullptr) {
        m_devices.push_back({.index = i, .handle = device});
      }
    }

    m_state = State::Ready;
    return true;
  }

  void close() {
    m_devices.clear();

    if (m_nvmlInitialized && m_shutdown != nullptr) {
      (void)m_shutdown();
    }
    m_nvmlInitialized = false;

    if (m_library != nullptr) {
      (void)dlclose(m_library);
      m_library = nullptr;
    }
  }

  State m_state = State::Uninitialized;
  void* m_library = nullptr;
  bool m_nvmlInitialized = false;
  std::vector<DeviceRef> m_devices;
  NvmlInitFn m_init = nullptr;
  NvmlShutdownFn m_shutdown = nullptr;
  NvmlDeviceGetCountFn m_getCount = nullptr;
  NvmlDeviceGetHandleByIndexFn m_getHandle = nullptr;
  NvmlDeviceGetTemperatureFn m_getTemperature = nullptr;
  NvmlDeviceGetUsageRatesFn m_getUsageRates = nullptr;
  NvmlDeviceGetMemoryInfoFn m_getMemoryInfo = nullptr;
};

// Intel exposes no device-wide busy counter, so usage is summed from each DRM client's fdinfo and
// needs the previous scan kept between polls.
struct SystemMonitorService::IntelGpuReader {
  IntelGpuReader() {
    m_devices = noctalia::system::intel_gpu::findDevices();
    // A discrete card is the one that reports VRAM; order it ahead of an integrated GPU so the
    // stats describe the card the user cares about.
    std::ranges::stable_partition(m_devices, [](const noctalia::system::intel_gpu::Device& device) {
      return noctalia::system::intel_gpu::readVram(device).has_value();
    });
  }

  [[nodiscard]] bool ready() const { return !m_devices.empty(); }

  // The first scan only baselines the counters, so name the source before it can report a value.
  [[nodiscard]] std::string usageSource() const {
    return m_devices.empty() ? std::string{} : noctalia::system::intel_gpu::usageSource(m_devices.front());
  }

  [[nodiscard]] std::optional<noctalia::system::intel_gpu::UsageReading> readUsage() {
    for (const auto& device : m_devices) {
      if (const auto reading = m_samplers[device.pciSlot].sample(device); reading.has_value()) {
        return reading;
      }
    }
    return std::nullopt;
  }

  [[nodiscard]] std::optional<noctalia::system::intel_gpu::VramReading> readVram() const {
    for (const auto& device : m_devices) {
      if (const auto reading = noctalia::system::intel_gpu::readVram(device); reading.has_value()) {
        return reading;
      }
    }
    return std::nullopt;
  }

private:
  std::vector<noctalia::system::intel_gpu::Device> m_devices;
  std::unordered_map<std::string, noctalia::system::intel_gpu::UsageSampler> m_samplers;
};

SystemMonitorService::SystemMonitorService() {
  m_latest = makeInitialHistoryStats();
  m_history.fill(m_latest);
}

SystemMonitorService::~SystemMonitorService() { stop(); }

std::chrono::steady_clock::duration SystemMonitorService::historySampleInterval() const noexcept {
  return kHistoryInterval;
}

void SystemMonitorService::retainSampling() {
  {
    std::scoped_lock wakeLock{m_wakeMutex};
    ++m_samplingRefs;
    m_wakeGeneration.fetch_add(1, std::memory_order_relaxed); // it may be parked at the resting pace
  }
  m_wakeCv.notify_one();
  start();
}

void SystemMonitorService::releaseSampling() {
  {
    std::scoped_lock wakeLock{m_wakeMutex};
    if (--m_samplingRefs != 0) {
      return;
    }
    m_wakeGeneration.fetch_add(1, std::memory_order_relaxed);
  }
  m_wakeCv.notify_one();
}

void SystemMonitorService::retainResting() {
  {
    std::scoped_lock wakeLock{m_wakeMutex};
    ++m_restingRefs;
  }
  start();
}

void SystemMonitorService::releaseResting() {
  {
    std::scoped_lock wakeLock{m_wakeMutex};
    if (--m_restingRefs != 0) {
      return;
    }
    m_wakeGeneration.fetch_add(1, std::memory_order_relaxed);
  }
  m_wakeCv.notify_one();
}

void SystemMonitorService::setOnBattery(bool onBattery) {
  std::scoped_lock wakeLock{m_wakeMutex};
  m_onBattery = onBattery; // from the next reading on
}

void SystemMonitorService::touchSampling() {
  {
    std::scoped_lock wakeLock{m_wakeMutex};
    m_samplingLeaseEnd = std::chrono::steady_clock::now() + kSamplingLease;
    m_wakeGeneration.fetch_add(1, std::memory_order_relaxed);
  }
  m_wakeCv.notify_one();
  start();
}

void SystemMonitorService::setDriversAwake(bool awake) {
  {
    std::scoped_lock wakeLock{m_wakeMutex};
    m_driversAwake = awake;
    m_wakeGeneration.fetch_add(1, std::memory_order_relaxed);
  }
  m_wakeCv.notify_one();
}

SystemStats SystemMonitorService::latest() const {
  std::scoped_lock lock{m_statsMutex};
  return m_latest;
}

std::vector<SystemStats> SystemMonitorService::history(int windowSize) const {
  std::scoped_lock lock{m_statsMutex};
  return historyWindowFromRing(m_history, m_historyHead, windowSize);
}

double SystemMonitorService::netRxBytesPerSec(std::string_view interfaceName) const {
  std::scoped_lock lock{m_statsMutex};
  return netRxFromStats(m_latest, interfaceName);
}

double SystemMonitorService::netTxBytesPerSec(std::string_view interfaceName) const {
  std::scoped_lock lock{m_statsMutex};
  return netTxFromStats(m_latest, interfaceName);
}

void SystemMonitorService::retainCpuTemp() { m_cpuTempRefs.fetch_add(1, std::memory_order_relaxed); }

void SystemMonitorService::releaseCpuTemp() { m_cpuTempRefs.fetch_sub(1, std::memory_order_relaxed); }

void SystemMonitorService::retainCpuCores() {
  if (m_cpuCoreRefs.fetch_add(1, std::memory_order_relaxed) != 0) {
    return;
  }
  // First reference: interrupt the sampler, which may be parked on a long deadline (disk is 10s)
  // or, with every metric disabled, indefinitely. Bumping the generation under the wake mutex is
  // what makes the wait's predicate observe this; notifying alone would only be re-evaluated
  // against an unchanged predicate and sleep straight through to the old deadline.
  {
    std::scoped_lock wakeLock{m_wakeMutex};
    m_wakeGeneration.fetch_add(1, std::memory_order_relaxed);
  }
  m_wakeCv.notify_all();
}

void SystemMonitorService::releaseCpuCores() {
  // The samples are deliberately left in place. Recreating a widget releases the old reference
  // before the new one retains, so the count dips to zero for a few ms on every bar reload;
  // clearing here would blank the data and force each consumer to redraw from nothing. The
  // sampler reseeds on the next retain, so nothing is averaged across the pause.
  m_cpuCoreRefs.fetch_sub(1, std::memory_order_relaxed);
}

void SystemMonitorService::retainGpuTemp() { m_gpuTempRefs.fetch_add(1, std::memory_order_relaxed); }

void SystemMonitorService::releaseGpuTemp() { m_gpuTempRefs.fetch_sub(1, std::memory_order_relaxed); }

void SystemMonitorService::retainGpuUsage() { m_gpuUsageRefs.fetch_add(1, std::memory_order_relaxed); }

void SystemMonitorService::releaseGpuUsage() { m_gpuUsageRefs.fetch_sub(1, std::memory_order_relaxed); }

void SystemMonitorService::retainGpuVram() { m_gpuVramRefs.fetch_add(1, std::memory_order_relaxed); }

void SystemMonitorService::releaseGpuVram() { m_gpuVramRefs.fetch_sub(1, std::memory_order_relaxed); }

namespace {
  struct DiskStatvfsData {
    float percent = 0.0F;
    std::uint64_t totalBytes = 0;
    std::uint64_t freeBytes = 0;
    std::uint64_t availBytes = 0;
    bool valid = false;
  };

  [[nodiscard]] DiskStatvfsData readDiskStatvfs(const std::string& path) {
    struct statvfs sv{};
    if (::statvfs(path.c_str(), &sv) != 0 || sv.f_blocks == 0) {
      return {};
    }
    const auto total = static_cast<double>(sv.f_blocks);
    const auto freeBlks = static_cast<double>(sv.f_bfree);
    const double used = total - freeBlks;
    const auto frSize = static_cast<std::uint64_t>(sv.f_frsize);
    return DiskStatvfsData{
        .percent = static_cast<float>(100.0 * used / total),
        .totalBytes = static_cast<std::uint64_t>(sv.f_blocks) * frSize,
        .freeBytes = static_cast<std::uint64_t>(sv.f_bfree) * frSize,
        .availBytes = static_cast<std::uint64_t>(sv.f_bavail) * frSize,
        .valid = true,
    };
  }
} // namespace

void SystemMonitorService::retainDiskPath(const std::string& path) {
  const auto initial = readDiskStatvfs(path);
  std::scoped_lock lock{m_statsMutex};
  auto& disk = m_diskHistories[path];
  if (disk.refs == 0) {
    disk.latestPercent = initial.percent;
    disk.latestTotalBytes = initial.totalBytes;
    disk.latestFreeBytes = initial.freeBytes;
    disk.latestAvailBytes = initial.availBytes;
    disk.history.fill(initial.percent);
  }
  ++disk.refs;
}

void SystemMonitorService::releaseDiskPath(const std::string& path) {
  std::scoped_lock lock{m_statsMutex};
  const auto it = m_diskHistories.find(path);
  if (it == m_diskHistories.end()) {
    return;
  }
  --it->second.refs;
  if (it->second.refs <= 0) {
    m_diskHistories.erase(it);
  }
}

std::optional<DiskStats> SystemMonitorService::diskStats(const std::string& path) const {
  std::scoped_lock lock{m_statsMutex};
  const auto it = m_diskHistories.find(path);
  if (it == m_diskHistories.end() || it->second.latestTotalBytes == 0) {
    return std::nullopt;
  }
  return DiskStats{
      .usagePercent = it->second.latestPercent,
      .totalBytes = it->second.latestTotalBytes,
      .freeBytes = it->second.latestFreeBytes,
      .availableBytes = it->second.latestAvailBytes,
  };
}

float SystemMonitorService::diskUsagePercent(const std::string& path) const {
  std::scoped_lock lock{m_statsMutex};
  const auto it = m_diskHistories.find(path);
  return it != m_diskHistories.end() ? it->second.latestPercent : 0.0F;
}

std::uint64_t SystemMonitorService::diskTotalBytes(const std::string& path) const {
  std::scoped_lock lock{m_statsMutex};
  const auto it = m_diskHistories.find(path);
  return it != m_diskHistories.end() ? it->second.latestTotalBytes : 0;
}

std::uint64_t SystemMonitorService::diskFreeBytes(const std::string& path) const {
  std::scoped_lock lock{m_statsMutex};
  const auto it = m_diskHistories.find(path);
  return it != m_diskHistories.end() ? it->second.latestFreeBytes : 0;
}

std::uint64_t SystemMonitorService::diskAvailBytes(const std::string& path) const {
  std::scoped_lock lock{m_statsMutex};
  const auto it = m_diskHistories.find(path);
  return it != m_diskHistories.end() ? it->second.latestAvailBytes : 0;
}

std::vector<float> SystemMonitorService::diskHistory(const std::string& path, int windowSize) const {
  std::scoped_lock lock{m_statsMutex};
  const auto it = m_diskHistories.find(path);
  if (it == m_diskHistories.end() || windowSize <= 0) {
    return {};
  }
  return historyWindowFromRing(it->second.history, m_historyHead, windowSize);
}

void SystemMonitorService::start() {
  if (m_running.load()) {
    return;
  }
  if (m_thread.joinable()) {
    m_thread.join();
  }

  logDetectedSources();
  m_running = true;
  m_prevNetBytes.clear();
  try {
    m_thread = std::thread([this] { samplingLoop(); });
  } catch (const std::system_error&) {
    m_running = false;
    throw;
  }
}

void SystemMonitorService::stop() {
  {
    std::scoped_lock wakeLock{m_wakeMutex};
    m_running = false;
  }
  m_wakeCv.notify_all();
  if (m_thread.joinable()) {
    m_thread.join();
  }
  releaseGpuReaders();
}

void SystemMonitorService::logDetectedSources() {
  const auto cpu = noctalia::system::cpu_stat::readTotals();
  const auto mem = readMemoryKb();
  const auto net = readNetBytes();
  const auto load = readLoadAvg();

  kLog.info(
      "detected stats sources: cpu={} memory={} network={} load={} disk=statvfs",
      cpu.has_value() ? "/proc/stat" : "unavailable", mem.has_value() ? "/proc/meminfo" : "unavailable",
      net.has_value() ? std::format("/proc/net/dev ({} active)", net->size()) : std::string{"unavailable"},
      load.has_value() ? "/proc/loadavg" : "unavailable"
  );

  const auto cpuTemp = readCpuTempSensor();
  if (cpuTemp.reading.has_value()) {
    kLog.info("detected CPU temperature source: {} ({:.0F}C)", cpuTemp.reading->source, cpuTemp.reading->tempC);
  } else if (!cpuTemp.error.empty()) {
    kLog.warn("detected CPU temperature source: unavailable; {}", cpuTemp.error);
  } else {
    kLog.info("detected CPU temperature source: unavailable");
  }
  // GPU sources are reported from the sampling thread on the first probe: detecting them here would
  // wake a discrete GPU at startup even when nothing displays a GPU stat.
}

void SystemMonitorService::samplingLoop() {
  andromeda::crash::installThreadStack();
  nameThisThread("dsk-sysmon");
  using Clock = std::chrono::steady_clock;

  namespace cpu_stat = noctalia::system::cpu_stat;

  auto prevCpu = cpu_stat::readTotals();
  std::optional<std::vector<cpu_stat::Totals>> prevCpuCores;
  bool cpuCoresWasEnabled = false;
  auto nextCpu = Clock::now();
  auto nextCpuCores = Clock::now();
  auto nextGpu = Clock::now();
  auto nextMemory = Clock::now();
  auto nextNetwork = Clock::now();
  auto nextDisk = Clock::now();
  auto nextHistory = Clock::now();
  auto lastNetwork = Clock::now();
  bool wasResting = false;
  bool firstCpu = true;

  // Report on natural sampler turns, never schedule a wake for diagnostics.
  const char* profileFlag = std::getenv("ANDROMEDA_IDLE_PROFILE");
  if (profileFlag == nullptr) {
    profileFlag = std::getenv("NOCTALIA_IDLE_PROFILE");
  }
  const bool profileEnabled = profileFlag != nullptr && profileFlag[0] != '\0'
      && std::string_view(profileFlag) != "0" && std::string_view(profileFlag) != "false";
  struct IdleProfile {
    std::uint64_t turns = 0, restingTurns = 0, timed = 0, nudged = 0, updates = 0;
    std::uint64_t cpu = 0, cores = 0, gpu = 0, memory = 0, network = 0, disk = 0, history = 0;
    int fullRefs = 0, restingRefs = 0, coreRefs = 0;
  } profile;
  auto profileStart = Clock::now();

  while (m_running.load()) {
    const std::uint64_t wakeGeneration = m_wakeGeneration.load();
    bool resting = false;
    std::chrono::seconds pace{0};
    {
      std::scoped_lock wakeLock{m_wakeMutex};
      resting = m_samplingRefs == 0 && Clock::now() >= m_samplingLeaseEnd;
      pace = restingInterval(m_onBattery);
      if (profileEnabled) {
        ++profile.turns;
        profile.restingTurns += resting ? 1U : 0U;
        profile.fullRefs = m_samplingRefs;
        profile.restingRefs = m_restingRefs;
        profile.coreRefs = m_cpuCoreRefs.load(std::memory_order_relaxed);
      }
    }
    // At rest every interval is a whole number of paces, so the readings share their wake-ups.
    const auto every = [resting, pace](std::chrono::seconds interval) {
      return resting ? pace * ((interval + pace - std::chrono::seconds(1)) / pace) : interval;
    };
    if (wasResting && !resting) {
      const auto due = Clock::now();
      for (auto* next : {&nextCpu, &nextGpu, &nextMemory, &nextNetwork, &nextDisk, &nextHistory}) {
        *next = std::min(*next, due);
      }
    }
    wasResting = resting;
    // Per-core is opt-in via retainCpuCores() and runs on a 1 s cadence, apart from the 2 s aggregate:
    // its consumers want per-second resolution.
    const bool cpuCoresEnabled = m_cpuCoreRefs.load(std::memory_order_relaxed) > 0;
    // Resuming after a pause: the previous sample predates the gap, so a delta against it would
    // cover the whole pause rather than one second. Drop it and seed afresh.
    if (cpuCoresEnabled && !cpuCoresWasEnabled) {
      prevCpuCores.reset();
    }
    cpuCoresWasEnabled = cpuCoresEnabled;

    const bool driversAwake = m_driversAwake.load();
    const bool pollGpuTemp = driversAwake && m_gpuTempRefs.load(std::memory_order_relaxed) > 0;
    const bool pollGpuUsage = driversAwake && m_gpuUsageRefs.load(std::memory_order_relaxed) > 0;
    const bool pollGpuVram = driversAwake && m_gpuVramRefs.load(std::memory_order_relaxed) > 0;
    const bool gpuRetained = pollGpuTemp || pollGpuUsage || pollGpuVram;

    if (!gpuRetained) {
      // An initialized NVML or ROCm SMI session is a live handle on the GPU, which on hybrid
      // graphics can hold a discrete card awake on its own. Drop the readers once nothing displays
      // a GPU stat; the next consumer re-creates them.
      releaseGpuReaders();
    }

    const auto now = Clock::now();
    bool statsTouched = false;

    if (now >= nextCpu) {
      if (profileEnabled) {
        ++profile.cpu;
      }
      const auto currentCpu = cpu_stat::readTotals();
      if (prevCpu.has_value() && currentCpu.has_value()) {
        if (const auto usage = cpu_stat::usageBetween(*prevCpu, *currentCpu); usage.has_value()) {
          const auto split = cpu_stat::splitBetween(*prevCpu, *currentCpu).value_or(cpu_stat::Split{});
          std::scoped_lock lock{m_statsMutex};
          m_latest.cpuUsagePercent = *usage;
          m_latest.cpuUsageAvailable = true;
          m_latest.cpuUserPercent = split.user;
          m_latest.cpuSystemPercent = split.system;
        }
      }
      if (currentCpu.has_value()) {
        prevCpu = currentCpu;
      }

      if (const auto la = readLoadAvg(); la.has_value()) {
        std::scoped_lock lock{m_statsMutex};
        m_latest.loadAvg1 = (*la)[0];
        m_latest.loadAvg5 = (*la)[1];
        m_latest.loadAvg15 = (*la)[2];
      }

      if (m_cpuTempRefs.load(std::memory_order_relaxed) > 0) {
        std::optional<double> cpuTemp = readCpuTempCelsius();
        std::scoped_lock lock{m_statsMutex};
        if (cpuTemp.has_value()) {
          m_latest.cpuTempC = cpuTemp;
          m_latest.cpuTempAvailable = true;
        } else if (!m_latest.cpuTempC.has_value()) {
          m_latest.cpuTempC = 40.0;
          m_latest.cpuTempAvailable = false;
        }
      }

      // The first one only starts the count, and the second comes between the others: at rest it then joins their round.
      nextCpu = firstCpu ? now + std::chrono::seconds(1)
          : resting && nextMemory > now + std::chrono::seconds(1) ? nextMemory
                                                                  : now + every(kCpuInterval);
      firstCpu = false;
      const auto freq = noctalia::system::cpu_freq::readFreqs();
      {
        std::scoped_lock lock{m_statsMutex};
        m_latest.cpuFreqAvailable = freq.curMhz.has_value();
        m_latest.cpuFreqMhz = freq.curMhz.value_or(0.0);
        m_latest.cpuMaxFreqMhz = freq.curMhz.has_value() ? freq.maxMhz : std::nullopt;
      }
      statsTouched = true;
    }

    if (cpuCoresEnabled && now >= nextCpuCores) {
      if (profileEnabled) {
        ++profile.cores;
      }
      auto currentCores = cpu_stat::readCoreTotals();
      if (currentCores.has_value()) {
        // A core count change (hotplug / offlining) makes the previous sample unusable: reseed
        // and emit nothing this tick rather than indexing across mismatched vectors.
        if (prevCpuCores.has_value() && prevCpuCores->size() == currentCores->size()) {
          std::vector<double> usage;
          usage.reserve(currentCores->size());
          for (std::size_t i = 0; i < currentCores->size(); ++i) {
            const auto core = cpu_stat::usageBetween((*prevCpuCores)[i], (*currentCores)[i]);
            if (!core.has_value()) {
              // A stalled or reset counter makes the whole vector suspect, so keep the previous
              // values for this tick rather than publishing a core as 0%, which reads as idle.
              usage.clear();
              break;
            }
            usage.push_back(*core);
          }
          if (!usage.empty()) {
            std::scoped_lock lock{m_statsMutex};
            m_latest.cpuCoreUsagePercent = std::move(usage);
          }
        }
        prevCpuCores = std::move(currentCores);
      }
      nextCpuCores = now + kCpuCoreInterval;
      // Deliberately does not set statsTouched. sampledAt drives the sysmon widgets' graph
      // scheduling and scroll animation, which are scaled to the history interval; bumping it on
      // this off-cadence tick would restart their scroll mid-sweep once a second.
    }

    if (now >= nextMemory) {
      if (profileEnabled) {
        ++profile.memory;
      }
      if (const auto memKb = readMemoryKb(); memKb.has_value()) {
        std::scoped_lock lock{m_statsMutex};
        m_latest.ramTotalMb = memKb->totalKb / 1024;
        m_latest.ramUsedMb = memKb->usedKb / 1024;
        m_latest.cachedMb = memKb->cachedKb / 1024;
        if (memKb->totalKb > 0) {
          m_latest.ramUsagePercent = 100.0 * static_cast<double>(memKb->usedKb) / static_cast<double>(memKb->totalKb);
        }
      }
      const auto zramBytes = readZramUsedBytes();
      {
        std::scoped_lock lock{m_statsMutex};
        m_latest.zramAvailable = zramBytes.has_value();
        m_latest.zramUsedMb = zramBytes.value_or(0) / (1024 * 1024);
      }
      nextMemory = now + every(kMemoryInterval);
      statsTouched = true;
    }

    if (now >= nextNetwork) {
      if (profileEnabled) {
        ++profile.network;
      }
      if (const auto currentNetBytes = readNetBytes(); currentNetBytes.has_value()) {
        const double scale = 1.0 / std::max(0.1, std::chrono::duration<double>(now - lastNetwork).count());
        lastNetwork = now;
        double totalRx = 0.0;
        double totalTx = 0.0;
        double virtualRx = 0.0;
        double virtualTx = 0.0;
        bool hasPhysical = false;
        std::unordered_map<std::string, SystemStats::NetThroughput> byInterface;
        for (const auto& [iface, cur] : *currentNetBytes) {
          const auto it = m_prevNetBytes.find(iface);
          double ifaceRx = 0.0;
          double ifaceTx = 0.0;
          if (it != m_prevNetBytes.end()) {
            if (cur.rx >= it->second.rx) {
              ifaceRx = static_cast<double>(cur.rx - it->second.rx) * scale;
            }
            if (cur.tx >= it->second.tx) {
              ifaceTx = static_cast<double>(cur.tx - it->second.tx) * scale;
            }
          }
          if (isPhysicalInterface(iface)) {
            hasPhysical = true;
            totalRx += ifaceRx;
            totalTx += ifaceTx;
          } else if (iface != "lo") {
            virtualRx += ifaceRx;
            virtualTx += ifaceTx;
          }
          byInterface.emplace(iface, SystemStats::NetThroughput{.rxBytesPerSec = ifaceRx, .txBytesPerSec = ifaceTx});
        }
        if (!hasPhysical) {
          totalRx = virtualRx;
          totalTx = virtualTx;
        }
        m_prevNetBytes = *currentNetBytes;
        std::scoped_lock lock{m_statsMutex};
        m_latest.netRxBytesPerSec = totalRx;
        m_latest.netTxBytesPerSec = totalTx;
        m_latest.netThroughputByInterface = std::move(byInterface);
      }
      nextNetwork = now + every(kNetworkInterval);
      statsTouched = true;
    }

    if (now >= nextGpu) {
      if (profileEnabled) {
        ++profile.gpu;
      }
      if (gpuRetained) {
        const NvidiaDisplayDeviceState nvidiaDisplayState = detectNvidiaPciDisplayDeviceState();
        // The first probe doubles as source detection: it reports what each retained stat resolved to.
        const bool logSources = !m_gpuSourcesLogged;
        m_gpuSourcesLogged = true;

        if (pollGpuTemp) {
          const auto gpuTemp = readGpuTempData(nvidiaDisplayState);
          if (logSources) {
            if (gpuTemp.tempC.has_value()) {
              kLog.info(
                  "detected GPU temperature source: {} ({:.0F}C); {}", gpuTemp.source, *gpuTemp.tempC, gpuTemp.detail
              );
            } else {
              kLog.info("detected GPU temperature source: unavailable; {}", gpuTemp.detail);
            }
          }
          std::scoped_lock lock{m_statsMutex};
          if (gpuTemp.tempC.has_value()) {
            m_latest.gpuTempC = gpuTemp.tempC;
          }
        }
        if (pollGpuUsage) {
          const auto gpuUsage = readGpuUsageData(nvidiaDisplayState);
          if (logSources) {
            if (gpuUsage.percent.has_value()) {
              kLog.info("detected GPU usage source: {} ({:.0F}%)", gpuUsage.source, *gpuUsage.percent);
            } else if (!gpuUsage.source.empty()) {
              // Counter-delta sources have nothing to report until their second sample.
              kLog.info("detected GPU usage source: {} (awaiting first sample)", gpuUsage.source);
            } else {
              kLog.info("detected GPU usage source: unavailable");
            }
          }
          std::scoped_lock lock{m_statsMutex};
          if (gpuUsage.percent.has_value()) {
            m_latest.gpuUsagePercent = gpuUsage.percent;
          }
        }
        if (pollGpuVram) {
          const auto gpuVram = readGpuVramData(nvidiaDisplayState);
          if (logSources) {
            if (gpuVram.has_value()) {
              kLog.info(
                  "detected GPU VRAM source: {} ({} / {})", gpuVram->source,
                  FormatUnits::formatBinaryBytesAsGib(gpuVram->usedBytes),
                  FormatUnits::formatBinaryBytesAsGib(gpuVram->totalBytes)
              );
            } else {
              kLog.info("detected GPU VRAM source: unavailable");
            }
          }
          if (gpuVram.has_value()) {
            std::scoped_lock lock{m_statsMutex};
            m_latest.gpuVramUsedBytes = gpuVram->usedBytes;
            m_latest.gpuVramTotalBytes = gpuVram->totalBytes;
          }
        }
      }
      nextGpu = now + every(kGpuInterval);
      statsTouched = true;
    }

    if (now >= nextDisk) {
      if (profileEnabled) {
        ++profile.disk;
      }
      if (const auto memKb = readMemoryKb(); memKb.has_value()) {
        std::scoped_lock lock{m_statsMutex};
        m_latest.swapTotalMb = memKb->swapTotalKb / 1024;
        m_latest.swapUsedMb = memKb->swapUsedKb / 1024;
      }
      std::vector<std::string> diskPaths;
      {
        std::scoped_lock lock{m_statsMutex};
        diskPaths.reserve(m_diskHistories.size());
        for (const auto& [path, disk] : m_diskHistories) {
          if (disk.refs > 0) {
            diskPaths.push_back(path);
          }
        }
      }
      for (const auto& path : diskPaths) {
        const auto data = readDiskStatvfs(path);
        std::scoped_lock lock{m_statsMutex};
        const auto it = m_diskHistories.find(path);
        if (it != m_diskHistories.end() && it->second.refs > 0) {
          it->second.latestPercent = data.percent;
          it->second.latestTotalBytes = data.totalBytes;
          it->second.latestFreeBytes = data.freeBytes;
          it->second.latestAvailBytes = data.availBytes;
        }
      }
      nextDisk = now + every(kDiskInterval);
    }

    if (statsTouched) {
      if (profileEnabled) {
        ++profile.updates;
      }
      std::scoped_lock lock{m_statsMutex};
      m_latest.sampledAt = now;
      m_latest.sampledAtWall = std::chrono::system_clock::now();
    }

    if (now >= nextHistory) {
      if (profileEnabled) {
        ++profile.history;
      }
      std::scoped_lock lock{m_statsMutex};
      const auto writeIndex = static_cast<std::size_t>(m_historyHead);
      m_history[writeIndex] = m_latest;
      // Per-core usage is live-only: the graphs plot the aggregate, and history() consumers would
      // otherwise see a series populated only while someone holds a per-core reference. clear()
      // keeps the slot's capacity, so the ring does not churn allocations.
      m_history[writeIndex].cpuCoreUsagePercent.clear();
      for (auto& [path, disk] : m_diskHistories) {
        if (disk.refs <= 0) {
          continue;
        }
        (void)path;
        disk.history[writeIndex] = disk.latestPercent;
      }
      m_historyHead = (m_historyHead + 1) % kHistorySize;
      nextHistory = now + every(kHistoryInterval);
    }

    if (profileEnabled && now - profileStart >= std::chrono::seconds(10)) {
      kLog.info(
          "idle profile sysmon {:.1f}s: turns={} resting={} waits(timeout/nudge)={}/{} updates={} "
          "due(cpu/cores/gpu/mem/net/disk/history)={}/{}/{}/{}/{}/{}/{} refs(full/rest/cores)={}/{}/{}",
          std::chrono::duration<double>(now - profileStart).count(), profile.turns, profile.restingTurns,
          profile.timed, profile.nudged, profile.updates, profile.cpu, profile.cores, profile.gpu,
          profile.memory, profile.network, profile.disk, profile.history,
          profile.fullRefs, profile.restingRefs, profile.coreRefs
      );
      profile = {};
      profileStart = now;
    }

    auto nextWake = std::min({nextCpu, nextGpu, nextMemory, nextNetwork, nextDisk, nextHistory});
    if (cpuCoresEnabled) {
      nextWake = std::min(nextWake, nextCpuCores);
    }

    std::unique_lock wakeLock{m_wakeMutex};
    // A release can land during a sample or while parked on a long metric deadline.
    const auto wanted = [this]() { return m_samplingRefs > 0 || m_restingRefs > 0 || Clock::now() < m_samplingLeaseEnd; };
    if (wanted()) {
      if (m_samplingRefs == 0 && Clock::now() < m_samplingLeaseEnd) {
        nextWake = std::min(nextWake, m_samplingLeaseEnd);
      }
      const bool interrupted = m_wakeCv.wait_until(wakeLock, nextWake, [this, wakeGeneration]() {
        return !m_running.load() || m_wakeGeneration.load() != wakeGeneration;
      });
      if (profileEnabled) {
        ++(interrupted ? profile.nudged : profile.timed);
      }
    }
    if (!wanted()) {
      wakeLock.unlock();
      // Closing a driver session can block, and start() joins this thread on the main thread once m_running clears.
      releaseGpuReaders();
      wakeLock.lock();
      if (!wanted()) {
        m_running = false;
        return;
      }
    }
  }
}

void SystemMonitorService::releaseGpuReaders() {
  m_nvidiaNvmlReader.reset();
  m_amdRsmiReader.reset();
  m_intelGpuReader.reset();
}

std::optional<std::uint64_t> SystemMonitorService::availableMemoryKb() {
  const auto memory = readMemoryKb();
  return memory ? std::optional(memory->totalKb - memory->usedKb) : std::nullopt;
}

std::optional<SystemMonitorService::MemData> SystemMonitorService::readMemoryKb() {
  std::ifstream file{"/proc/meminfo"};
  if (!file.is_open()) {
    return std::nullopt;
  }

  std::string key;
  std::uint64_t value_kb = 0;
  std::string unit;

  std::uint64_t totalKb = 0;
  std::uint64_t availableKb = 0;
  std::uint64_t cachedKb = 0;
  std::uint64_t swapTotalKb = 0;
  std::uint64_t swapFreeKb = 0;

  while (file >> key >> value_kb >> unit) {
    if (key == "MemTotal:") {
      totalKb = value_kb;
    } else if (key == "MemAvailable:") {
      availableKb = value_kb;
    } else if (key == "Active(file):" || key == "Inactive(file):") {
      cachedKb += value_kb; // file pages the kernel can drop; Cached: also counts tmpfs and shared memory
    } else if (key == "SwapTotal:") {
      swapTotalKb = value_kb;
    } else if (key == "SwapFree:") {
      swapFreeKb = value_kb;
    }

    // SwapFree appears last, after that there's nothing we need
    if (key == "SwapFree:") {
      break;
    }
  }

  if (totalKb == 0 || availableKb == 0 || availableKb > totalKb) {
    return std::nullopt;
  }

  std::uint64_t zfsArcKb = readZfsEvictableArcKb();
  availableKb = std::min(availableKb + zfsArcKb, totalKb);

  MemData data;
  data.totalKb = totalKb;
  data.usedKb = totalKb - availableKb;
  data.cachedKb = cachedKb;
  data.swapTotalKb = swapTotalKb;
  data.swapUsedKb = swapTotalKb > swapFreeKb ? swapTotalKb - swapFreeKb : 0;
  return data;
}

std::optional<std::uint64_t> parseMmStatMemUsedTotal(std::string_view mmStat) {
  constexpr int kMemUsedTotalField = 2; // orig_data_size compr_data_size mem_used_total ...
  std::size_t pos = 0;
  for (int field = 0;; ++field) {
    while (pos < mmStat.size() && std::isspace(static_cast<unsigned char>(mmStat[pos])) != 0) {
      ++pos;
    }
    std::size_t end = pos;
    while (end < mmStat.size() && std::isspace(static_cast<unsigned char>(mmStat[end])) == 0) {
      ++end;
    }
    if (end == pos) {
      return std::nullopt;
    }
    if (field == kMemUsedTotalField) {
      std::uint64_t value = 0;
      const auto [ptr, ec] = std::from_chars(mmStat.data() + pos, mmStat.data() + end, value);
      if (ec != std::errc{} || ptr != mmStat.data() + end) {
        return std::nullopt;
      }
      return value;
    }
    pos = end;
  }
}

std::optional<std::uint64_t> SystemMonitorService::readZramUsedBytes() {
  namespace fs = std::filesystem;
  std::error_code ec;
  std::optional<std::uint64_t> total;
  for (const auto& entry : fs::directory_iterator{"/sys/block", ec}) {
    if (!entry.path().filename().string().starts_with("zram")) {
      continue;
    }
    const auto mmStat = FileUtils::readSmallTextFile(entry.path() / "mm_stat");
    if (const auto used = mmStat.has_value() ? parseMmStatMemUsedTotal(*mmStat) : std::nullopt; used.has_value()) {
      total = total.value_or(0) + *used;
    }
  }
  return total;
}

std::optional<double> SystemMonitorService::readCpuTempCelsius() {
  const auto reading = readCpuTempSensor();
  return reading.reading.has_value() ? std::optional<double>{reading.reading->tempC} : std::nullopt;
}

SystemMonitorService::NvidiaDisplayDeviceState SystemMonitorService::detectNvidiaPciDisplayDeviceState() {
  namespace fs = std::filesystem;

  const fs::path pciRoot{"/sys/bus/pci/devices"};
  std::error_code ec;
  if (!fs::is_directory(pciRoot, ec)) {
    return NvidiaDisplayDeviceState::None;
  }

  bool foundInactiveNvidiaDisplay = false;
  for (fs::directory_iterator it{pciRoot, ec}, end; !ec && it != end; it.increment(ec)) {
    const fs::directory_entry& entry = *it;
    std::error_code entryError;
    if (!entry.is_directory(entryError)) {
      continue;
    }

    const std::string vendor = StringUtils::toLower(FileUtils::readSmallTextFile(entry.path() / "vendor").value_or(""));
    if (vendor != "0x10de") {
      continue;
    }

    const std::string deviceClass =
        StringUtils::toLower(FileUtils::readSmallTextFile(entry.path() / "class").value_or(""));
    if (!deviceClass.starts_with("0x03")) {
      continue;
    }

    const auto runtimeStatus = FileUtils::readSmallTextFile(entry.path() / "power" / "runtime_status");
    if (runtimeStatus.has_value() && isInactiveRuntimeStatus(*runtimeStatus)) {
      foundInactiveNvidiaDisplay = true;
      continue;
    }
    return NvidiaDisplayDeviceState::Active;
  }

  return foundInactiveNvidiaDisplay ? NvidiaDisplayDeviceState::InactiveOnly : NvidiaDisplayDeviceState::None;
}

SystemMonitorService::NvidiaNvmlReader& SystemMonitorService::ensureNvmlReader() {
  if (m_nvidiaNvmlReader == nullptr) {
    m_nvidiaNvmlReader = std::make_unique<NvidiaNvmlReader>();
  }
  return *m_nvidiaNvmlReader;
}

SystemMonitorService::AmdRsmiReader& SystemMonitorService::ensureAmdRsmiReader() {
  if (m_amdRsmiReader == nullptr) {
    m_amdRsmiReader = std::make_unique<AmdRsmiReader>();
  }
  return *m_amdRsmiReader;
}

SystemMonitorService::IntelGpuReader& SystemMonitorService::ensureIntelGpuReader() {
  if (m_intelGpuReader == nullptr) {
    m_intelGpuReader = std::make_unique<IntelGpuReader>();
  }
  return *m_intelGpuReader;
}

SystemMonitorService::GpuTempData SystemMonitorService::readGpuTempData(NvidiaDisplayDeviceState nvidiaDisplayState) {
  switch (nvidiaDisplayState) {
  case NvidiaDisplayDeviceState::Active: {
    const auto nvml = ensureNvmlReader().readGpuTempSensor();
    return GpuTempData{
        .tempC = nvml.has_value() ? std::optional<double>{nvml->tempC} : std::nullopt,
        .source = nvml.has_value() ? nvml->source : std::string{},
        .detail = nvml.has_value() ? "NVML-only mode active" : "NVML-only mode active; NVML unavailable"
    };
  }
  case NvidiaDisplayDeviceState::InactiveOnly: {
    AmdRsmiReader& amdRsmiReader = ensureAmdRsmiReader();
    if (const auto amdRsmi = amdRsmiReader.readTempSensor(); amdRsmi.has_value()) {
      return GpuTempData{
          .tempC = amdRsmi->tempC, .source = amdRsmi->source, .detail = "NVML skipped; using ROCm SMI edge temperature"
      };
    }
    if (amdRsmiReader.ready()) {
      return GpuTempData{
          .tempC = std::nullopt, .source = {}, .detail = "NVML skipped; ROCm SMI temperature unavailable"
      };
    }
    if (const auto amdSysfs = readAmdGpuSysfsTempSensor(); amdSysfs.has_value()) {
      return GpuTempData{
          .tempC = amdSysfs->tempC, .source = amdSysfs->source, .detail = "NVML skipped; using amdgpu sysfs temp1_input"
      };
    }
    const GpuHwmonProbe hwmon = readGpuHwmonTempSensor();
    return GpuTempData{
        .tempC = hwmon.reading.has_value() ? std::optional<double>{hwmon.reading->tempC} : std::nullopt,
        .source = hwmon.reading.has_value() ? hwmon.reading->source : std::string{},
        .detail = "NVML skipped; NVIDIA display device is runtime-suspended"
    };
  }
  case NvidiaDisplayDeviceState::None:
    break;
  }

  AmdRsmiReader& amdRsmiReader = ensureAmdRsmiReader();
  if (const auto amdRsmi = amdRsmiReader.readTempSensor(); amdRsmi.has_value()) {
    return GpuTempData{.tempC = amdRsmi->tempC, .source = amdRsmi->source, .detail = "using ROCm SMI edge temperature"};
  }
  if (amdRsmiReader.ready()) {
    return GpuTempData{.tempC = std::nullopt, .source = {}, .detail = "ROCm SMI temperature unavailable"};
  }

  if (const auto amdSysfs = readAmdGpuSysfsTempSensor(); amdSysfs.has_value()) {
    return GpuTempData{
        .tempC = amdSysfs->tempC, .source = amdSysfs->source, .detail = "using amdgpu sysfs temp1_input"
    };
  }

  const GpuHwmonProbe hwmon = readGpuHwmonTempSensor();
  if (hwmon.foundNvidia) {
    return GpuTempData{
        .tempC = hwmon.reading.has_value() ? std::optional<double>{hwmon.reading->tempC} : std::nullopt,
        .source = hwmon.reading.has_value() ? hwmon.reading->source : std::string{},
        .detail = "NVIDIA hwmon present; NVML fallback not needed"
    };
  }

  std::optional<TempSensorReading> best = hwmon.reading;
  if (!hwmon.foundNvidia) {
    const auto nvml = ensureNvmlReader().readGpuTempSensor();
    if (nvml.has_value() && (!best.has_value() || nvml->tempC > best->tempC)) {
      best = nvml;
    }
    return GpuTempData{
        .tempC = best.has_value() ? std::optional<double>{best->tempC} : std::nullopt,
        .source = best.has_value() ? best->source : std::string{},
        .detail = nvml.has_value() ? "NVML fallback available" : "NVML fallback unavailable"
    };
  }

  return GpuTempData{};
}

SystemMonitorService::GpuUsageData SystemMonitorService::readGpuUsageData(NvidiaDisplayDeviceState nvidiaDisplayState) {
  switch (nvidiaDisplayState) {
  case NvidiaDisplayDeviceState::Active:
    if (const auto gpuUsage = ensureNvmlReader().readGpuUsagePercent(); gpuUsage.has_value()) {
      return GpuUsageData{.percent = gpuUsage, .source = "nvml"};
    }
    return GpuUsageData{};
  case NvidiaDisplayDeviceState::InactiveOnly: {
    AmdRsmiReader& amdRsmiReader = ensureAmdRsmiReader();
    if (const auto rsmi = amdRsmiReader.readUsage(); rsmi.has_value()) {
      return GpuUsageData{.percent = rsmi->percent, .source = rsmi->source};
    }
    if (amdRsmiReader.ready()) {
      return GpuUsageData{};
    }
    if (const auto sysfs = readAmdGpuSysfsUsage(); sysfs.has_value()) {
      return GpuUsageData{.percent = sysfs->percent, .source = sysfs->source};
    }
    // An Optimus laptop with the discrete GPU asleep renders on the Intel integrated GPU.
    return readIntelGpuUsageData();
  }
  case NvidiaDisplayDeviceState::None:
    break;
  }

  {
    AmdRsmiReader& amdRsmiReader = ensureAmdRsmiReader();
    if (const auto rsmi = amdRsmiReader.readUsage(); rsmi.has_value()) {
      return GpuUsageData{.percent = rsmi->percent, .source = rsmi->source};
    }
    if (amdRsmiReader.ready()) {
      return GpuUsageData{};
    }
  }

  if (const auto sysfs = readAmdGpuSysfsUsage(); sysfs.has_value()) {
    return GpuUsageData{.percent = sysfs->percent, .source = sysfs->source};
  }

  if (const auto gpuUsage = ensureNvmlReader().readGpuUsagePercent(); gpuUsage.has_value()) {
    return GpuUsageData{.percent = gpuUsage, .source = "nvml"};
  }

  return readIntelGpuUsageData();
}

SystemMonitorService::GpuUsageData SystemMonitorService::readIntelGpuUsageData() {
  IntelGpuReader& reader = ensureIntelGpuReader();
  if (!reader.ready()) {
    return GpuUsageData{};
  }
  if (const auto usage = reader.readUsage(); usage.has_value()) {
    return GpuUsageData{.percent = usage->percent, .source = usage->source};
  }
  return GpuUsageData{.percent = std::nullopt, .source = reader.usageSource()};
}

std::optional<SystemMonitorService::GpuVramData> SystemMonitorService::readIntelGpuVram() {
  IntelGpuReader& reader = ensureIntelGpuReader();
  if (!reader.ready()) {
    return std::nullopt;
  }
  const auto vram = reader.readVram();
  if (!vram.has_value()) {
    return std::nullopt;
  }
  return GpuVramData{.usedBytes = vram->usedBytes, .totalBytes = vram->totalBytes, .source = vram->source};
}

std::optional<SystemMonitorService::GpuVramData>
SystemMonitorService::readGpuVramData(NvidiaDisplayDeviceState nvidiaDisplayState) {
  switch (nvidiaDisplayState) {
  case NvidiaDisplayDeviceState::Active: {
    const auto nvml = ensureNvmlReader().readGpuVram();
    if (!nvml.has_value() || !hasUsableVram(*nvml)) {
      return std::nullopt;
    }
    return GpuVramData{.usedBytes = nvml->usedBytes, .totalBytes = nvml->totalBytes, .source = nvml->source};
  }
  case NvidiaDisplayDeviceState::InactiveOnly: {
    std::optional<GpuVramReading> combined = readAmdGpuVram();
    if (!combined.has_value()) {
      if (const auto intel = readIntelGpuVram(); intel.has_value()) {
        combined = GpuVramReading{
            .usedBytes = intel->usedBytes, .totalBytes = intel->totalBytes, .source = intel->source, .isNvidia = false
        };
      }
    }
    if (!combined.has_value() || !hasUsableVram(*combined)) {
      return std::nullopt;
    }
    return GpuVramData{
        .usedBytes = combined->usedBytes, .totalBytes = combined->totalBytes, .source = combined->source
    };
  }
  case NvidiaDisplayDeviceState::None:
    break;
  }

  std::optional<GpuVramReading> combined = readAmdGpuVram();

  const auto nvml = ensureNvmlReader().readGpuVram();
  if (nvml.has_value()) {
    if (combined.has_value()) {
      mergeGpuVram(*combined, *nvml);
    } else {
      combined = nvml;
    }
  }

  if (const auto intel = readIntelGpuVram(); intel.has_value()) {
    const GpuVramReading reading{
        .usedBytes = intel->usedBytes, .totalBytes = intel->totalBytes, .source = intel->source, .isNvidia = false
    };
    if (combined.has_value()) {
      mergeGpuVram(*combined, reading);
    } else {
      combined = reading;
    }
  }

  if (!combined.has_value() || !hasUsableVram(*combined)) {
    return std::nullopt;
  }
  return GpuVramData{.usedBytes = combined->usedBytes, .totalBytes = combined->totalBytes, .source = combined->source};
}

std::optional<double> SystemMonitorService::readGpuTempCelsius() {
  return readGpuTempData(detectNvidiaPciDisplayDeviceState()).tempC;
}

std::optional<double> SystemMonitorService::readGpuUsagePercent() {
  return readGpuUsageData(detectNvidiaPciDisplayDeviceState()).percent;
}

std::optional<SystemMonitorService::GpuVramData> SystemMonitorService::readGpuVram() {
  return readGpuVramData(detectNvidiaPciDisplayDeviceState());
}

std::optional<std::unordered_map<std::string, SystemMonitorService::NetIfaceBytes>>
SystemMonitorService::readNetBytes() {
  std::ifstream file{"/proc/net/dev"};
  if (!file.is_open()) {
    return std::nullopt;
  }

  std::unordered_map<std::string, NetIfaceBytes> result;
  std::string line;
  // Skip 2 header lines
  std::getline(file, line);
  std::getline(file, line);

  while (std::getline(file, line)) {
    const auto colonPos = line.find(':');
    if (colonPos == std::string::npos) {
      continue;
    }

    std::string iface = line.substr(0, colonPos);
    while (!iface.empty() && iface.front() == ' ') {
      iface.erase(iface.begin());
    }

    std::istringstream iss{line.substr(colonPos + 1)};
    std::uint64_t rxBytes = 0;
    std::uint64_t val = 0;
    iss >> rxBytes;
    // Skip 7 fields (rx_packets, errs, drop, fifo, frame, compressed, multicast)
    for (int i = 0; i < 7 && iss; ++i) {
      iss >> val;
    }
    std::uint64_t txBytes = 0;
    iss >> txBytes;

    if (rxBytes == 0 && txBytes == 0) {
      continue;
    }

    result[iface] = {rxBytes, txBytes};
  }

  return result;
}

std::optional<std::array<double, 3>> SystemMonitorService::readLoadAvg() {
  std::ifstream file{"/proc/loadavg"};
  if (!file.is_open()) {
    return std::nullopt;
  }

  std::array<double, 3> la{};
  file >> la[0] >> la[1] >> la[2];
  if (file.fail()) {
    return std::nullopt;
  }
  return la;
}
