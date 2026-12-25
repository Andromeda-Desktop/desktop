#include "input/orientation_watch.h"
#include "protocols/bus_names.h"

#include "core/log.h"

#include <cstdint>
#include <cstring>
#include <systemd/sd-bus.h>
#include <utility>

namespace andromeda {

  namespace {
    constexpr Logger kLog("input");
    constexpr const char* kName = busname::kSystem1;
    constexpr const char* kPath = "/org/andromeda/System1/Sensors";
    constexpr const char* kInterface = "org.andromeda.System1.Sensors";
  } // namespace

  OrientationWatch::OrientationWatch(wl_event_loop* loop, std::function<void()> changed)
      : m_changed(std::move(changed)), m_bus(loop, bus::Kind::System) {
    m_bus.onChange([this](sd_bus* bus) {
      if (bus != nullptr) {
        follow();
        return;
      }
      m_getSlot = sd_bus_slot_unref(m_getSlot);
      m_claimSlot = sd_bus_slot_unref(m_claimSlot);
      set(false, PanelEdgeUp::Unknown);
    });
    if (m_bus.get() != nullptr) {
      follow();
    }
  }

  OrientationWatch::~OrientationWatch() {
    m_getSlot = sd_bus_slot_unref(m_getSlot);
    m_claimSlot = sd_bus_slot_unref(m_claimSlot);
  }

  void OrientationWatch::follow() {
    if (sd_bus_match_signal_async(
            m_bus.get(), m_bus.keep(), kName, kPath, "org.freedesktop.DBus.Properties", "PropertiesChanged",
            onPropertiesChanged, nullptr, this
        ) < 0
        || sd_bus_add_match_async(
               m_bus.get(), m_bus.keep(),
               "type='signal',sender='org.freedesktop.DBus',member='NameOwnerChanged',arg0='org.andromeda.System1'",
               onOwnerChanged, nullptr, this
           ) < 0) {
      kLog.warn("cannot follow System1 sensors: the display does not turn by itself");
      return;
    }
    if (m_claimed) {
      claim();
    }
    requestValues();
  }

  void OrientationWatch::requestValues() {
    m_getSlot = sd_bus_slot_unref(m_getSlot);
    if (sd_bus_call_method_async(
            m_bus.get(), &m_getSlot, kName, kPath, "org.freedesktop.DBus.Properties", "GetAll", onGetReply, this, "s",
            kInterface
        )
        < 0) {
      m_getSlot = nullptr;
    }
    m_bus.sent();
  }

  void OrientationWatch::claim() {
    m_claimSlot = sd_bus_slot_unref(m_claimSlot);
    if (sd_bus_call_method_async(
            m_bus.get(), &m_claimSlot, kName, kPath, kInterface, "ClaimOrientation", onClaimReply, this, ""
        )
        < 0) {
      m_claimSlot = nullptr;
    }
    m_bus.sent();
  }

  void OrientationWatch::setClaimed(bool claimed) {
    if (m_claimed == claimed) {
      return;
    }
    m_claimed = claimed;
    m_edge = PanelEdgeUp::Unknown;
    if (m_bus.get() == nullptr) {
      return;
    }
    if (claimed) {
      claim();
      return;
    }
    m_claimSlot = sd_bus_slot_unref(m_claimSlot);
    sd_bus_message* message = nullptr;
    if (sd_bus_message_new_method_call(m_bus.get(), &message, kName, kPath, kInterface, "ReleaseOrientation") < 0
        || sd_bus_message_set_expect_reply(message, 0) < 0
        || sd_bus_send(m_bus.get(), message, nullptr) < 0) {
      kLog.warn("cannot release the orientation sensor");
    }
    sd_bus_message_unref(message);
    m_bus.sent();
  }

  void OrientationWatch::set(bool available, PanelEdgeUp edge) {
    if (available == m_available && edge == m_edge) {
      return;
    }
    if (available != m_available) {
      kLog.info("orientation sensor: {}", available ? "found" : "none");
    }
    m_available = available;
    m_edge = edge;
    if (m_changed) {
      m_changed();
    }
  }

  // Reads an a{sv} of Sensors properties; keeps the current value of each property the dict lacks.
  void OrientationWatch::readProperties(sd_bus_message* message) {
    bool available = m_available;
    PanelEdgeUp edge = m_edge;
    const bool read = bus::readDict(message, [&](std::string_view name) {
      if (name == "HasOrientation") {
        int value = 0;
        if (sd_bus_message_read(message, "v", "b", &value) < 0) {
          return false;
        }
        available = value != 0;
        return true;
      }
      if (name == "Orientation") {
        std::uint32_t value = 0;
        if (sd_bus_message_read(message, "v", "u", &value) < 0) {
          return false;
        }
        edge = value <= static_cast<std::uint32_t>(PanelEdgeUp::Right) ? static_cast<PanelEdgeUp>(value)
                                                                       : PanelEdgeUp::Unknown;
        return true;
      }
      return false;
    });
    if (read) {
      set(available, edge);
    }
  }

  int OrientationWatch::onGetReply(sd_bus_message* reply, void* data, sd_bus_error* /*error*/) {
    auto* self = static_cast<OrientationWatch*>(data);
    self->m_getSlot = sd_bus_slot_unref(self->m_getSlot);
    if (sd_bus_message_is_method_error(reply, nullptr) == 0) {
      self->readProperties(reply);
    }
    return 0;
  }

  int OrientationWatch::onClaimReply(sd_bus_message* reply, void* data, sd_bus_error* /*error*/) {
    auto* self = static_cast<OrientationWatch*>(data);
    self->m_claimSlot = sd_bus_slot_unref(self->m_claimSlot);
    if (sd_bus_message_is_method_error(reply, nullptr) != 0) {
      const sd_bus_error* error = sd_bus_message_get_error(reply);
      kLog.warn("the orientation sensor refused the claim: {}", error != nullptr ? error->message : "no reason");
      return 0;
    }
    // A client that claimed before may have settled the value already.
    self->requestValues();
    return 0;
  }

  // PropertiesChanged: (s interface, a{sv} changed, as invalidated).
  int OrientationWatch::onPropertiesChanged(sd_bus_message* message, void* data, sd_bus_error* /*error*/) {
    auto* self = static_cast<OrientationWatch*>(data);
    const char* interface = nullptr;
    if (sd_bus_message_read(message, "s", &interface) >= 0 && std::strcmp(interface, kInterface) == 0) {
      self->readProperties(message);
    }
    return 0;
  }

  // NameOwnerChanged: (s name, s old owner, s new owner). A restarted System1 knows no claims.
  int OrientationWatch::onOwnerChanged(sd_bus_message* message, void* data, sd_bus_error* /*error*/) {
    auto* self = static_cast<OrientationWatch*>(data);
    const char* name = nullptr;
    const char* oldOwner = nullptr;
    const char* newOwner = nullptr;
    if (sd_bus_message_read(message, "sss", &name, &oldOwner, &newOwner) < 0 || std::strcmp(name, kName) != 0) {
      return 0;
    }
    if (*newOwner == '\0') {
      // An update restarts System1: the panel keeps its turn until the new one answers.
      self->m_edge = PanelEdgeUp::Unknown;
      return 0;
    }
    if (self->m_claimed) {
      self->claim();
    }
    self->requestValues();
    return 0;
  }

} // namespace andromeda
