#include "system/battery_impact.h"

#include "dbus/systemd/systemd_unit_name.h"
#include "app_catalog/app_identity.h"
#include "app_catalog/desktop_entry.h"

#include <algorithm>

RowIdentity identityFor(const ActivityRow& row) {
  if (!row.appId.empty()) {
    if (auto entry = app_identity::findDesktopEntry(row.appId, windowDesktopEntries()); entry.has_value()) {
      return {.name = entry->name.empty() ? row.appId : entry->name, .icon = entry->icon};
    }
    // Launchers name the unit after the entry's icon when it differs from the file name (zen-browser -> zen.desktop).
    const auto& entries = desktopEntries();
    if (std::ranges::count(entries, row.appId, &DesktopEntry::icon) == 1) {
      const auto it = std::ranges::find(entries, row.appId, &DesktopEntry::icon);
      return {.name = it->name.empty() ? row.appId : it->name, .icon = it->icon};
    }
    return {.name = row.appId, .icon = row.appId};
  }
  std::string name = row.key;
  if (const auto dot = name.rfind('.'); dot != std::string::npos) {
    name.resize(dot);
  }
  return {.name = std::move(name), .icon = {}};
}

std::vector<BatteryImpact> rankBatteryImpact(
    std::span<const ActivityRow> rows, const ActivityDetails* details, const std::function<bool(const ActivityRow&)>& keep
) {
  std::vector<std::pair<double, const ActivityRow*>> ranked;
  double total = 0.0;
  for (const auto& row : rows) {
    if (keep && !keep(row)) {
      continue;
    }
    const double weight =
        static_cast<double>(row.cpuUsageUsec) / 1e6 + (details != nullptr ? details->gpuPercent(row.key) * 2.0 : 0.0);
    total += weight;
    ranked.emplace_back(weight, &row);
  }
  std::ranges::sort(ranked, std::greater{}, &std::pair<double, const ActivityRow*>::first);
  std::vector<BatteryImpact> out;
  for (const auto& [weight, row] : ranked) {
    const double share = total > 0.0 ? weight / total * 100.0 : 0.0;
    if (share < 0.5) {
      break;
    }
    out.push_back({.row = row, .sharePercent = share});
  }
  return out;
}

std::vector<BatteryImpact> rankAppEnergy(
    const std::map<std::string, double>& perUnit, std::span<const ActivityRow> rows, std::vector<ActivityRow>& past,
    bool wattHours
) {
  std::map<std::string, double> byApp;
  double total = 0.0;
  for (const auto& [unit, seconds] : perUnit) {
    const std::string appId = appIdFromUnit(unit);
    byApp[appId.empty() ? unit : appId] += seconds;
    total += seconds;
  }
  past.clear();
  past.reserve(byApp.size());
  std::vector<BatteryImpact> out;
  for (const auto& [key, seconds] : byApp) {
    const double share = total > 0.0 ? seconds / total * 100.0 : 0.0;
    if (share < 0.5) {
      continue;
    }
    const auto live = std::ranges::find_if(rows, [&key](const ActivityRow& r) { return r.key == key || r.appId == key; });
    const double wh = wattHours ? seconds : -1.0;
    if (live != rows.end()) {
      out.push_back({.row = &*live, .sharePercent = share, .wattHours = wh});
      continue;
    }
    const bool isUnit = key.ends_with(".scope") || key.ends_with(".service");
    past.push_back(ActivityRow{.key = key, .appId = isUnit ? std::string() : key, .units = {}});
    out.push_back({.row = &past.back(), .sharePercent = share, .wattHours = wh});
  }
  std::ranges::sort(out, std::greater{}, &BatteryImpact::sharePercent);
  return out;
}
