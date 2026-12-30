#pragma once

#include "core/timer_manager.h"
#include "protocols/async_file_writer.h"
#include "ui/palette.h"

#include <memory>
#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

class CompositorPlatform;

struct ScreenTimeAppUsage {
  std::string appKey;
  std::string displayName;
  std::chrono::seconds total{0};
  ColorSpec chartColor = clearColorSpec();
};

struct ScreenTimeChartSeries {
  std::string appKey;
  std::string displayName;
  std::vector<std::chrono::seconds> buckets;
  std::chrono::seconds total{0};
  ColorSpec chartColor = clearColorSpec();
};

struct ScreenTimeSnapshot {
  int rangeDays = 1;
  bool hourlyBuckets = true;
  std::chrono::seconds total{0};
  std::vector<std::chrono::seconds> buckets;
  std::vector<std::string> bucketLabels;
  // Populated for multi-day charts (one ISO day key per bucket). Empty when hourly.
  std::vector<std::string> bucketDayKeys;
  std::vector<ScreenTimeChartSeries> chartSeries;
  std::vector<ScreenTimeAppUsage> apps;
};

class ScreenTimeService {
public:
  void initialize(CompositorPlatform* platform);
  void shutdown();

  void onFocusChange();
  void setChangeCallback(std::function<void()> callback);
  void setEnabled(bool enabled);
  // Time counts only while no reason holds: Idle is the compositor's session idle (60 s without input or inhibit).
  enum PauseReason : std::uint8_t { Locked = 1U << 0U, Suspended = 1U << 1U, Idle = 1U << 2U };
  void setPaused(PauseReason reason, bool paused);
  [[nodiscard]] bool enabled() const noexcept { return m_enabled; }

  [[nodiscard]] ScreenTimeSnapshot snapshot(int rangeDays = 1);
  // Hourly + apps view for a single stored day (`YYYY-MM-DD`). Empty if unknown.
  [[nodiscard]] ScreenTimeSnapshot snapshotForDay(const std::string& dayKey);
  [[nodiscard]] static std::string dayDisplayName(const std::string& dayKey);

  void clearAll();

private:
  struct DayRecord {
    std::unordered_map<std::string, std::chrono::seconds> apps;
    std::unordered_map<std::string, std::array<std::chrono::seconds, 24>> appHourly;
    std::array<std::chrono::seconds, 24> hourly{};
  };
  void pauseTracking();
  void resumeTracking();
  void scheduleNextTick();
  void tick();
  void flushActiveSession(std::chrono::steady_clock::time_point now);
  void ensureCurrentDayLocked(std::chrono::system_clock::time_point now);
  void load();
  // In place by default (lock, suspend, reset, exit); the minute tick writes on the SharedWorker.
  void save(bool async = false);
  void pruneOldDaysLocked();
  [[nodiscard]] const DayRecord* dayRecordForKey(const std::string& dayKey) const;
  [[nodiscard]] std::vector<std::string> dayKeysForRange(int rangeDays) const;
  [[nodiscard]] std::string appKeyForActive() const;
  [[nodiscard]] ScreenTimeSnapshot buildHourlySnapshot(const DayRecord& day) const;
  [[nodiscard]] static std::string localDayKey(std::chrono::system_clock::time_point tp);
  [[nodiscard]] static std::string shortDayLabel(const std::string& dayKey);
  [[nodiscard]] static int localHour(std::chrono::system_clock::time_point tp);
  [[nodiscard]] static DayRecord materializeDayForCharts(const DayRecord& source);
  [[nodiscard]] static std::chrono::seconds sumApps(const DayRecord& day);
  [[nodiscard]] static std::chrono::seconds sumHourly(const DayRecord& day);
  [[nodiscard]] static std::chrono::seconds appSecondsForKey(const DayRecord& day, const std::string& appKey);
  static void distributeSecondsAcrossHourly(
      std::chrono::seconds amount, const DayRecord& profile, std::vector<std::chrono::seconds>& buckets
  );

  CompositorPlatform* m_platform = nullptr;
  std::function<void()> m_changeCallback;
  Timer m_tickTimer;
  std::string m_storagePath;
  andromeda::StateFile m_file;
  std::string m_currentDayKey;
  DayRecord m_currentDay;
  std::unordered_map<std::string, DayRecord> m_days;
  std::string m_activeAppKey;
  std::chrono::steady_clock::time_point m_activeSince;
  bool m_dirty = false;
  std::uint64_t m_saveVersion = 0;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  bool m_enabled = false;
  std::uint8_t m_pauseReasons = 0;
};
