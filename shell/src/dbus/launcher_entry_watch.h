#pragma once

#include "dbus/name_owner_watch.h"
#include "shell/live_activity/launcher_entries.h"

#include <functional>
#include <map>
#include <sdbus-c++/sdbus-c++.h>
#include <string>

class SessionBus;

// Listens for the progress apps report for their icon in a dock or taskbar. The signal is a broadcast: nothing is asked
// of an app, and one that never sends it costs nothing.
class LauncherEntryWatch {
public:
  LauncherEntryWatch(SessionBus& bus, std::function<void()> changed);
  LauncherEntryWatch(const LauncherEntryWatch&) = delete;
  LauncherEntryWatch& operator=(const LauncherEntryWatch&) = delete;

  [[nodiscard]] std::map<std::string, float> progress() const { return m_entries.progress(); }

private:
  void onUpdate(sdbus::Message& message);

  SessionBus& m_bus;
  std::function<void()> m_changed;
  LauncherEntries m_entries;
  std::map<std::string, NameOwnerWatch> m_senders;
  sdbus::Slot m_match;
};
