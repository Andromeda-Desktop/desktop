#pragma once

#include "dbus/name_owner_watch.h"

#include <cstdint>
#include <ctime>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class SystemBus;

namespace sdbus {
  class IProxy;
}

// Lid, power-button, sleep-mode and hibernate settings. Reads logind and the kernel; writes go through the
// root helper andromeda-power-config (pkexec, polkit org.andromeda.power.configure).
struct PowerConfigState {
  // logind Handle* values: suspend, hibernate, suspend-then-hibernate, lock, ignore, poweroff, ...
  std::string lidBattery;
  std::string lidPower;
  std::string lidDocked;
  std::string powerKey;
  bool hasLid = false;
  // Modes the kernel offers (/sys/power/mem_sleep) and the active one.
  std::vector<std::string> sleepModes;
  std::string sleepMode;
  // Our drop-in's HibernateDelaySec, or "off".
  std::string hibernateDelay = "off";
  bool canHibernate = false;
  bool canSuspendThenHibernate = false;
  bool lockdown = false;
  std::uint64_t ramBytes = 0;
  // Swap on disk only; zram cannot hold a hibernation image.
  std::uint64_t diskSwapBytes = 0;
  // resume= is set, or a systemd initramfs on UEFI can resume through the HibernateLocation EFI variable.
  bool resumeConfigured = false;
  // UEFI with a mkinitcpio initramfs without the systemd hook: the helper key initramfs-systemd can switch it.
  bool canSwitchInitramfs = false;
  // A new initramfs is built but the running system booted the old one.
  bool restartNeeded = false;
  bool helperInstalled = false;
  // Trial hibernate: "" (never), "pending", "ok" (the restored kernel logged the restore), "failed".
  std::string trial;
  // stderr of the last helper run that failed; exit 3 means "not supported here, show the guide".
  std::string lastError;
  // The helper's "guide: <url>" line for an exit 3: official manual steps for this setup.
  std::string lastGuide;
  int lastExit = 0;
  // logind ScheduledShutdown: "poweroff", "reboot", ... and when, in CLOCK_REALTIME microseconds; 0 = none.
  std::string scheduledAction;
  std::uint64_t scheduledUsec = 0;
};

class PowerConfigService {
public:
  using ChangeCallback = std::function<void()>;
  using ResultCallback = std::function<void(bool ok)>;

  explicit PowerConfigService(SystemBus& bus);
  ~PowerConfigService();

  void setChangeCallback(ChangeCallback callback);
  void refresh();
  // key/value as andromeda-power-config accepts them. Refreshes after the helper exits.
  void set(const std::string& key, const std::string& value, ResultCallback done = {});

  // Hibernates once to prove that this machine resumes; hibernate choices unlock only after "ok".
  void startTrial();
  // The system resumed: a pending hibernate trial passed.
  void onResumed();
  // CanHibernate, a passed trial, and no change since to the kernel, command line or disk swap.
  [[nodiscard]] bool hibernateVerified() const;
  // Sets UPower's critical action to Hibernate when hibernateVerified(), else Power Off; asks polkit only on a change.
  void syncCriticalAction();
  void reboot();
  // `action` is poweroff or reboot; `usec` is CLOCK_REALTIME microseconds. polkit may ask for a password.
  void scheduleShutdown(const std::string& action, std::uint64_t usec);
  void cancelScheduledShutdown();

  [[nodiscard]] const PowerConfigState& state() const noexcept { return m_state; }

private:
  void readSystem();
  void readLogind();
  void readManagerProperties();
  void notify();
  // Off the loop; `written` runs on it when the file is there.
  void writeTrial(const std::string& value, std::function<void(bool)> written = {});
  void finishTrial();

  std::unique_ptr<sdbus::IProxy> m_manager;
  PowerConfigState m_state;
  ChangeCallback m_changeCallback;
  std::time_t m_trialSince = 0;
  bool m_trialResumed = false; // the machine came back from the trial in the same boot; only the check is left
  std::string m_trialFingerprint;
  std::shared_ptr<int> m_aliveToken = std::make_shared<int>(0);
  NameOwnerWatch m_ownerWatch;
};
