#pragma once

#include "core/loop_bus.h"
#include "output/auto_rotate.h"

#include <functional>

struct sd_bus;
struct sd_bus_error;
struct sd_bus_message;
struct sd_bus_slot;
struct wl_event_loop;

namespace andromeda {

  // Follows org.andromeda.System1.Sensors: whether the panel has an accelerometer and, while claimed, which edge points
  // up. The sensor is read only during a claim.
  class OrientationWatch {
  public:
    // `changed` runs after either value changes, never from inside the constructor.
    OrientationWatch(wl_event_loop* loop, std::function<void()> changed);
    ~OrientationWatch();

    OrientationWatch(const OrientationWatch&) = delete;
    OrientationWatch& operator=(const OrientationWatch&) = delete;

    [[nodiscard]] bool available() const { return m_available; }
    // Unknown until the claimed sensor answers, and while it is not claimed.
    [[nodiscard]] PanelEdgeUp edge() const { return m_claimed ? m_edge : PanelEdgeUp::Unknown; }
    void setClaimed(bool claimed);

  private:
    static int onGetReply(sd_bus_message* reply, void* data, sd_bus_error* error);
    static int onClaimReply(sd_bus_message* reply, void* data, sd_bus_error* error);
    static int onPropertiesChanged(sd_bus_message* message, void* data, sd_bus_error* error);
    static int onOwnerChanged(sd_bus_message* message, void* data, sd_bus_error* error);
    void follow();
    void requestValues();
    void claim();
    void set(bool available, PanelEdgeUp edge);
    void readProperties(sd_bus_message* message);

    std::function<void()> m_changed;
    bus::Client m_bus;
    sd_bus_slot* m_getSlot = nullptr;
    sd_bus_slot* m_claimSlot = nullptr;
    bool m_available = false;
    bool m_claimed = false;
    PanelEdgeUp m_edge = PanelEdgeUp::Unknown;
  };

} // namespace andromeda
