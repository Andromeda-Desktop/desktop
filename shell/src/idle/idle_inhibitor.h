#pragma once

#include "core/timer_manager.h"

#include <chrono>
#include <functional>
#include <optional>
#include <unordered_map>
#include <vector>

class IpcService;
class LogindService;
class WaylandConnection;
struct wl_surface;
struct zwp_idle_inhibit_manager_v1;
struct zwp_idle_inhibitor_v1;

class IdleInhibitor {
public:
  using ChangeCallback = std::function<void()>;
  using StateFeedbackCallback = std::function<void(bool enabled)>;
  using AnchorSurfacesProvider = std::function<std::vector<wl_surface*>()>;

  IdleInhibitor();
  ~IdleInhibitor();

  IdleInhibitor(const IdleInhibitor&) = delete;
  IdleInhibitor& operator=(const IdleInhibitor&) = delete;

  bool initialize(WaylandConnection& wayland);
  void setLogindService(LogindService* logind);
  void setAnchorSurfacesProvider(AnchorSurfacesProvider provider);
  void toggle();
  void setEnabled(bool enabled);
  // On until `end` by the wall clock, so time spent suspended counts.
  void enableUntil(std::chrono::system_clock::time_point end);
  [[nodiscard]] bool enabled() const noexcept { return m_enabled; }
  // When it turns itself off; nullopt while off or on without an end.
  [[nodiscard]] std::optional<std::chrono::system_clock::time_point> end() const noexcept { return m_end; }
  void toggleLidKeepAwake();
  void setLidKeepAwake(bool enabled);
  [[nodiscard]] bool lidKeepAwake() const noexcept { return m_lidKeepAwake; }
  [[nodiscard]] bool lidAvailable() const noexcept;
  // An app holds an idle inhibit (portal, D-Bus ScreenSaver): the compositor gets a Wayland inhibitor for it too, so
  // its own idle state (screen time, session.idle) agrees with the shell's.
  void setAppInhibited(bool inhibited);
  [[nodiscard]] bool available() const noexcept;
  void setChangeCallback(ChangeCallback callback);
  void setLidChangeCallback(ChangeCallback callback);

  void registerIpc(IpcService& ipc, const StateFeedbackCallback& stateFeedback = {});
  /// Re-resolve Wayland inhibitor anchors when output topology changes.
  void onOutputChange();
  /// Re-sync inhibitors (Wayland fallback anchors only when logind is unavailable).
  void resyncAnchorSurfaces();

private:
  void apply(bool enabled, std::optional<std::chrono::system_clock::time_point> end);
  void watchEnd();
  void syncInhibitor(bool logTransitions = true);
  void syncWaylandInhibitors(bool logTransitions);
  void syncLogindInhibit(bool logTransitions);
  void syncLidInhibitor(bool logTransitions = true);
  void destroyWaylandInhibitors(bool logDisable = false);
  void releaseLogindInhibit();
  void releaseLidInhibit();
  void notifyChanged();
  void notifyLidChanged();

  WaylandConnection* m_wayland = nullptr;
  LogindService* m_logind = nullptr;
  zwp_idle_inhibit_manager_v1* m_manager = nullptr;
  std::unordered_map<wl_surface*, zwp_idle_inhibitor_v1*> m_inhibitors;
  AnchorSurfacesProvider m_anchorSurfacesProvider;
  ChangeCallback m_changeCallback;
  ChangeCallback m_lidChangeCallback;
  bool m_enabled = false;
  std::optional<std::chrono::system_clock::time_point> m_end;
  Timer m_endTimer;
  bool m_lidKeepAwake = false;
  bool m_appInhibited = false;
  bool m_loggedWaylandEnable = false;
  bool m_loggedLogindEnable = false;
  bool m_loggedLidEnable = false;
};
