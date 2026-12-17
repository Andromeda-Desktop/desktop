#include "shell/dock/dock_model.h"

#include "compositors/compositor_platform.h"
#include "config/config_types.h"
#include "core/log.h"
#include "notification/notification_manager.h"
#include "shell/dock/pinned_apps.h"
#include "system/app_identity.h"
#include "util/string_utils.h"
#include "compositors/wayland_toplevels.h"

#include <algorithm>
#include <span>
#include <string_view>
#include <unordered_map>

namespace {

  constexpr Logger kLog("dock");

  [[nodiscard]] std::string
  taskbarStyleWmClassLower(std::string_view startupWmClass, std::string_view fallbackIdLower) {
    if (!startupWmClass.empty()) {
      return StringUtils::toLower(startupWmClass);
    }
    return std::string(fallbackIdLower);
  }

} // namespace

#include "shell/shelf/shelf_store.h"

namespace shell::dock {

  wl_output* dockFilterOutput(const DockConfig& cfg, wl_output* instanceOutput) {
    if (!cfg.activeMonitorOnly) {
      return nullptr;
    }
    return instanceOutput;
  }

  std::string currentActiveEntryIdLower(const CompositorPlatform& platform) {
    if (const auto active = platform.activeToplevel(); active.has_value()) {
      return StringUtils::toLower(app_identity::resolveRunningDesktopEntry(active->appId, desktopEntries()).id);
    }
    return {};
  }

  bool refreshPinnedAppsIfNeeded(
      const DockConfig& cfg, std::vector<std::string>& lastPinnedConfig, std::vector<DesktopEntry>& pinnedEntries,
      std::uint64_t& modelSerial, std::uint64_t& entriesVersion
  ) {
    if (desktopEntriesVersion() == entriesVersion && cfg.pinned == lastPinnedConfig) {
      return false;
    }

    lastPinnedConfig = cfg.pinned;
    entriesVersion = desktopEntriesVersion();
    pinnedEntries = pinned_apps::resolveEntries(cfg.pinned);

    ++modelSerial;
    kLog.debug("pinned app list: {} entries", pinnedEntries.size());
    return true;
  }

  namespace {

    bool
    alreadyListsResolvedEntry(const std::vector<DesktopEntry>& entries, const app_identity::ResolvedRunningApp& run) {
      const std::string resolvedIdLower = StringUtils::toLower(run.entry.id);
      return std::ranges::any_of(entries, [&](const auto& entry) {
        return StringUtils::toLower(entry.id) == resolvedIdLower;
      });
    }

    // Unread: not yet seen in the notification history, and not closed by the user or the app.
    std::size_t unreadCountFor(const NotificationManager& notifications, const DockItemModel& item) {
      return static_cast<std::size_t>(std::ranges::count_if(notifications.history(), [&](const auto& entry) {
        if (entry.seen || !entry.notification.desktopEntry.has_value()
            || notifications.badgeHidden(*entry.notification.desktopEntry)) {
          return false;
        }
        if (entry.closeReason == CloseReason::Dismissed || entry.closeReason == CloseReason::ClosedByCall) {
          return false;
        }
        std::string id = StringUtils::toLower(*entry.notification.desktopEntry);
        if (id.ends_with(".desktop")) {
          id.resize(id.size() - 8);
        }
        return id == item.idLower || (!item.startupWmClassLower.empty() && id == item.startupWmClassLower);
      }));
    }

  } // namespace

  std::vector<ToplevelInfo>
  windowsForDockItem(CompositorPlatform& platform, const DockItemModel& item, wl_output* outputFilter) {
    return windowsForDockItem(platform, item.windowLookupIdLower, item.windowLookupWmClassLower, outputFilter);
  }

  std::vector<ToplevelInfo> windowsForDockItem(
      CompositorPlatform& platform, std::string_view idLower, std::string_view wmClassLower, wl_output* outputFilter
  ) {
    return platform.enrichedWindowsForApp(std::string(idLower), std::string(wmClassLower), outputFilter);
  }

  DockSnapshot buildDockSnapshot(DockModelDependencies deps) {
    DockSnapshot snapshot;
    snapshot.output = deps.output;
    snapshot.filterOutput = dockFilterOutput(deps.config, deps.output);
    snapshot.sourceSerial = deps.sourceSerial;

    wl_output* const activeOutput = deps.platform.activeToplevelOutput();
    snapshot.activeAppIdLower =
        (deps.config.activeMonitorOnly && activeOutput != deps.output) ? std::string{} : deps.globalActiveIdLower;

    const auto runningIds =
        deps.config.showRunning ? deps.platform.runningAppIds(snapshot.filterOutput) : std::vector<std::string>{};
    const auto resolvedRunning = app_identity::resolveRunningApps(runningIds, desktopEntries(), deps.pinnedEntries);

    std::unordered_map<std::string, std::string> compositorIdByEntryId;
    compositorIdByEntryId.reserve(resolvedRunning.size());
    for (const auto& run : resolvedRunning) {
      compositorIdByEntryId.emplace(StringUtils::toLower(run.entry.id), run.runningLower);
    }

    std::vector<DesktopEntry> itemEntries = deps.pinnedEntries;
    if (deps.config.showRunning) {
      for (const auto& run : resolvedRunning) {
        if (!alreadyListsResolvedEntry(itemEntries, run)) {
          itemEntries.push_back(run.entry);
        }
      }
    }

    snapshot.pinnedCount = deps.pinnedEntries.size();
    snapshot.items.reserve(itemEntries.size());
    for (const auto& entry : itemEntries) {
      DockItemModel dockItem;
      dockItem.entry = entry;
      dockItem.idLower = StringUtils::toLower(entry.id);
      dockItem.startupWmClassLower = StringUtils::toLower(entry.startupWmClass);

      if (const auto it = compositorIdByEntryId.find(dockItem.idLower); it != compositorIdByEntryId.end()) {
        dockItem.running = true;
        dockItem.windowLookupIdLower = it->second;
        dockItem.windowLookupWmClassLower = taskbarStyleWmClassLower(entry.startupWmClass, it->second);
      } else {
        dockItem.running = false;
        dockItem.windowLookupIdLower = dockItem.idLower;
        dockItem.windowLookupWmClassLower = taskbarStyleWmClassLower(entry.startupWmClass, dockItem.idLower);
      }

      dockItem.active = !snapshot.activeAppIdLower.empty() && snapshot.activeAppIdLower == dockItem.idLower;
      const auto windows = windowsForDockItem(deps.platform, dockItem, snapshot.filterOutput);
      dockItem.running = dockItem.running || !windows.empty();
      dockItem.instanceCount = windows.size();
      for (const auto& window : windows) {
        if (window.minimizeState.has_value() && window.minimizeState->minimized) {
          ++dockItem.minimizedCount;
        }
      }
      dockItem.allMinimized = !windows.empty() && dockItem.minimizedCount == windows.size();
      if (dockItem.allMinimized) {
        dockItem.active = false;
      }
      if (deps.notifications != nullptr) {
        dockItem.unreadCount = unreadCountFor(*deps.notifications, dockItem);
      }
      snapshot.items.push_back(std::move(dockItem));
    }

    return snapshot;
  }

  // Not applications: no pin, launch, window lookup or notification semantics.
  void appendStacks(DockSnapshot& snapshot, const shelf::Store& store) {
    if (!store.enabled()) return;
    auto& downloads = snapshot.items.emplace_back();
    downloads.stack = Stack::Downloads;
    downloads.idLower = downloads.entry.id = "shelf:/downloads";
    downloads.entry.name = "Downloads";
    downloads.entry.icon = "folder-download";
    const auto count = store.files().entries().size();
    if (!count && !store.canReceive()) return;
    auto& held = snapshot.items.emplace_back();
    held.stack = Stack::Held;
    held.idLower = held.entry.id = "shelf:/held";
    held.entry.name = "Shelf";
    held.held = count;
  }

  namespace {
    bool sameDockIdentity(const DockItemModel& a, const DockItemModel& b) {
      return a.stack == b.stack && a.entry.id == b.entry.id && a.idLower == b.idLower
          && a.startupWmClassLower == b.startupWmClassLower;
    }
  } // namespace

  bool sameDockItemSet(const DockSnapshot& a, const DockSnapshot& b) {
    return std::ranges::equal(a.items, b.items, sameDockIdentity);
  }

  bool applyDockSnapshot(DockSnapshot& current, DockSnapshot next, bool& shelfDirty, bool appPressed) {
    const bool sameSource = current.sourceSerial == next.sourceSerial && current.output == next.output
        && current.filterOutput == next.filterOutput && current.pinnedCount == next.pinnedCount;
    if (sameSource && shelfDirty && appPressed) {
      // Stacks form a suffix. Keep its old geometry while an app owns the press, but never mask a
      // changed app, a reorder or a disabled Shelf. The existing release/cancel path schedules a fresh sync.
      const auto isStack = [](const DockItemModel& item) { return item.stack != Stack::None; };
      const auto oldStack = std::ranges::find_if(current.items, isStack);
      const auto newStack = std::ranges::find_if(next.items, isStack);
      if (std::equal(current.items.begin(), oldStack, next.items.begin(), newStack, sameDockIdentity)) {
        return false;
      }
    }
    const bool rebuild = !sameSource || shelfDirty || !sameDockItemSet(current, next);
    shelfDirty = false;
    current = std::move(next);
    return rebuild;
  }

  void keepRunningItemOrder(const DockSnapshot& previous, DockSnapshot& next) {
    std::unordered_map<std::string_view, std::size_t> previousPositions;
    previousPositions.reserve(previous.items.size());
    for (std::size_t i = 0; i < previous.items.size(); ++i) {
      previousPositions.emplace(previous.items[i].idLower, i);
    }
    const auto position = [&](const DockItemModel& item) {
      const auto it = previousPositions.find(item.idLower);
      return it != previousPositions.end() ? it->second : previous.items.size();
    };
    auto runningItems = std::span(next.items).subspan(std::min(next.pinnedCount, next.items.size()));
    std::ranges::stable_sort(runningItems, [&](const auto& a, const auto& b) { return position(a) < position(b); });
  }

} // namespace shell::dock
