#pragma once

#include "core/deferred_call.h"
#include "core/log.h"
#include "system/rfkill_helper.h"

#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <sdbus-c++/IProxy.h>
#include <string>
#include <utility>
#include <vector>

namespace standalone_wireless {
  using RadioSwitch = std::function<bool(const std::vector<std::string>&, bool softBlocked)>;

  inline bool setSoftBlocked(const std::vector<std::string>& interfaces, bool blocked) {
    for (const auto& name : interfaces) {
      if (name.empty()) {
        continue;
      }
      const auto result = setRfkillSoftBlockedForNetInterface(name, blocked);
      if (result.hardBlocked) {
        Logger("network").warn("rfkill reports a hard block on {}", name);
      }
      if (result.success) {
        return true;
      }
    }
    const auto result = setRfkillSoftBlocked(RfkillDeviceType::Wlan, blocked);
    if (result.hardBlocked) {
      Logger("network").warn("rfkill reports a WLAN hard block");
    }
    return result.success;
  }

  // Own the proxies until their replies land, independently of state refreshes that replace watched objects.
  // A daemon restart drops these proxies and completes every outstanding write as failed.
  class Writes {
  public:
    using Done = std::function<void(bool)>;
    using Reply = std::function<void(std::optional<sdbus::Error>)>;

    template <class Dispatch>
    void start(sdbus::IConnection& bus, const sdbus::ServiceName& name, const std::vector<std::string>& paths,
               bool radioChanged, Dispatch dispatch, Done done) {
      if (paths.empty()) {
        done(radioChanged);
        return;
      }
      auto operation = std::make_shared<Operation>();
      operation->remaining = paths.size();
      operation->radioChanged = radioChanged;
      operation->done = std::move(done);
      m_pending.push_back(operation);

      for (const auto& path : paths) {
        auto reply = [this, weak = std::weak_ptr<Operation>(operation), path](std::optional<sdbus::Error> error) {
          const auto op = weak.lock();
          if (op == nullptr) {
            return;
          }
          if (error) {
            Logger("network").warn("Wi-Fi change failed on {}: {}", path, error->what());
            op->allAccepted = false;
          }
          if (--op->remaining == 0) {
            std::erase(m_pending, op);
            // sdbus still uses the proxy when this callback returns.
            DeferredCall::callLater([keepAlive = op] { (void)keepAlive; });
            op->done(op->radioChanged || op->allAccepted);
          }
        };
        try {
          auto proxy = sdbus::createProxy(bus, name, sdbus::ObjectPath{path});
          operation->proxies.push_back(std::move(proxy));
          dispatch(*operation->proxies.back(), reply);
        } catch (const sdbus::Error& e) {
          reply(e);
        }
      }
    }

    void ownerChanged() {
      auto pending = std::exchange(m_pending, {});
      for (const auto& op : pending) {
        op->proxies.clear();
        op->done(false);
      }
    }

  private:
    struct Operation {
      std::size_t remaining = 0;
      bool allAccepted = true;
      bool radioChanged = false;
      Done done;
      std::vector<std::unique_ptr<sdbus::IProxy>> proxies;
    };
    std::vector<std::shared_ptr<Operation>> m_pending;
  };
}
