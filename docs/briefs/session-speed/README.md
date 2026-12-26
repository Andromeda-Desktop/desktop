# Faster login, lock, sleep, wake and shutdown

**Most of the waiting is bugs and unneeded waits, not work that has to be done.** Six small fixes remove the worst of it, and are written; the rest are tradeoffs to test first.

Findings against main 95467968a · 26 December 2026. The six fixes under "Do first" are in the code but not yet measured on a real computer: the "Now" column and the causes describe the state before them.

Timings come from 40 days of journal on one laptop: 13th-generation Intel, integrated graphics, NVMe, 2240x1400 at 60 Hz, suspend-to-idle only, Ubuntu 26.04, releases up to 2026.12.30. Expect other machines to differ. "Checked" means the cause was confirmed in the code or the journal a second time. "Reported" means it was found once and needs a second look before work starts.

## Where the time goes

| Step | Median | Best | Worst | n |
|---|---|---|---|---|
| Login: session opened to the shell's first frame | 2.46 s | 0.93 s | 11.5 s | 24 |
| Lock: requested to locked | 105 ms | 1 ms | 1.4 s | 204 |
| Suspend: logind's announcement to kernel entry | 388 ms | 70 ms | 30.2 s | 27 |
| Wake: kernel exit to modeset | 88 ms | 65 ms | 355 ms | 21 |
| Wake: kernel exit to Wi-Fi connected | 4.1 s | 3.7 s | 55 s | 27 |
| Shutdown: logind's announcement to powering down | 211 ms | 27 ms | 30.1 s | 12 |

## Do first

| # | Now | Change | Gain | Risk |
|---|---|---|---|---|
| 1 | Unlock plays a 1.5 s exit transition after authentication, and only then unlocks. It timed out at 2.5 s 38 times | Fade for 200 ms or less, and finish when progress reaches 0 | 1.3-2.3 s, when the screen stayed on | Visual only |
| 2 | The fingerprint reader is unusable for 5-40 s after wake, and can stay off after a missed touch | Wait for fprintd's replies, then retry soon | Reader back in about 1 s (estimate) | The limit of 3 misses must stay |
| 3 | A suspend from the login screen can wait for the whole sleep budget, about 29 s | The greeter reports ready for sleep; a holder that joins during a sleep does not block it | About 29 s | Low |
| 4 | Apps retry a compositor that is gone for up to 10 s, so shutdown hits the 5 s limit of the user manager (8 of 14) | `RemoveOnStop=yes` on the socket, and a retry loop that can be stopped | About 2.4 s, less when containers are slower | Reconnect after a compositor crash must still work |
| 5 | The lock request goes out after the desktop capture, a median of about 60 ms later | Send the request first, then capture | The compositor knows about the lock at once | `locked` can arrive during the capture |
| 6 | The hardware sleep share is wrong for sleeps over 71.6 minutes, so the shallow sleep warning fires after good sleeps | Read `low_power_idle_system_residency_us` on Intel | Correct battery advice | Keep `total_hw_sleep` on AMD |

### What changed

1. **Unlock.** The way back takes 200 ms and ends with its animation, not on a frame callback.
2. **Fingerprint.** An attempt waits for the replies to `VerifyStop` and `Release`. A reader in use, or back under a new object, is tried again: 1 s after a wake, then 5 s, up to 60 s.
3. **Login screen.** Its compositor reports ready at once. A compositor that takes the hold during a sleep reads logind's `PreparingForSleep` and joins it.
4. **Shutdown.** The socket file goes with its unit, and the retry loop ends on a signal.
5. **Lock order.** The request goes first. The capture has 150 ms, and the compositor waits 350 ms for the lock surfaces instead of 250 ms, so a lock screen that hangs leaves the desktop visible 100 ms longer.
6. **Hardware sleep.** The Intel residency counter is read where there is one.

### Causes

1. **Unlock (checked).** `LockScreen::unlock()` in `shell/src/shell/lockscreen/lock_screen.cpp` starts the exit transition and calls `finishUnlock()` when it ends. `kLockTransitionDurationMs` in `lock_surface.h` is 1500. The likely cause of the 2.5 s case (reported) is that the last redraw changes nothing, so the frame callback it waits for never comes.
2. **Fingerprint (checked).** In `shell/src/auth/fingerprint_auth_machine.h`, `retryDue()` sends `Release` together with the next attempt, so fprintd can answer with the device it is about to remove. `claimReply(false)` then goes to `Idle`. `verifyStartReply()` also goes to `Idle` on `AlreadyInUse`, which happened 16 times.
3. **Login screen (checked).** The greeter's compositor holds sleep through `SleepWatch`, but nothing in `shell/src/greeter` sends `sleep_ready`. `Relay` in `system/crates/andromeda-system/src/sleep.rs` also waits for a holder that joins mid-sleep, which is never told that a sleep is under way.
4. **Shutdown (checked).** `AppLoop::reconnect` in `andromeda-app-kit/src/app/app_loop.cpp` sleeps on the main thread between tries. Its early exit looks for a missing socket file, but `compositor/data/andromeda.socket` leaves the file in place.
5. **Lock order (checked).** `captureDesktopSnapshots()` runs before `ext_session_lock_manager_v1_lock()` in `lock_screen.cpp`.
6. **Hardware sleep (checked against Linux 7.0).** `intel/pmc/core.c` casts the microsecond difference to 32 bits before it reaches `total_hw_sleep`, which `sleep_stats.rs` reads. Undoing the wrap puts several nights logged at 0-3 % near 100 %. Some sleeps under 71 minutes really read 0 %; the cause is unknown.

## Test first: each one trades something

| Change | Possible gain | Tradeoff | Status |
|---|---|---|---|
| Hold the performance profile from login to the shell's first frame, 5 s at most | 0.6-1 s | A little power. All 18 logins logged in power-saver took 1.7-11.5 s and the only one in performance took 0.93 s, so compare properly first | Checked, one sample |
| Run the login profile once: greetd and `start-andromeda` both source it | About 0.2 s | Other desktops started from this login screen need their own login shell | Checked |
| Start the user manager while the password is typed | Up to about 0.5 s | User services run before authentication; must be off for encrypted homes | Reported |
| `InhibitDelayMaxSec=5` in a logind drop-in | Caps 30 s stalls from other programs | Less time to save before sleep and shutdown | Checked |
| Do not load the lock wallpaper texture when the compositor draws the blur | About 72 ms of stutter, about 75 MB at peak | The texture stays for no blur or an own lock wallpaper | Reported |
| Unmount efivarfs around suspend | About 240 ms per wake | Untested; a failed remount affects firmware updates | Delay checked, fix untested |
| Drop `After=graphical-session-pre.target` from the compositor unit | About 80 ms | The shell may start before the keyring unit | Reported |
| Stop unneeded user services in the greeter's session | 1.4-3.3 s of CPU per boot | PipeWire must stay: the login screen plays alarms | Reported |

## Leave alone

- **The 3-9 s stall at the first login after an upgrade.** Fixed by afeada291. A cold shader cache can still cost up to about 0.4 s.
- **Wi-Fi after wake.** The wait is in NetworkManager and the driver.
- **The PAM helper.** Enter to unlock takes about 77 ms without the transition; prewarming saves at most 35 ms and keeps an authentication process waiting.
- **A login screen kept ready in memory.** It saves under 1 s per switch and costs memory all the time.

## Not measured

Log out and switch user (no usable samples), GPU cost of the lock transition, the fingerprint reader's power while claimed, and what blocks hardware sleep in the short sleeps that read 0 %.
