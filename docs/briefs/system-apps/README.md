# Brief: system apps rework (Player, global app menu, new system apps)

For an agent working in this repo. Written 2026-12-12 from the user's feedback. Read `docs/briefs/rules.txt` first (the repo rules; CLAUDE.md and
docs/*.md are not on GitHub): they win over this brief (build through `just`, one owner per
concern, UI values only from tokens, mockup before UI code, no push or release without the user's go).

Three tracks. Keep A and B in separate branches and PRs; the user asked for them to be tracked apart.

## A. Player (`apps/player`, app id `dev.andromeda.Player`)

User's words: "Playback feels laggy. Check where the lag comes from before changing the rendering path."
"Audio and subtitle controls are missing or too hard to find." "The UI feels too basic and visually unfinished."
"In most part this flickers, the seekbar bugs out." "The UI is basic too, that's still a thing."

### A1. Measure the lag (first, before any render change)
- Measure 1080p60 and 4K60, windowed and fullscreen, on a real display: dropped frames (`frame-drop-count`,
  `vo-delayed-frame-count`, `mistimed-frame-count`), `hwdec-current`, `display-fps`, and how fast play, pause and a
  scrub respond. Compare with stock `mpv` on the same clip in the same session.
- Scripts: `docs/briefs/system-apps/player-lag/` (`measure.sh CLIP [fullscreen]`; mpv stats over
  `ANDROMEDA_PLAYER_MPV_OPTIONS=input-ipc-server=<sock>`; times D-Bus calls into the app loop).
- Already measured (2026-12-12, Arrow Lake iGPU, iHD VA-API):
  - hardware decode works: `hwdec-current = vaapi` for H.264 1080p60 and HEVC 2160p60.
  - headless and nested sessions are NOT valid for frame drops: stock mpv drops as much as ours there (headless
    10-17 per 8 s for both; nested 330-375 per 8 s for both). `display-fps` is null in both. Use a real output.
  - the app loop answers D-Bus at p95 13-20 ms while video plays (stock mpv 6 ms, paused 6 ms).
- Suspects, to confirm by measurement, not to fix blind:
  - `apps/player/src/video_surface.cpp` `render()` calls `mpv_render_context_render` on the UI loop with the
    default `MPV_RENDER_PARAM_BLOCK_FOR_TARGET_TIME = 1`: it blocks the loop up to `video-timing-offset` (50 ms)
    per frame (`/usr/include/mpv/render.h`, param 12). Options: a render thread, or block 0 and wait for
    `mpv_render_frame_info.target_time` ourselves.
  - mpv never learns the display rate (`display-fps` null), so `video-sync=display-*` cannot run; frames are paced
    only by `wl_surface.frame` after each swap.
  - fullscreen scanout/overlay: the video subsurface is XRGB8888 and opaque, but check the compositor puts it on
    a plane (`wlr_output_layer_state.accepted`) and does not composite the UI over it every frame.

### A2. Seek bar flicker and stray glyph (user screenshot: a lone "|◀" glyph floats over the video above the bar)
- `PlayerApp::updateTransport` (`player_app.cpp:451`) writes `m_seek->setValue()` once a second, also while the
  user drags; the slider seeks only `onDragEnd` (`player_app.cpp:1052`), so the knob jumps back mid-drag.
- The control bar is part of the layout: showing or hiding it changes the video pane's height
  (`player_app.cpp:996`), which moves and resizes the video subsurface (`VideoSurface::setGeometry` ->
  `wl_egl_window_resize`) on every show/hide. Controls must float over the video (the D9 design does this anyway).
- Pause, play and show/hide call `requestRebuild()` on the whole window; check what redraws each time.
- Find where the stray glyph comes from (skip-back button? a stale node over the transparent body?).

### A3. Audio and subtitle tracks
- Today: one subtitle button that cycles tracks (`mpv_player.cpp` `cycleSubtitles`); no audio track UI.
- Wanted: a track menu that shows the active audio and subtitle track, switches either, turns subtitles off,
  adds an external subtitle file, without leaving playback. Read `track-list` from mpv (type, id, lang, title,
  selected, external).

### A4. UI redesign (design first, user picks)
- Picked direction D9 "Immersive" (user, 2026-11-08), mockup `docs/briefs/system-apps/d9-media.html` (open it from a checkout):
  - one 720-wide floating glass control capsule that fades 2 s after the last pointer move. It holds a scrubber
    (chapter gaps, buffered range, hover thumbnail with the chapter name), play, ±10 s, time, volume, Subtitles,
    Chapters, PiP and Fullscreen.
  - subtitles sit above the capsule while it shows.
  - the subtitle menu lists embedded tracks, `.srt` files next to the video and "Add Subtitle File…", then the
    audio tracks.
  - PiP is a window above all others, 320 × 180, r 12, with controls on hover; drag it to a corner.
- Order (rules.txt): mockup, spec, build, then a 1:1 screenshot compare with the mockup crop before commit. Glass
  and sizes come from `protocol/glass_material.h` and `protocol/design-tokens.toml` only; it must work at any
  `ui_scale`. Show the user the mockup before building.
- Older gaps to fold in: chapters, speed (MPRIS Rate fixed at 1.0), repeat, visible volume, audio output picker.

### A5. Opening media from Files
- Opening an image or video in Files opens the default app (Photos or Player), and Files stays where it was
  browsing. In-place preview stays a separate action.
- Super+E opens Files as a floating window (good for drag and drop). Photos and Player must not be forced to float
  (commit 54d04aec2 removed their placement rule: check what still differs).

## B. Global app menu (GitHub issue #26, VLC)

User's words: "Fix the global menu service properly. In the macOS-style layout, the focused app's actual menus
should show up in the top bar and work. In standard Andromeda mode, give those menus an obvious place in the top
bar without copying macOS or adding a generic rail. Keep the activity island." "A fallback that keeps menus inside
the app is useful ... but it isn't the whole fix." "Switch layouts and switch between two VLC windows without
restarting, and verify Audio and Subtitle actions go to the right window."

Code: registrar `libdesk-system/src/dbus/appmenu/app_menu_registrar.cpp`; menu resolver
`shell/src/shell/bar/widgets/app_menu_source.cpp`; DBusMenu client `dbus_menu_client.cpp`; top bar widget
`window_menu_widget.cpp`; compositor side `compositor/src/server/app_menu.cpp`.

What the 2026-12-10 commits did (4437580d3, 81dc35209): the shell owns `com.canonical.AppMenu.Registrar` only while
a bar shows app menus, and matches a Wayland window to a registration by process when that process registered
exactly one menu. The user's new feedback reverses both accepted costs (restart after a layout switch, one menu per
process).

Facts from Qt and VLC source (checked 2026-12-12; cite them in the PR):
- Stock VLC 3.0.x starts Qt with `-platform xcb` when built with X11 (`modules/gui/qt/qt.cpp:372-376,456-461`), so
  it always runs on Xwayland and registers a real X11 window id. Without an X display its Qt UI does not load.
- Qt decides once per process whether to use the global menu (a function-level static around
  `isServiceRegistered`, `qgenericunixthemes.cpp`); nothing watches the registrar name. Dropping the name later
  leaves running apps with a hidden in-window bar and no menu. So: own the registrar for the whole session, and
  give every layout a place for menus.
- Qt registers on each show of the menubar's window (`UnregisterWindow`, then `RegisterWindow` with a new
  `/MenuBar/N` path; QTBUG-58723). Hiding does not unregister. Clean up when the app's bus name drops.
- One `QDBusMenuBar` per `QMenuBar`: two windows give two paths.
- Qt 6.9+ on xcb also writes `_KDE_NET_WM_APPMENU_SERVICE_NAME` and `_KDE_NET_WM_APPMENU_OBJECT_PATH` on the X
  window (`qxcbintegration.cpp:580-596`). These bind the menu to the window without the registrar.
- Native Wayland Qt 6.9+ uses `org_kde_kwin_appmenu` (`set_address` per `wl_surface`) when the compositor
  advertises `org_kde_kwin_appmenu_manager`. Without it, the in-window bar is hidden and the menu is registered
  nowhere. Wayland Qt 5 and Qt ≤6.8 send a counter id (1, 2, ...) that cannot be mapped to a surface.
- VLC builds its Playback, Audio, Video, Subtitle and View menus on `aboutToShow` (`menus.cpp:292-296`).
  `AboutToShow` must reach the app before `GetLayout` for each submenu, or they come back empty (the shell calls
  it on open, `dbus_menu_client.cpp:155`; verify the order for top-level menus).

Steps:
1. Reproduce here: VLC on Xwayland (stock), both layouts. Trace `RegisterWindow`, `GetLayout`, `AboutToShow` and
   `Event` with `dbus-monitor`. The issue saw a matching XID and still no menus, so the fault is in lookup,
   refresh or load: find which, with `file:line`.
2. Routing per window, not per process: X11 id from the compositor's Xwayland window -> registration; the
   `_KDE_NET_WM_APPMENU_*` properties; `org_kde_kwin_appmenu` in the compositor for native Wayland Qt 6.9+.
3. Design the menu's place in the standard layout's top bar (mockup, user picks; not a macOS copy, not a generic
   rail; the activity island stays).
4. Fallback for apps the shell cannot serve.
5. Verify: VLC on Xwayland, a native Qt 6 app on Wayland, both layouts, a live layout switch, two VLC windows
   (two processes; `--no-one-instance`), Audio and Subtitle actions reach the right window, stale menus drop.

## C. New system apps (user pick 2026-12-12), after A and B
Calculator (own brief, design picked: `docs/briefs/calculator/README.md`), Text Editor (own brief: `docs/briefs/text-editor/README.md`), Clock / Calendar. Each starts with a mockup and a user pick (`docs/design/rulebook.html`
is the only design source). Text Editor scope and the text-engine plan: rules.txt (docs/apps.md §6) (P9, P10). Every app
spec has a `Perf:` block before code; every libdesk app starts through the `andromeda-appd` zygote.
