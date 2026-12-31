#pragma once

#include "app_catalog/desktop_entry.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

class CompositorPlatform;
struct DockSettings;
class NotificationManager;
struct ToplevelInfo;
struct wl_output;

namespace shell::dock {

  enum class Stack { None, Held };
  struct DockItemModel {
    DesktopEntry entry;
    std::string idLower;
    std::string startupWmClassLower;
    // Compositor app id + WM class used to find windows (matches taskbar policy).
    std::string windowLookupIdLower;
    std::string windowLookupWmClassLower;
    bool running = false;
    bool active = false;
    std::size_t instanceCount = 0;
    std::size_t minimizedCount = 0;
    bool allMinimized = false;
    std::size_t unreadCount = 0;
    Stack stack = Stack::None;
    std::size_t held = 0;
  };

  struct DockSnapshot {
    wl_output* output = nullptr;
    wl_output* filterOutput = nullptr;
    std::string activeAppIdLower;
    std::vector<DockItemModel> items;
    std::size_t pinnedCount = 0;
    std::uint64_t sourceSerial = 0;

    [[nodiscard]] bool hasSeparator() const { return pinnedCount > 0 && pinnedCount < items.size(); }
  };

  struct DockModelDependencies {
    CompositorPlatform& platform;
    const DockSettings& config;
    wl_output* output = nullptr;
    const std::string& globalActiveIdLower;
    const std::vector<DesktopEntry>& pinnedEntries;
    std::uint64_t sourceSerial = 0;
    const NotificationManager* notifications = nullptr;
  };

  [[nodiscard]] wl_output* dockFilterOutput(const DockSettings& cfg, wl_output* instanceOutput);
  [[nodiscard]] std::string currentActiveEntryIdLower(const CompositorPlatform& platform);
  [[nodiscard]] bool refreshPinnedAppsIfNeeded(
      const DockSettings& cfg, std::vector<std::string>& lastPinnedConfig, std::vector<DesktopEntry>& pinnedEntries,
      std::uint64_t& modelSerial, std::uint64_t& entriesVersion
  );
  // Notifications of an app that the user has neither seen nor closed.
  [[nodiscard]] std::size_t
  unreadCount(const NotificationManager& notifications, std::string_view idLower, std::string_view wmClassLower);
  [[nodiscard]] DockSnapshot buildDockSnapshot(DockModelDependencies deps);
  void appendShelf(DockSnapshot&, bool enabled, std::size_t heldCount);
  [[nodiscard]] bool sameDockItemSet(const DockSnapshot& a, const DockSnapshot& b);
  // True requires rebuilding the row. Preserve a captured app's area across Shelf-only updates.
  [[nodiscard]] bool applyDockSnapshot(DockSnapshot& current, DockSnapshot next, bool& shelfDirty, bool appPressed);
  // Keeps unpinned running items in their previous order and appends new ones; pinned items stay in config order.
  void keepRunningItemOrder(const DockSnapshot& previous, DockSnapshot& next);
  [[nodiscard]] std::vector<ToplevelInfo>
  windowsForDockItem(CompositorPlatform& platform, const DockItemModel& item, wl_output* outputFilter);
  [[nodiscard]] std::vector<ToplevelInfo> windowsForDockItem(
      CompositorPlatform& platform, std::string_view idLower, std::string_view wmClassLower, wl_output* outputFilter
  );

} // namespace shell::dock
