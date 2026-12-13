# Brief: Shell UX, batch A (launcher, notifications, clipboard)

For an agent working in this repo. Written 2026-12-13. Read `docs/briefs/rules.txt` first (the repo rules; they
win). The maintainer asked for a UX pass on the desktop; this is the shell (`andromeda-shell`, sources under
`shell/src/`): top bar, launcher, control center, notification banners and center, clipboard. The lock screen and
the overview are not in this batch: other work is changing them now.

References: the launcher rules in `docs/design/rulebook/09c-launcher-lock-cc.md` §9.14 (Spotlight-style field,
sections, footer hints) and the center island rules (a new banner takes the island, the one it covers waits and comes
back when it ends; a critical banner stays until dismissed). Outside reference for notifications: the freedesktop
Desktop Notifications spec, read 2026-12-13:
- urgency-levels.html: "Critical notifications should not automatically expire, as they are things that the user
  will most likely want to know about. They should only be closed when the user dismisses them".
- protocol.html, Notify `expire_timeout`: "The timeout time in milliseconds since the display of the notification
  at which the notification should automatically close." "If -1, the notification's expiration time is dependent
  on the notification server's settings, and may vary for the type of notification." "If 0, never expire."

How the walkthrough ran: a headless session at 1280x720, dark theme, a clean home, the installed shell
(2026-12-12). `scripts/shell-audit.sh` with `CASE=bar | launcher | more | cc | notif` replays it; it needs
`compositor/build-debug` (pointer-client), writes to `./artifacts/shell-ux/`, and takes `NOCTALIA=` / `ANDROMEDA=`
to run builds. The headless session has no NetworkManager, UPower, BlueZ or audio, so Wi-Fi and Bluetooth read
"Off" and the battery footer is hidden; those are test conditions, not gaps.

What already works: the bar islands and the network tooltip; the launcher field, the "Terminal" top hit with Open and
New Window, the calculator row ("= 8" for 2+2*3), the no-result web row, the apps grid with categories, long queries
scrolling in the field, Enter launching the app; the control center tiles and Tab focus; banners in the center
island with the app name, time, two-line body and action buttons, burst stacking with peeks, the unread dot on the
bell; the notification center with groups ("4 More", Clear), the empty "No notifications".

Order: A1 first (a bug against the spec), then A2-A4. One commit per item, each with its check.

## A1. Notifications close before they are shown, and critical ones close at all
**Done 2026-12-13, on main in aec4aeed7 (PR #79): do not build this item.** A2-A4 are still open.

The notif case sends a normal one, a critical one (`-u critical`, no timeout), five chat messages and one with two
actions, all within about two seconds. The newest takes the island and the others queue behind it as peeks
(`shots/critical-then-gone.png`, top). Eight seconds later the island is empty (bottom): the critical "Server
down" and Messages 1-5 were never shown again, though the island would bring each back in turn.
Cause: the manager starts each notification's expiry when it arrives, not when it is shown, and gives the server
default to every urgency:
- `normalizeNotifyExpireTimeout` (`shell/src/notification/notification_manager.h:42-50`) turns -1 into
  `kDefaultNotificationTimeout` (6000 ms) for every urgency, called once at ingress
  (`shell/src/dbus/notification/notification_service.cpp:418`);
- `addOrReplace` sets `expiryTime = scheduleExpiry(now, timeout)` at arrival
  (`notification_manager.cpp:536`, and `:471` on replace); `processExpired` (`:898-902`) closes it with
  `CloseReason::Expired`, which emits `NotificationEvent::Closed` (`:805`), and the island drops the banner
  (`shell/src/shell/live_activity/live_activity_island.cpp:365-368`) whether it was shown, queued or never seen.
- The island already treats critical as sticky (`live_activity_island.cpp:360`, `.sticky = critical || timeout 0`)
  and has its own 5 s banner timer (`island_queue.h`, `advance`), so it never gets to apply either rule.
Fix:
- Urgency decides the server default: -1 with critical urgency means no expiry (as 0); low and normal keep 6000 ms.
  An app's explicit positive timeout is kept, critical included (the spec's "should" covers the default).
- A burst shows the newest only (maintainer pick 2026-12-13): a new banner covers the current one, the covered ones
  stay as peeks behind it, and when the front banner ends (timer, swipe, action) the normal banners behind it end
  with it and stay in the notification center, unread (the bell dot); they are not replayed. A queued critical
  banner is the exception: it shows next. Rejected: playing each in turn (six chat messages keep the top of the
  screen busy for about 30 s); merging into one "Chat · 6 new messages" banner (loses each one's buttons).
- The expiry runs from display: a banner held back by an OSD, a call, a recording, the open center or Do Not
  Disturb is not counting down. One owner for the popup lifetime: the island tells the manager when a banner is
  shown and when it ends (its own end, or the end of the banner covering it), and the manager's expiry starts at
  "shown"; the island's 5 s timer and the manager's deadline become one value (the notification's timeout, default
  6000 ms), so the banner and the D-Bus `NotificationClosed(Expired)` agree. Without any island (island off) the
  toast path keeps today's behaviour, started when the toast appears.
  Rejected: only raising the default timeout (a banner held back by a call still expires unseen); keeping two
  timers and making the island's longer (the app still gets `Expired` for a banner the user never saw).
- A critical banner looks the same as a normal one today (`shots/critical-then-gone.png`, top);
  `BannerItem::critical` (`live_activity_island.h:306`) only lets it show over a fullscreen window. Mark it
  (maintainer pick 2026-12-13): the app glyph tile in `ColorRole::Danger` (`libdesk-ui/src/ui/palette.h`) and a close
  button always shown (it has no timer). It stays in front: a normal banner that arrives meanwhile peeks behind it
  and goes to the center when the critical one is closed. Rejected: a fully red card (harsh; the rulebook keeps
  danger fills for destructive buttons and error badges); the same look that only stays (easy to take for an
  ordinary notification).
- Check: unit tests on the manager: critical with -1 has no expiry; a notification never marked shown does not
  expire; shown at t, it expires at t + timeout. Unit tests on the island queue: ending the front banner ends the
  normal ones behind it and promotes a queued critical one; a normal push does not cover a critical front. The
  notif case: "Server down" is still up after 8 s with the red tile, and the center lists all eight as unread.

## A2. The launcher cannot find settings or quick controls
Typing "wifi", "bluetooth" or "dark mode" gives one row, "Search the web" (`shots/launcher-wifi.png`). "display" puts
scrcpy first and Settings third, as an app (`shots/launcher-display.png`). The rows exist: "/pan wifi" lists "Wi-Fi
· Control Center" (`shots/launcher-pan-wifi.png`), but only behind a prefix nobody types.
Cause: `PanelProvider` (`shell/src/launcher/panel_provider.h`, the Control Center tabs as rows) keeps the default
`defaultIncludeInGlobalSearch() = false` (`shell/src/launcher/launcher_provider.h:85`); quick toggles (Dark Mode,
Night Light, Caffeine, Airplane, Do Not Disturb) have no rows at all; and the Settings window's own search
(`addSettingsSearchResults`, `shell/src/shell/settings/settings_search.cpp`, declared in `settings_content.h:140-142`)
builds its rows straight into the window's Flex, so the launcher cannot reuse it.
Fix:
- Split settings search into a matcher that returns entries with their page (title, page label, page id, entry key)
  and the window's drawing of them; the window keeps its look.
- A Settings provider in global search: section "Settings", row = page glyph, the setting's title, kind "Settings ·
  <page>" (e.g. "Wi-Fi · Settings · Network"); Enter opens the Settings window on that page with the row
  highlighted, the same as a result clicked inside Settings (`openSearchResult`). `settings-open <page>` already
  takes a page (`shell/src/shell/panel/panel_manager.cpp`, `openSettingsWindow(context)`); extend the context to
  carry the row key.
- Quick toggles as rows in global search, section "Controls": glyph, name, kind "On" / "Off"; Enter toggles and the
  launcher stays open so the new state shows; Esc closes (maintainer pick 2026-12-13; rejected: flip and close, which
  gives no confirmation for a state you cannot see, such as Do Not Disturb; opening the Control Center at the switch,
  two steps for a one-tap job); the preview pane (when shown) has the toggle and "Open in Control
  Center". Control Center pages (the `/pan` rows) join global search under the same section.
- Ranking: an exact or prefix match on a setting or control title ranks above an app matched only by its comment
  (scrcpy matched "display" from its description). Section order: Top hit, Apps, Controls, Settings, Files, Actions.
- Check: unit test on the matcher ("wifi" returns the Network page's Wi-Fi entry; "dark" returns the theme mode
  entry); the more case: "wifi" shows a Settings row and the Wi-Fi control, Enter on "Dark Mode" flips the theme
  (the next shot is light) and the row's kind reads "Off", "display" ranks the Displays settings page above scrcpy.

## A3. The notification center offers only the first action
The banner for "Updates ready" shows "Install now" and "Later" (`shots/banner-two-actions.png`); the same
notification in the center shows only "Install now" (`shots/center-one-action.png`). Once the banner is gone the
other actions cannot be reached (Decline on a call, Mark read on mail, Later here).
Cause: the center card asks for one action (`shell/src/shell/notification_center/notification_center_panel.cpp:430-440`,
`namedActions(n, 1)`) where the island asks for three (`live_activity_island.cpp:359`).
- Fix: the card shows up to three named actions in one row, the same set and order as the banner, the first filled
  (accent), the rest secondary; they wrap to a second row only when the labels do not fit (maintainer pick 2026-12-13). Rejected: first action +
  a "…" menu for the rest (one more click for actions the banner already showed openly).
- Check: the notif case's center shot shows "Install now" and "Later"; clicking "Later" sends `ActionInvoked later`
  (notify-send prints `later` in `action.txt`).

## A4. Empty states that say the wrong thing
- The clipboard with no history says "Type to search..." under a tall empty sheet (`shots/clipboard-empty.png`).
  Cause: one empty text for every mode (`shell/src/shell/launcher/launcher_panel.cpp:1537-1544`,
  `launcher.empty.type-to-search` when the query is empty). Fix: an empty clipboard history shows glyph 32 +
  "Nothing copied yet" (body label_1) + "Text and images you copy show up here" (footnote label_2), centred, and the
  sheet shrinks to that height; the same pattern for empty Emoji Recent ("No recent emoji") and GIFs without a
  connection ("Can't reach GIFs" + the reason). "Type to search" stays for modes that need a query.
- The notification center with nothing in it still shows "Clear All" (`shots/center-empty.png`;
  `notification_center_panel.cpp:115`, always added). Fix: hide it when the history is empty.
- Check: the cc case shots `clip-empty` and `nc-empty`.

## Not checked here
The lock screen and overview (other work in progress), the dock beyond its look, Wi-Fi / Bluetooth / sound / battery
pages (no services headless), the light theme, a second output, the vertical bar, Files results in the launcher (no
index daemon headless), notification images and app icons (notify-send sent none), Do Not Disturb.
