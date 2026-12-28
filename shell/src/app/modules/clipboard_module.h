#pragma once

#include "app/service_host.h"
#include "clipboard/clipboard_service.h"

#include <functional>

class ShellWaylandConnection;

namespace security {
  class StorageKeyProvider;
}

// The clipboard: the live selection transport and, while the setting is on, its history. The service exists from
// construction; start connects it to the compositor.
class ClipboardModule final : public ServiceModule {
public:
  struct Hooks {
    // The settings reached the service; `history` says whether it keeps one.
    std::function<void(bool history)> synced;
  };

  ClipboardModule(security::StorageKeyProvider& storageKeys, ShellWaylandConnection& wayland, Hooks hooks);

  [[nodiscard]] std::string_view name() const override { return "clipboard"; }
  [[nodiscard]] bool reads(const ConfigChangeSet& change) const override;
  void start(const Config& config) override;
  void reload(const Config& config) override;

  [[nodiscard]] ClipboardService& service() noexcept { return m_service; }

private:
  ShellWaylandConnection& m_wayland;
  Hooks m_hooks;
  ClipboardService m_service;
};
