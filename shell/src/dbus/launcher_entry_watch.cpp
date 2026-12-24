#include "dbus/launcher_entry_watch.h"

#include "core/deferred_call.h"
#include "core/log.h"
#include "dbus/session_bus.h"

#include <memory>
#include <utility>

namespace {
  constexpr Logger kLog("launcher-entry");
  constexpr auto kRule = "type='signal',interface='com.canonical.Unity.LauncherEntry',member='Update'";
} // namespace

LauncherEntryWatch::LauncherEntryWatch(SessionBus& bus, std::function<void()> changed)
    : m_bus(bus), m_changed(std::move(changed)),
      m_match(bus.connection().addMatch(
          kRule, [this](sdbus::Message message) { onUpdate(message); }, sdbus::return_slot
      )) {}

void LauncherEntryWatch::onUpdate(sdbus::Message& message) {
  std::string uri;
  std::map<std::string, sdbus::Variant> properties;
  LauncherEntries::Update update;
  const char* sender = message.getSender();
  try {
    message >> uri >> properties;
    if (const auto it = properties.find("progress"); it != properties.end()) {
      update.progress = it->second.get<double>();
    }
    if (const auto it = properties.find("progress-visible"); it != properties.end()) {
      update.visible = it->second.get<bool>();
    }
  } catch (const sdbus::Error& e) {
    kLog.debug("LauncherEntry.Update: {}", e.getMessage());
    return;
  }
  if (sender == nullptr || !m_entries.apply(sender, uri, update)) {
    return;
  }
  if (!m_senders.contains(sender)) {
    m_senders.emplace(
        sender,
        // Reports the owner at start too: a sender can be gone before the watch is there.
        NameOwnerWatch::name(
            m_bus.connection(), sender,
            [this, name = std::string(sender)](const std::string&, const std::string&, const std::string& newOwner) {
              const auto it = m_senders.find(name);
              if (!newOwner.empty() || it == m_senders.end()) {
                return;
              }
              const bool shown = m_entries.drop(name);
              // Not from inside the watch's own callback.
              DeferredCall::callLater([gone = std::make_shared<NameOwnerWatch>(std::move(it->second))] {});
              m_senders.erase(it);
              if (shown) {
                m_changed();
              }
            }
        )
    );
  }
  m_changed();
}
