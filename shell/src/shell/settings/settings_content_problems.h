#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

class Flex;

namespace settings {

  struct CrashRecord {
    std::string exe;
    int pid = 0;
    std::int64_t timeUs = 0; // CLOCK_REALTIME
  };

  // Core dumps from journal JSON lines (`journalctl -o json`, systemd-coredump entries), newest first, at most 20.
  // Only processes the desktop started count: its session services and app units. A dump from a terminal or a
  // `systemd-run` scope (a test or a manual run) is not a desktop problem.
  [[nodiscard]] std::vector<CrashRecord> parseCrashRecords(std::string_view jsonLines);

  class SettingsControlFactory;
  struct SettingEntry;

  struct SettingsProblemsContext {
    float scale = 1.0F;
    // Null while they load.
    const std::vector<CrashRecord>* records = nullptr;
    // False when journalctl is missing or failed.
    bool available = false;
    // The part's rows, those that show now.
    std::vector<const SettingEntry*> rows;
    SettingsControlFactory* factory = nullptr;
  };

  // The apps that stopped by themselves, and where the reports are.
  void addSettingsProblems(Flex& content, const SettingsProblemsContext& ctx);

} // namespace settings
