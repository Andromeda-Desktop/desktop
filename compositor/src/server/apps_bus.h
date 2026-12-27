#pragma once

#include "core/loop_bus.h"

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>

struct sd_bus;
struct sd_bus_message;
struct sd_bus_error;
struct sd_bus_slot;
struct wl_display;
struct wl_event_source;

namespace andromeda {

  // org.andromeda.Compositor1 /org/andromeda/Compositor1/Apps on the session bus (docs/system-health.md §1, §5): app
  // stats and tier and freeze holds for the andromeda-system session part. Holds live in qos::registry(); the QoS
  // controller applies them. cpu.stat and memory.current are read every 30 s, only while a hold exists or a client
  // called List() in the last 2 minutes.
  class AppsBus {
  public:
    // `reloadConfig` runs after SetAppRule or SetWindowRule rewrote the settings file; `refreshCapChanged` after the refresh cap moved.
    AppsBus(wl_display* display, std::function<void()> reloadConfig, std::function<void()> refreshCapChanged);
    ~AppsBus();
    AppsBus(const AppsBus&) = delete;
    AppsBus& operator=(const AppsBus&) = delete;
    // The `Presenting` property: an app other than the shell captures a screen or window, or a display mirrors one.
    void setPresenting(bool presenting);
    // The `Game` property: the app id of the game that fills a screen, empty for none. Whether it changed.
    bool setGame(std::string_view appId);
    // The `Idle` property: ScreenActivityRecorder::idle().
    void setIdle(bool idle);
    // The `Activity` property: activityName() of Server::activity().
    void setActivity(std::string_view activity);
    // The `WindowRulesChanged` signal: a reload changed the window rules.
    void windowRulesChanged();
    // The `DriversAwake` property: false from the start of a sleep until logind says that every driver has resumed.
    void setDriversAwake(bool awake);

  private:
    struct Sample {
      std::uint64_t usageUs = 0;
      std::uint64_t atUs = 0;
      double cpuPct = 0.0; // of one core over the last interval
      std::uint64_t rssBytes = 0;
    };

    static int onSample(void* data);
    static int onHoldTier(sd_bus_message* message, void* data, sd_bus_error* error);
    static int onHoldFreeze(sd_bus_message* message, void* data, sd_bus_error* error);
    static int onSetAppRule(sd_bus_message* message, void* data, sd_bus_error* error);
    static int onAppRules(sd_bus_message* message, void* data, sd_bus_error* error);
    static int onBuiltInAppRules(sd_bus_message* message, void* data, sd_bus_error* error);
    static int onSetWindowRule(sd_bus_message* message, void* data, sd_bus_error* error);
    static int onWindowRules(sd_bus_message* message, void* data, sd_bus_error* error);
    static int onSetRefreshCap(sd_bus_message* message, void* data, sd_bus_error* error);
    static int onSetHiddenFpsCap(sd_bus_message* message, void* data, sd_bus_error* error);
    static int onSetFreezeHidden(sd_bus_message* message, void* data, sd_bus_error* error);
    static int onRelease(sd_bus_message* message, void* data, sd_bus_error* error);
    static int onList(sd_bus_message* message, void* data, sd_bus_error* error);
    // What is left of the app in a unit that lost a process: its app id, whether the unit still runs, its windows, and
    // for how long it has had none (ms). An unknown unit, one that never had a window, answers an empty app id.
    static int onApp(sd_bus_message* message, void* data, sd_bus_error* error);
    // The focused window's process (0: none) and the process of each Wayland client and mapped window: the memory
    // job guard never freezes them.
    static int onWindows(sd_bus_message* message, void* data, sd_bus_error* error);
    static int onNames(sd_bus_message* reply, void* data, sd_bus_error* error);
    static int onOwnerChanged(sd_bus_message* message, void* data, sd_bus_error* error);
    static int getPresenting(sd_bus* bus, const char* path, const char* interface, const char* property,
                             sd_bus_message* reply, void* data, sd_bus_error* error);
    static int getGame(sd_bus* bus, const char* path, const char* interface, const char* property,
                       sd_bus_message* reply, void* data, sd_bus_error* error);
    static int getIdle(sd_bus* bus, const char* path, const char* interface, const char* property,
                       sd_bus_message* reply, void* data, sd_bus_error* error);
    static int getActivity(sd_bus* bus, const char* path, const char* interface, const char* property,
                           sd_bus_message* reply, void* data, sd_bus_error* error);
    static int getDriversAwake(sd_bus* bus, const char* path, const char* interface, const char* property,
                               sd_bus_message* reply, void* data, sd_bus_error* error);

    void publish();
    void watch();
    void sample();
    int appendApps(sd_bus_message* message);
    void changed();
    // `name` left the bus, or the bus itself went (null): no signal will name its owners any more. What they had set
    // ends with them.
    void ownerGone(const char* name);

    wl_display* m_display;
    std::function<void()> m_reloadConfig;
    std::function<void()> m_refreshCapChanged;
    bool m_presenting = false;
    std::string m_game;
    bool m_idle = false;
    bool m_driversAwake = true;
    std::string_view m_activity = "active"; // a literal from activityName()
    bus::Client m_bus;
    wl_event_source* m_sampleTimer = nullptr;
    bool m_sampling = false;
    std::uint64_t m_watchedUntilUs = 0;
    std::map<std::string, Sample> m_samples; // by unit
  };

} // namespace andromeda
