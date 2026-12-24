#include "system/accessibility_bus.h"

#include "core/log.h"

#include <algorithm>
#include <map>
#include <optional>
#include <utility>

namespace {

  constexpr Logger kLog("accessibility-bus");

  constexpr auto kStatus = "org.a11y.Status";
  constexpr auto kProperties = "org.freedesktop.DBus.Properties";

} // namespace

void AccessibilityBus::attach(sdbus::IConnection& sessionBus, Client& client) {
  m_clients.push_back(&client);
  if (m_status == nullptr) {
    open(sessionBus);
  } else if (m_connection != nullptr) {
    client.accessibilityConnected(*m_connection);
    if (m_registryStarted) {
      client.accessibilityRegistryStarted();
      queryListeners();
    }
  }
}

void AccessibilityBus::detach(Client& client) {
  if (std::erase(m_clients, &client) != 0 && m_clients.empty()) {
    stop();
  }
}

void AccessibilityBus::open(sdbus::IConnection& sessionBus) {
  try {
    m_status = sdbus::createProxy(sessionBus, sdbus::ServiceName{"org.a11y.Bus"}, sdbus::ObjectPath{"/org/a11y/bus"});
    m_busWatch = NameOwnerWatch::name(
        sessionBus, "org.a11y.Bus",
        [this](const std::string& /*name*/, const std::string& oldOwner, const std::string& newOwner) {
          disconnect();
          // ("", "") is the report that nobody owns the name yet: asking starts the service.
          if (!newOwner.empty() || oldOwner.empty()) {
            start();
          }
        }
    );
  } catch (const sdbus::Error& error) {
    kLog.warn("cannot reach the accessibility bus: {}", error.getMessage());
  }
}

void AccessibilityBus::start() try {
  const std::uint64_t generation = m_generation;
  m_status->callMethodAsync("GetAll")
      .onInterface(kProperties)
      .withArguments(std::string(kStatus))
      .uponReplyInvoke([this, generation](
                           std::optional<sdbus::Error> error, std::map<std::string, sdbus::Variant> properties
                       ) {
        if (generation != m_generation) {
          return;
        }
        if (error) {
          kLog.warn("accessibility bus unavailable: {}", error->getMessage());
          return;
        }
        const auto on = [&properties](const char* name) {
          const auto found = properties.find(name);
          return found != properties.end() && found->second.get<bool>();
        };
        // Toolkits publish their trees only while this is set.
        if (!on("IsEnabled") && !on("ScreenReaderEnabled")) {
          enableAccessibility();
        }
        m_status->callMethodAsync("GetAddress")
            .onInterface("org.a11y.Bus")
            .uponReplyInvoke([this, generation](std::optional<sdbus::Error> failed, std::string address) {
              if (generation != m_generation) {
                return;
              }
              if (failed) {
                kLog.warn("accessibility bus unavailable: {}", failed->getMessage());
                return;
              }
              connect(address);
            });
      });
} catch (const sdbus::Error& error) {
  kLog.warn("cannot reach the accessibility bus: {}", error.getMessage());
}

void AccessibilityBus::enableAccessibility() {
  m_enabledHere = true;
  m_status->callMethod("Set")
      .onInterface(kProperties)
      .withArguments(std::string(kStatus), std::string("IsEnabled"), sdbus::Variant{true})
      .dontExpectReply();
}

void AccessibilityBus::disconnect() {
  ++m_generation;
  if (m_connection != nullptr) {
    for (Client* client : m_clients) {
      client->accessibilityDisconnected();
    }
  }
  m_registryWatch = {};
  m_registryMatch.reset();
  m_registry.reset();
  m_connection.reset();
  m_registryStarted = false;
  m_shared = false;
}

void AccessibilityBus::stop() {
  m_busWatch = {};
  const bool shared = m_shared;
  disconnect();
  if (m_status != nullptr && std::exchange(m_enabledHere, false) && !shared) {
    try {
      m_status->callMethod("Set")
          .onInterface(kProperties)
          .withArguments(std::string(kStatus), std::string("IsEnabled"), sdbus::Variant{false})
          .dontExpectReply();
    } catch (const sdbus::Error& error) {
      kLog.warn("cannot turn accessibility off again: {}", error.getMessage());
    }
  }
  m_status.reset();
}

void AccessibilityBus::connect(const std::string& address) {
  try {
    m_connection = sdbus::createSessionBusConnectionWithAddress(address);
    listen();
    for (Client* client : m_clients) {
      client->accessibilityConnected(*m_connection);
    }
  } catch (const sdbus::Error& error) {
    kLog.warn("cannot reach the accessibility bus: {}", error.getMessage());
    disconnect();
  }
}

void AccessibilityBus::listen() {
  m_registryMatch = m_connection->addMatch(
      "type='signal',interface='org.a11y.atspi.Registry'",
      [this](sdbus::Message /*message*/) { queryListeners(); }, sdbus::return_slot
  );
  m_registry = sdbus::createProxy(
      *m_connection, sdbus::ServiceName{"org.a11y.atspi.Registry"}, sdbus::ObjectPath{"/org/a11y/atspi/registry"}
  );
  // A registry that starts again has forgotten its listeners.
  m_registryWatch = NameOwnerWatch::name(
      *m_connection, "org.a11y.atspi.Registry",
      [this](const std::string& /*name*/, const std::string& oldOwner, const std::string& newOwner) {
        if (!newOwner.empty() || oldOwner.empty()) {
          registryStarted();
        }
      }
  );
}

void AccessibilityBus::registryStarted() {
  m_registryStarted = true;
  for (Client* client : m_clients) {
    client->accessibilityRegistryStarted();
  }
  queryListeners();
}

void AccessibilityBus::queryListeners() try {
  m_registry->callMethodAsync("GetRegisteredEvents")
      .onInterface("org.a11y.atspi.Registry")
      .uponReplyInvoke(
          [this](std::optional<sdbus::Error> error, std::vector<sdbus::Struct<std::string, std::string>> events) {
            if (error) {
              kLog.warn("cannot tell who else listens to accessibility: {}", error->getMessage());
              return;
            }
            const std::string own = m_connection->getUniqueName();
            m_shared =
                std::ranges::any_of(events, [&own](const auto& event) { return event.template get<0>() != own; });
          }
      );
} catch (const sdbus::Error& error) {
  kLog.warn("cannot tell who else listens to accessibility: {}", error.getMessage());
}

int AccessibilityBus::pollTimeoutMs() const {
  if (m_connection == nullptr) {
    return -1;
  }
  return m_connection->getEventLoopPollData().getPollTimeout();
}

void AccessibilityBus::dispatch(const std::vector<pollfd>& /*fds*/, std::size_t /*startIdx*/) {
  try {
    while (m_connection != nullptr && m_connection->processPendingEvent()) {
    }
  } catch (const sdbus::Error& error) {
    kLog.warn("accessibility bus failed: {}", error.getMessage());
    disconnect();
  }
}

void AccessibilityBus::doAddPollFds(std::vector<pollfd>& fds) {
  if (m_connection == nullptr) {
    return;
  }
  const auto data = m_connection->getEventLoopPollData();
  fds.push_back({.fd = data.fd, .events = data.events, .revents = 0});
  fds.push_back({.fd = data.eventFd, .events = POLLIN, .revents = 0});
}
