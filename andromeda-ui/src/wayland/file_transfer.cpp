#include "wayland/file_transfer.h"

#include "core/blocking_pool.h"
#include "core/log.h"
#include "protocols/uri.h"

#include <algorithm>
#include <chrono>
#include <fcntl.h>
#include <map>
#include <memory>
#include <mutex>
#include <sdbus-c++/sdbus-c++.h>
#include <unistd.h>
#include <vector>

namespace {
  constexpr Logger kLog("file-transfer");
  constexpr auto kInterface = "org.freedesktop.portal.FileTransfer";
  constexpr std::chrono::seconds kTimeout{3};
  // One AddFiles call carries at most 16 descriptors.
  constexpr std::size_t kBatch = 16;

  // The portal ends a transfer when the connection that started it closes, so it lives as long as the process.
  struct Portal {
    std::mutex mutex;
    std::unique_ptr<sdbus::IConnection> connection;
    std::unique_ptr<sdbus::IProxy> proxy;
  };

  Portal& portal() {
    static auto* instance = new Portal;
    return *instance;
  }

  std::string transfer(const std::string& uriList) {
    std::vector<sdbus::UnixFd> files;
    for (const std::string& item : uri::parseUriList(uriList)) {
      const auto path = uri::pathFromFileUri(item);
      if (!path) continue;
      const int fd = ::open(path->c_str(), O_PATH | O_CLOEXEC);
      if (fd < 0) return {}; // not all of it: none of it
      files.emplace_back(fd, sdbus::adopt_fd);
    }
    if (files.empty()) return {};
    Portal& p = portal();
    const std::scoped_lock lock(p.mutex);
    const sdbus::InterfaceName iface{kInterface};
    const std::map<std::string, sdbus::Variant> none;
    try {
      if (p.proxy == nullptr) {
        p.connection = sdbus::createSessionBusConnection();
        p.proxy = sdbus::createProxy(*p.connection, sdbus::ServiceName{"org.freedesktop.portal.Documents"},
                                     sdbus::ObjectPath{"/org/freedesktop/portal/documents"});
      }
      std::string key;
      p.proxy->callMethod("StartTransfer").onInterface(iface).withTimeout(kTimeout).withArguments(none).storeResultsTo(key);
      for (std::size_t at = 0; at < files.size(); at += kBatch) {
        const auto end = files.begin() + static_cast<std::ptrdiff_t>(std::min(files.size(), at + kBatch));
        const std::vector<sdbus::UnixFd> batch(files.begin() + static_cast<std::ptrdiff_t>(at), end);
        p.proxy->callMethod("AddFiles").onInterface(iface).withTimeout(kTimeout).withArguments(key, batch, none);
      }
      return key;
    } catch (const sdbus::Error& e) {
      kLog.debug("no file transfer: {}", e.what());
      p.proxy.reset(); // a bus that went away is connected anew next time
      p.connection.reset();
      return {};
    }
  }
} // namespace

namespace file_transfer {
  void key(std::string uriList, std::function<void(const std::string&)> done) {
    BlockingPool::instance().run([uriList = std::move(uriList), done = std::move(done)] { done(transfer(uriList)); });
  }
} // namespace file_transfer
