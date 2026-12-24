#include "system/accessibility_follow.h"

#include "core/log.h"
#include "desktop-unstable-v1-client-protocol.h"

#include <algorithm>
#include <map>
#include <utility>

namespace {

  constexpr Logger kLog("accessibility-follow");

  constexpr auto kStatus = "org.a11y.Status";
  constexpr auto kProperties = "org.freedesktop.DBus.Properties";
  constexpr auto kComponent = "org.a11y.atspi.Component";
  constexpr auto kText = "org.a11y.atspi.Text";
  constexpr auto kAccessible = "org.a11y.atspi.Accessible";
  // AtspiCoordType window, and the bit of AtspiStateType focused.
  constexpr std::uint32_t kWindowCoordinates = 1;
  constexpr std::uint32_t kFocusedState = 1U << 12U;

  using Extents = sdbus::Struct<std::int32_t, std::int32_t, std::int32_t, std::int32_t>;

} // namespace

AccessibilityFollow::~AccessibilityFollow() { stop(); }

void AccessibilityFollow::setSources(sdbus::IConnection& sessionBus, std::uint32_t sources) {
  if (sources == m_sources) {
    return;
  }
  const bool running = m_sources != 0;
  m_sources = sources;
  if (sources == 0) {
    stop();
    return;
  }
  if (running) {
    return;
  }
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
    kLog.warn("cannot follow the focus: {}", error.getMessage());
  }
}

void AccessibilityFollow::start() try {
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
  kLog.warn("cannot follow the focus: {}", error.getMessage());
}

void AccessibilityFollow::enableAccessibility() {
  m_enabledHere = true;
  m_status->callMethod("Set")
      .onInterface(kProperties)
      .withArguments(std::string(kStatus), std::string("IsEnabled"), sdbus::Variant{true})
      .dontExpectReply();
}

void AccessibilityFollow::disconnect() {
  ++m_generation;
  m_registryWatch = {};
  m_matches.clear();
  m_focusQuery.reset();
  m_caretQuery.reset();
  m_stateQuery.reset();
  m_registry.reset();
  m_connection.reset();
  m_focused = {};
  m_early = {};
  m_activeApp.clear();
  m_shared = false;
}

void AccessibilityFollow::stop() {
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

void AccessibilityFollow::connect(const std::string& address) {
  try {
    m_connection = sdbus::createSessionBusConnectionWithAddress(address);
    listen();
  } catch (const sdbus::Error& error) {
    kLog.warn("cannot follow the focus: {}", error.getMessage());
    disconnect();
  }
}

void AccessibilityFollow::listen() {
  const auto match = [this](const char* rule, void (AccessibilityFollow::*handler)(sdbus::Message)) {
    m_matches.push_back(m_connection->addMatch(
        rule, [this, handler](sdbus::Message message) { (this->*handler)(std::move(message)); }, sdbus::return_slot
    ));
  };
  match(
      "type='signal',interface='org.a11y.atspi.Event.Object',member='StateChanged',arg0='focused'",
      &AccessibilityFollow::onStateChanged
  );
  match(
      "type='signal',interface='org.a11y.atspi.Event.Object',member='TextCaretMoved'",
      &AccessibilityFollow::onCaretMoved
  );
  match("type='signal',interface='org.a11y.atspi.Event.Window'", &AccessibilityFollow::onWindow);
  match("type='signal',interface='org.a11y.atspi.Registry'", &AccessibilityFollow::onRegistryChanged);

  m_registry = sdbus::createProxy(
      *m_connection, sdbus::ServiceName{"org.a11y.atspi.Registry"}, sdbus::ObjectPath{"/org/a11y/atspi/registry"}
  );
  // A registry that starts again has forgotten its listeners.
  m_registryWatch = NameOwnerWatch::name(
      *m_connection, "org.a11y.atspi.Registry",
      [this](const std::string& /*name*/, const std::string& oldOwner, const std::string& newOwner) {
        if (!newOwner.empty() || oldOwner.empty()) {
          registerEvents();
        }
      }
  );
}

// Applications send only the events some listener registered.
void AccessibilityFollow::registerEvents() try {
  for (const char* event :
       {"object:state-changed:focused", "object:text-caret-moved", "window:activate", "window:deactivate"}) {
    m_registry->callMethodAsync("RegisterEvent")
        .onInterface("org.a11y.atspi.Registry")
        .withArguments(std::string(event))
        .uponReplyInvoke([](std::optional<sdbus::Error> error) {
          if (error) {
            kLog.warn("accessibility event registration failed: {}", error->getMessage());
          }
        });
  }
  queryListeners();
} catch (const sdbus::Error& error) {
  kLog.warn("accessibility event registration failed: {}", error.getMessage());
}

void AccessibilityFollow::queryListeners() try {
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

void AccessibilityFollow::onRegistryChanged(sdbus::Message /*message*/) { queryListeners(); }

void AccessibilityFollow::onStateChanged(sdbus::Message message) {
  std::string detail;
  std::int32_t set = 0;
  message >> detail >> set;
  if (set == 0) {
    return;
  }
  const Object object{.app = message.getSender(), .path = message.getPath()};
  if (!m_activeApp.empty() && object.app != m_activeApp) {
    m_early = object;
    return;
  }
  m_focused = object;
  if ((m_sources & DSK_SHELL_V1_ZOOM_SOURCE_FOCUS) != 0) {
    reportFocus(m_focused);
  }
}

void AccessibilityFollow::onCaretMoved(sdbus::Message message) {
  if ((m_sources & DSK_SHELL_V1_ZOOM_SOURCE_CARET) == 0) {
    return;
  }
  std::string detail;
  std::int32_t offset = 0;
  message >> detail >> offset;
  const Object object{.app = message.getSender(), .path = message.getPath()};
  // A caret moving in a background window, such as a terminal printing, moves nothing.
  if (object.app == m_focused.app || (m_focused.empty() && object.app == m_activeApp)) {
    reportCaret(object, offset);
    return;
  }
  if (!m_focused.empty()) {
    return;
  }
  // Nothing was focused since listening began: ask whether this text has the focus.
  m_stateQuery = sdbus::createProxy(*m_connection, sdbus::ServiceName{object.app}, sdbus::ObjectPath{object.path});
  m_stateQuery->callMethodAsync("GetState")
      .onInterface(kAccessible)
      .uponReplyInvoke([this, object, offset](std::optional<sdbus::Error> error, std::vector<std::uint32_t> states) {
        if (error || states.empty() || (states.front() & kFocusedState) == 0) {
          return;
        }
        m_focused = object;
        reportCaret(object, offset);
      });
}

void AccessibilityFollow::onWindow(sdbus::Message message) {
  const std::string member = message.getMemberName();
  const std::string app = message.getSender();
  if (member == "Activate") {
    m_activeApp = app;
    const Object early = std::exchange(m_early, {});
    if (early.app == app) {
      m_focused = early;
      if ((m_sources & DSK_SHELL_V1_ZOOM_SOURCE_FOCUS) != 0) {
        reportFocus(m_focused);
      }
    } else if (m_focused.app != app) {
      m_focused = {};
    }
  } else if (member == "Deactivate") {
    if (m_activeApp == app) {
      m_activeApp.clear();
    }
    if (m_focused.app == app) {
      m_focused = {};
    }
  }
}

void AccessibilityFollow::reportFocus(const Object& object) {
  m_focusQuery = sdbus::createProxy(*m_connection, sdbus::ServiceName{object.app}, sdbus::ObjectPath{object.path});
  m_focusQuery->callMethodAsync("GetExtents")
      .onInterface(kComponent)
      .withArguments(kWindowCoordinates)
      .uponReplyInvoke([this](std::optional<sdbus::Error> error, Extents extents) {
        if (error || extents.get<2>() <= 0 || extents.get<3>() <= 0) {
          return;
        }
        send(DSK_SHELL_V1_ZOOM_SOURCE_FOCUS, extents.get<0>(), extents.get<1>(), extents.get<2>(), extents.get<3>());
      });
}

void AccessibilityFollow::reportCaret(const Object& object, std::int32_t offset) {
  m_caretQuery = sdbus::createProxy(*m_connection, sdbus::ServiceName{object.app}, sdbus::ObjectPath{object.path});
  queryCaret(offset, false);
}

void AccessibilityFollow::queryCaret(std::int32_t offset, bool after) {
  m_caretQuery->callMethodAsync("GetCharacterExtents")
      .onInterface(kText)
      .withArguments(offset, kWindowCoordinates)
      .uponReplyInvoke([this, offset, after](
                           std::optional<sdbus::Error> error, std::int32_t x, std::int32_t y, std::int32_t width,
                           std::int32_t height
                       ) {
        if (error) {
          return;
        }
        if (height > 0) {
          send(DSK_SHELL_V1_ZOOM_SOURCE_CARET, after ? x + width : x, y, 1, height);
        } else if (!after && offset > 0) {
          // Past the last character there is none to measure: the caret is at the end of the one before.
          queryCaret(offset - 1, true);
        }
      });
}

void AccessibilityFollow::send(
    std::uint32_t source, std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height
) {
  if ((m_sources & source) != 0) {
    m_report(source, x, y, width, height);
  }
}

int AccessibilityFollow::pollTimeoutMs() const {
  if (m_connection == nullptr) {
    return -1;
  }
  return m_connection->getEventLoopPollData().getPollTimeout();
}

void AccessibilityFollow::dispatch(const std::vector<pollfd>& /*fds*/, std::size_t /*startIdx*/) {
  try {
    while (m_connection != nullptr && m_connection->processPendingEvent()) {
    }
  } catch (const sdbus::Error& error) {
    kLog.warn("accessibility bus failed: {}", error.getMessage());
    disconnect();
  }
}

void AccessibilityFollow::doAddPollFds(std::vector<pollfd>& fds) {
  if (m_connection == nullptr) {
    return;
  }
  const auto data = m_connection->getEventLoopPollData();
  fds.push_back({.fd = data.fd, .events = data.events, .revents = 0});
  fds.push_back({.fd = data.eventFd, .events = POLLIN, .revents = 0});
}
