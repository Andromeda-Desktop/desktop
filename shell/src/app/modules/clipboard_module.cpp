#include "app/modules/clipboard_module.h"

#include "compositors/shell_wayland_connection.h"
#include "clipboard/clipboard_settings.h"
#include "config/config_types.h"
#include "ui/controls/input.h"

#include <cstddef>
#include <tuple>
#include <utility>

ClipboardModule::ClipboardModule(
    security::StorageKeyProvider& storageKeys, ShellWaylandConnection& wayland, Hooks hooks
)
    : m_wayland(wayland), m_hooks(std::move(hooks)), m_service(storageKeys) {}

bool ClipboardModule::reads(const ConfigChangeSet& change) const {
  return change.changed([](const Config& config) {
    return std::tie(clipboardSettings(config).enabled, clipboardSettings(config).historyMaxEntries);
  });
}

void ClipboardModule::start(const Config& config) { reload(config); }

void ClipboardModule::reload(const Config& config) {
  const bool history = clipboardSettings(config).enabled;

  // The live clipboard transport (read current selection + set selection)
  // stays active regardless of config so basic copy/paste keeps working in
  // every text field. The toggle only controls history retention/persistence
  // and the history UI.
  m_wayland.setClipboardService(&m_service);
  Input::setTextClipboard(&m_service);
  m_service.setPrimarySelectionSource(&m_wayland);
  m_service.setHistoryRetentionEnabled(history);
  // Taking the selection over when its owner exits belongs to that same live
  // transport, so it follows its own setting rather than history retention.
  m_service.setKeepFromClosedApps(true);
  m_service.setMaxHistoryEntries(static_cast<std::size_t>(clipboardSettings(config).historyMaxEntries));
  m_hooks.synced(history);
}
