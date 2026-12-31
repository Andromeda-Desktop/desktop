#include "share/link_share.h"

#include "core/blocking_pool.h"
#include "core/log.h"
#include "core/process/process.h"
#include "dbus/session_bus.h"
#include "i18n/i18n.h"

#include <fcntl.h>
#include <map>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace {

  constexpr Logger kLog("files");
  const sdbus::ServiceName kBusName{"org.andromeda.Link1"};
  const sdbus::ObjectPath kObjectPath{"/org/andromeda/Link1"};
  constexpr auto kInterface = "org.andromeda.Link1";

  // The files of one send, open; each descriptor closes with this. `error` names the first that cannot be sent.
  struct Sources {
    std::vector<sdbus::Struct<sdbus::UnixFd, std::string>> open;
    std::string error;
  };

  Sources openSources(const std::vector<std::filesystem::path>& files) {
    Sources out;
    for (const auto& path : files) {
      // An O_PATH fd is checked first: an open of a FIFO or a device would wait or act.
      const int probe = ::open(path.c_str(), O_PATH | O_CLOEXEC);
      if (probe < 0) {
        out.error = path.filename().string() + ": cannot be read";
        return out;
      }
      sdbus::UnixFd probeOwned{probe, sdbus::adopt_fd};
      struct stat st{};
      if (::fstat(probe, &st) != 0 || !S_ISREG(st.st_mode)) {
        out.error = path.filename().string() + ": not a regular file";
        return out;
      }
      const int fd = ::open(("/proc/self/fd/" + std::to_string(probe)).c_str(), O_RDONLY | O_CLOEXEC);
      if (fd < 0) {
        out.error = path.filename().string() + ": cannot be read";
        return out;
      }
      sdbus::UnixFd owned{fd, sdbus::adopt_fd};
      out.open.emplace_back(std::move(owned), path.filename().string());
    }
    return out;
  }

} // namespace

LinkShare::LinkShare(SessionBus& bus) : m_bus(bus) {
  m_proxy = sdbus::createProxy(m_bus.connection(), kBusName, kObjectPath);
  m_proxy->uponSignal("PropertiesChanged")
      .onInterface("org.freedesktop.DBus.Properties")
      .call([this](const std::string& interfaceName, const std::map<std::string, sdbus::Variant>& changed,
                   const std::vector<std::string>&) {
        if (interfaceName == kInterface && changed.contains("Devices")) {
          refresh();
        }
        if (interfaceName == kInterface && changed.contains("DeviceInfo")) {
          refreshInfo();
        }
      });
  m_proxy->uponSignal("TransferProgress").onInterface(kInterface).call(
      [this](const std::string& id, std::uint64_t bytes, std::uint64_t total) {
        if (auto it = m_transfers.find(id); it != m_transfers.end() && it->second.progress) {
          it->second.progress(bytes, total);
        }
      });
  m_proxy->uponSignal("TransferFinished").onInterface(kInterface).call(
      [this](const std::string& id, const std::string& status, const std::vector<std::string>&) {
        auto it = m_transfers.find(id);
        if (it == m_transfers.end()) {
          return;
        }
        Transfer transfer = std::move(it->second);
        m_transfers.erase(it);
        kLog.debug("link transfer {} {}", id, status);
        if (transfer.finished) {
          transfer.finished(status, outcome(status, {}));
        }
      });
  m_ownerWatch = NameOwnerWatch::changes(
      m_bus.connection(), std::string(kBusName),
      [this](const std::string& /*name*/, const std::string& oldOwner, const std::string& newOwner) {
        if (!newOwner.empty()) {
          refreshInfo();
          refresh();
        }
        // Last: a transfer's `finished` may destroy this.
        if (!oldOwner.empty()) {
          failTransfers();
        }
      });
  refreshInfo();
  refresh();
}

LinkShare::~LinkShare() = default;

const LinkShare::Device* LinkShare::device(const std::string& id) const {
  for (const Device& d : m_devices) {
    if (d.id == id) {
      return &d;
    }
  }
  return nullptr;
}

std::string LinkShare::outcome(const std::string& status, const std::string& phone) {
  // An unnamed phone gets its own sentence: translations cannot build "the phone" from a name slot.
  const auto about = [&phone](const std::string& key) {
    return phone.empty() ? i18n::tr(key + "-unnamed") : i18n::tr(key, "phone", phone);
  };
  if (status == "done") {
    return {};
  }
  if (status == "declined") {
    return about("desk.share.outcome.declined");
  }
  if (status == "no-space") {
    return about("desk.share.outcome.no-space");
  }
  if (status == "too-large") {
    return about("desk.share.outcome.too-large");
  }
  if (status == "busy") {
    return about("desk.share.outcome.busy");
  }
  if (status == "cancelled") {
    return i18n::tr("desk.share.outcome.cancelled");
  }
  return i18n::tr("desk.share.outcome.failed");
}

void LinkShare::watch(const std::string& transferId, Transfer transfer) { m_transfers[transferId] = std::move(transfer); }

void LinkShare::failTransfers() {
  // Moved out first: a callback may start a transfer or destroy this.
  const std::map<std::string, Transfer> lost = std::exchange(m_transfers, {});
  const std::string message = outcome("failed", {});
  for (const auto& [id, transfer] : lost) {
    kLog.debug("link transfer {} lost: Link went away", id);
    if (transfer.finished) {
      transfer.finished("failed", message);
    }
  }
}

void LinkShare::cancel(const std::string& transferId) {
  m_proxy->callMethodAsync("CancelTransfer").onInterface(kInterface).withArguments(transferId).uponReplyInvoke(
      [](std::optional<sdbus::Error>) {});
}

void LinkShare::recentPhotos(const std::string& deviceId, std::uint16_t count,
                             std::function<void(std::vector<Photo>, const std::string&)> done) {
  m_proxy->callMethodAsync("RecentPhotos")
      .onInterface(kInterface)
      .withArguments(deviceId, count)
      .uponReplyInvoke([done = std::move(done), alive = std::weak_ptr<bool>(m_alive)](
                           std::optional<sdbus::Error> error,
                           std::vector<sdbus::Struct<std::string, std::string, std::uint64_t>> list) {
        if (alive.expired()) {
          return;
        }
        if (error.has_value()) {
          const std::string message = error->getMessage();
          done({}, message.find("denied") != std::string::npos ? std::string("denied") : message);
          return;
        }
        std::vector<Photo> photos;
        for (const auto& p : list) {
          photos.push_back({.path = p.get<0>(), .name = p.get<1>(), .time = p.get<2>()});
        }
        done(std::move(photos), {});
      });
}

void LinkShare::thumbnail(const std::string& deviceId, const std::string& path, std::uint16_t size,
                          std::function<void(std::vector<std::uint8_t>)> done) {
  m_proxy->callMethodAsync("Thumbnail")
      .onInterface(kInterface)
      .withArguments(deviceId, path, size)
      .uponReplyInvoke([done = std::move(done), alive = std::weak_ptr<bool>(m_alive)](
                           std::optional<sdbus::Error> error, std::vector<std::uint8_t> png) {
        if (!alive.expired()) {
          done(error.has_value() ? std::vector<std::uint8_t>{} : std::move(png));
        }
      });
}

void LinkShare::savePhoto(const std::string& deviceId, const std::string& path, const std::filesystem::path& folder,
                          std::function<void(const std::filesystem::path&, const std::string&)> done) {
  savePhotoOnce(deviceId, path, folder, std::move(done), false);
}

void LinkShare::savePhotoOnce(const std::string& deviceId, const std::string& path, const std::filesystem::path& folder,
                              std::function<void(const std::filesystem::path&, const std::string&)> done, bool retried) {
  // The daemon saves only paths of its last RecentPhotos answer for the device, and other clients (the Control
  // Center) ask too: on .Rejected, ask for the newest 64 again and retry once.
  auto reply = [this, deviceId, path, folder, retried, done = std::move(done),
                alive = std::weak_ptr<bool>(m_alive)](std::optional<sdbus::Error> error, std::string saved) {
    if (alive.expired()) {
      return;
    }
    if (error.has_value() && !retried && std::string(error->getName()).ends_with(".Rejected")) {
      recentPhotos(deviceId, 64, [this, deviceId, path, folder, done](std::vector<Photo>, const std::string&) {
        savePhotoOnce(deviceId, path, folder, done, true);
      });
      return;
    }
    done(saved, error.has_value() ? error->getMessage() : std::string());
  };
  if (folder.empty()) {
    m_proxy->callMethodAsync("SavePhoto").onInterface(kInterface).withArguments(deviceId, path).uponReplyInvoke(
        std::move(reply));
  } else {
    m_proxy->callMethodAsync("SavePhotoTo")
        .onInterface(kInterface)
        .withArguments(deviceId, path, folder.string())
        .uponReplyInvoke(std::move(reply));
  }
}

void LinkShare::refresh() {
  m_proxy->callMethodAsync("Get")
      .onInterface("org.freedesktop.DBus.Properties")
      .withArguments(std::string{kInterface}, std::string{"Devices"})
      .uponReplyInvoke([this, alive = std::weak_ptr<bool>(m_alive)](std::optional<sdbus::Error> error, sdbus::Variant value) {
        if (alive.expired()) {
          return;
        }
        if (error.has_value()) {
          m_devices.clear(); // no Link daemon: no phone rows
          return;
        }
        m_devices.clear();
        for (const auto& d : value.get<std::vector<sdbus::Struct<std::string, std::string, bool>>>()) {
          Device device = m_info.contains(d.get<0>()) ? m_info.at(d.get<0>()) : Device{};
          device.id = d.get<0>();
          device.name = d.get<1>();
          device.connected = d.get<2>();
          m_devices.push_back(std::move(device));
        }
        kLog.debug("link devices {}", m_devices.size());
        if (m_changed) {
          m_changed();
        }
      });
}

void LinkShare::refreshInfo() {
  m_proxy->callMethodAsync("Get")
      .onInterface("org.freedesktop.DBus.Properties")
      .withArguments(std::string{kInterface}, std::string{"DeviceInfo"})
      .uponReplyInvoke([this, alive = std::weak_ptr<bool>(m_alive)](std::optional<sdbus::Error> error, sdbus::Variant value) {
        if (alive.expired() || error.has_value()) {
          return;
        }
        m_info.clear();
        for (const auto& [id, fields] : value.get<std::map<std::string, std::map<std::string, sdbus::Variant>>>()) {
          Device info;
          const auto get = [&fields]<typename T>(const char* key, T& out) {
            if (auto it = fields.find(key); it != fields.end() && it->second.containsValueOfType<T>()) {
              out = it->second.get<T>();
            }
          };
          get("battery", info.battery);
          get("transport", info.transport);
          get("last_seen", info.lastSeen);
          get("storage_free", info.storageFree);
          get("storage_total", info.storageTotal);
          m_info.emplace(id, std::move(info));
        }
        for (Device& d : m_devices) {
          if (auto it = m_info.find(d.id); it != m_info.end()) {
            d.battery = it->second.battery;
            d.transport = it->second.transport;
            d.lastSeen = it->second.lastSeen;
            d.storageFree = it->second.storageFree;
            d.storageTotal = it->second.storageTotal;
          }
        }
        if (m_changed) {
          m_changed();
        }
      });
}

void LinkShare::mirror(const std::string& deviceId) const {
  if (!process::runAsync(std::vector<std::string>{"andromeda-link-app", "--action=page", "--", "Mirror", deviceId})) {
    kLog.warn("could not start andromeda-link-app");
  }
}

void LinkShare::send(const std::string& deviceId, const std::vector<std::filesystem::path>& files,
                     std::function<void(const std::string& transferId, const std::string& error)> done) {
  BlockingPool::instance().run<Sources>(
      files, m_alive, [files] { return openSources(files); },
      [this, deviceId, done = std::move(done)](Sources sources) {
        if (!sources.error.empty()) {
          done({}, sources.error);
          return;
        }
        kLog.debug("share {} files to {}", sources.open.size(), deviceId);
        // The message takes its own copy of each descriptor.
        m_proxy->callMethodAsync("SendFiles")
            .onInterface(kInterface)
            .withArguments(deviceId, sources.open)
            .uponReplyInvoke([done, alive = std::weak_ptr<bool>(m_alive)](std::optional<sdbus::Error> error,
                                                                          std::string transferId) {
              if (!alive.expired()) {
                done(transferId, error.has_value() ? error->getMessage() : std::string());
              }
            });
      });
}
