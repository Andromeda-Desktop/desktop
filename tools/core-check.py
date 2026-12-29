#!/usr/bin/env python3
"""Fail when code bypasses a core owner (.agent/TASK-core.md): each rule bans a call pattern outside its owner files.

Today's violations are listed in tools/core-check-allow.txt as "rule path count"; a count may only fall.
--update rewrites the list after a count fell; it refuses when any count rose.
"""
import os
import re
import subprocess
import sys
import tomllib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ALLOW = os.path.join(ROOT, "tools/core-check-allow.txt")
# --staged (the pre-commit hook): check what the commit holds, not other sessions' unstaged edits in the shared tree.
STAGED = "--staged" in sys.argv
CPP = (".c", ".cc", ".cpp", ".h", ".hpp")
CPP_DIRS = ("compositor/src/", "shell/src/", "andromeda-ui/src/", "andromeda-app-kit/src/", "andromeda-services/src/",
            "libdesk-markup/src/", "andromeda-term/src/", "apps/", "portal/src/", "indexer/src/",
            "andromeda-preview/", "session/", "system/")
LINE_COMMENT = re.compile(r"^\s*//.*$", re.M)
E2E = "tests/e2e/"
HARNESS = "compositor/tests/harness/"
SKIP = re.compile(r"(^|/)(tests?|subprojects|build[^/]*)/|_test\.|^shell/src/greeter/|^greeter/")

# id: (why and owner, path prefixes, suffixes, pattern, owner paths exempt from the rule)
RULES = {
    "model-server": ("windows, screens, workspaces, layer surfaces and the scene stand on model/model_context.h and its "
                     "ports",
                     ("compositor/src/chrome/", "compositor/src/layer/", "compositor/src/output/",
                      "compositor/src/scene/", "compositor/src/surface/", "compositor/src/view/", "compositor/src/workspace/"), CPP,
                     r"#\s*include \"server/(?:server|toplevel_thumbnail)\.h\"|(?<!friend )\bclass Server;|\bServer\s*[&*]|\bm_server\b",
                     ()),
    "policy-server": ("input, overview, lock, Xwayland and the managers stand on policy/policy_context.h and ask Server "
                      "through policy/server_requests.h; only Server's own files, the actions and the IPC know it",
                      ("compositor/src/",), CPP,
                      r"#\s*include \"server/server\.h\"|(?<!friend )\bclass Server;|\bServer\s*[&*]|\bm_server\b",
                      ("compositor/src/app/front_door.", "compositor/src/app/main.cpp", "compositor/src/server/actions.",
                       "compositor/src/server/ipc.",
                       "compositor/src/server/ipc_commands.", "compositor/src/server/server.",
                       "compositor/src/server/server_events", "compositor/src/server/server_keybinds.",
                       "compositor/src/server/server_outputs.")),
    "model-overview": ("windows, screens, workspaces and layer surfaces reach the overview through model/overview_port.h",
                       ("compositor/src/layer/", "compositor/src/output/", "compositor/src/view/",
                        "compositor/src/workspace/"), CPP,
                       r"#\s*include \"overview/|\boverview\(\)", ()),
    "model-pointer": ("windows, screens, workspaces and layer surfaces reach the pointer through model/pointer_port.h",
                      ("compositor/src/layer/", "compositor/src/output/", "compositor/src/view/",
                       "compositor/src/workspace/"), CPP,
                      r"#\s*include \"input/cursor(?:_internal)?\.h\"|\bcursor\(\)", ()),
    "model-small": ("windows and screens reach Xwayland, the session lock, still capture, colour management and the "
                    "magnifier through their ports in model/",
                    ("compositor/src/layer/", "compositor/src/output/", "compositor/src/view/",
                     "compositor/src/workspace/"), CPP,
                    r"#\s*include \"(?:xwayland/|lock/|shell_link/still_capture\.h|shell_link/color_manager\.h|"
                    r"assist/magnifier\.h)|(?:->|\.)(?:sessionLock|stillCapture|colorManager|magnifier)\(\)|"
                    r"\b(?:m_server|server|server\(\))(?:->|\.)xwayland\(\)", ()),
    "model-focus": ("windows, workspaces and layer surfaces move keyboard focus through model/focus_port.h",
                    ("compositor/src/layer/", "compositor/src/output/", "compositor/src/view/",
                     "compositor/src/workspace/"), CPP,
                    r"#\s*include \"seat/focus\.h\"|\b(?:m_server|server|server\(\))(?:->|\.)(?:focusView|refocus\w*|"
                    r"deactivateViews|clear(?:Keyboard|Normal)Focus|notifyKeyboard(?:Enter|ClearFocus)|"
                    r"exclusiveKeyboardLayer|viewAt)\(", ()),
    "model-events": ("windows, screens, workspaces and layer surfaces report through model/model_events.h",
                     ("compositor/src/layer/", "compositor/src/output/", "compositor/src/view/",
                      "compositor/src/workspace/"), CPP,
                     r"#\s*include \"server/ipc\.h\"|\bscheduleIpc\w+\(|(?:->|\.)ipc\(\)", ()),
    "blur-mark": ("the scene keys its blur cache; no hand marks (C1)", ("compositor/src/",), CPP,
                  r"markBlurBackgroundDirty|wlr_scene_optimized_blur_mark_dirty", ()),
    "blur-create": ("blur nodes come from SurfaceBlur (C1b)", ("compositor/src/",), CPP,
                    r"\bwlr_scene_blur_create\(", ("compositor/src/scene/surface_blur.cpp",)),
    "fade-draw": ("fade and slide alpha come from scene/effect_draw.h (C2)", ("compositor/src/",), CPP,
                  r"std::sqrt\(\w*[Aa]lpha|m_perBufferFade\s*&&|\blifecycleEffect\([^)]*\)\s*!=\s*nullptr\s*\)?\s*[?;]",
                  ("compositor/src/scene/effect_draw.h",)),
    "shadow-create": ("shadow nodes come from SurfaceShadow and mirrorShadow; HintRect owns the accent glow (C3)",
                      ("compositor/src/",), CPP, r"\bwlr_scene_shadow_create\(",
                      ("compositor/src/scene/surface_shadow.cpp", "compositor/src/chrome/hint_rect.cpp")),
    "comp-bus": ("the compositor talks D-Bus through bus::Client, one async connection per bus on the loop (AR3); "
                 "scanout_keeper is the capped sync hand-off, cli/ runs in its own process", ("compositor/src/",), CPP,
                 r"\bsd_bus_(open\w*|new|default\w*)\s*\(",
                 ("compositor/src/core/loop_bus.cpp", "compositor/src/core/scanout_keeper.cpp", "compositor/src/cli/")),
    "bus-floating": ("a bus callback with a floating slot outlives its owner: use bus::Client keep() or call() (AR3)",
                     ("compositor/src/",), CPP, r"\bsd_bus_\w+_async\(\s*[^,()]+,\s*nullptr\s*,", ()),
    "thread-detach": ("blocking work runs on BlockingPool (andromeda-ui core/blocking_pool.h): capped, counted, joined (AR3); "
                      "app_loop ends the process on its GL-init timeout", CPP_DIRS, CPP,
                      r"^\s*\}\)\.detach\(\);|std::thread\(.*\)\.detach\(\)", ("andromeda-app-kit/src/app/app_loop.cpp",)),
    "wake-fd": ("a thread wakes a loop through sys::WakeFd (andromeda-ui core/sys/sys.h) or DeferredCall; in the compositor "
                "through MainLoopWorker (util/main_loop_worker.h); a binary without either through protocol/event_fd.h "
                "(AR3)", CPP_DIRS, CPP, r"\beventfd\s*\(", ()),
    "event-loop": ("a process without its own loop runs on andromeda-ui PollLoop: GLib work through GlibSource, an fd "
                   "through FdWatch, a timer through Timer; no GMainLoop, epoll or timerfd loop of its own (AR3); "
                   "hang_watch is the thread that looks at a loop that stands still", CPP_DIRS, CPP,
                   r"\bg_main_loop_(?:new|run)\s*\(|\bg_main_context_iteration\s*\(|\bepoll_create1?\s*\(|"
                   r"\btimerfd_create\s*\(", ("compositor/src/server/hang_watch.cpp",)),
    "clipboard-wait": ("clipboard file I/O runs as SharedWorker jobs; only the destructor drain waits (AR3 C9)",
                       ("shell/src/clipboard/",), CPP, r"\.wait(_for|_until)?\(", ()),
    "schedule-frame": ("redraws go through the Output frame owner (C8)", ("compositor/src/",), CPP,
                       r"\bwlr_output_schedule_frame\(", ("compositor/src/output/",)),
    "output-at": ("output under a point via Screens::at (C11)", ("compositor/src/",), CPP,
                  r"\bwlr_output_layout_output_at\(", ("compositor/src/output/screens.cpp",)),
    "glass-raw": ("shell glass goes through glass_surface.h and WaylandSurface::setGlassCards "
                  "(C6)", ("shell/src/",), CPP,
                  r"\bsetGlassMaterial\(|\bsetPaletteTone\(|\bglassMaterial\(", ()),
    "glass-measure": ("the compositor measures behind role glass and sends the ink; only the bare bar, which has no "
                      "glass, reads the backdrop (C6)", ("shell/src/", "andromeda-ui/src/", "apps/"), CPP,
                      r"\bcompactTone\(|\badaptDensity\(|[.>]setBackdropProbe(?:Rect)?\(|[.>]setOnLuminance\(",
                      ("shell/src/shell/bar/bar_instance_state.cpp",)),
    "dsk-create": ("one dsk_surface_v1 per wl_surface: WaylandSurface::dsk() (a second is a protocol error)",
                   CPP_DIRS, CPP, r"make_unique<DskSurfaceClient>|\bnew DskSurfaceClient\b",
                   ("andromeda-ui/src/wayland/surface.cpp",)),
    "shell-timer": ("shell repeats under 1 s or of unknown interval go through the frame host (C5)",
                    ("shell/src/shell/",), CPP, r"\bstartRepeating\(\s*(?!std::chrono::(?:seconds|minutes|hours)\b)([\w:]*)", ()),
    "const-frame-tick": ("needsFrameTick states a fact, never a constant true (C5)", ("shell/src/",), CPP,
                         r"needsFrameTick\(\)[^{;]*\{\s*return\s+true;", ()),
    "hand-spring": ("springs from tokens via Style::spring, motionSpring in the compositor (C11)", CPP_DIRS, CPP,
                    r"\.damping\s*=\s*[\w.:>-]+\.damping\b",
                    ("andromeda-ui/src/render/animation/token_spring.h", "compositor/src/settings/animation_settings.h")),
    "radius-scale": ("radii through Style::scaledRadius, windowCornerRadius in the compositor (C11)", CPP_DIRS, CPP,
                     r"Tokens::\w*[Rr]adius\w*\s*\*|appearance\.cornerRadius\s*\*",
                     ("andromeda-ui/src/ui/style.cpp", "compositor/src/settings/appearance_settings.h")),
    "settings-control": ("a toggle or slider that writes config (setOverride) comes from SettingsControlFactory; "
                         "callback controls on live state use ui:: directly", ("shell/src/shell/settings/",), CPP,
                         r"\bui::(?:toggle|slider)\(\{(?:(?!\}\);)[\s\S]){0,1200}?\bsetOverride\b",
                         ("shell/src/shell/settings/settings_control_factory.cpp",)),
    "shell-string": ("command strings run only through sys::shellArgv (andromeda-ui core/sys; process::shellArgv and "
                     "runShell in andromeda-services) or execShell (compositor core/process) or portal AsyncProcess; fixed "
                     "commands pass argv (C12)", CPP_DIRS, CPP,
                     r"\"(/bin/)?sh\"\s*,\s*\"-l?c\"",
                     ("andromeda-ui/src/core/sys/sys_posix.cpp", "compositor/src/core/process.cpp",
                      "portal/src/dbus/request.cpp")),
    "raw-spawn": ("child processes via andromeda-services process; owners in binaries without it: compositor core/process "
                  "(forkChild, spawnProgram), portable andromeda-ui code core/sys, portal AsyncProcess, indexer Extractor; "
                  "stall_probe's test vfork is a wait in the kernel, not a program (C12)", CPP_DIRS, CPP,
                  r"\b(v?fork|posix_spawnp?)\s*\(",
                  ("andromeda-services/src/core/process/", "compositor/src/core/process.cpp", "andromeda-ui/src/core/sys/",
                   "portal/src/dbus/request.cpp", "indexer/src/extractor.cpp",
                   "compositor/src/output/stall_probe.cpp")),
    "exit-poll": ("child exit by pidfd in andromeda-services process; the compositor reaps in core/process (C12)", CPP_DIRS,
                  CPP, r"\bWNOHANG\b", ("andromeda-services/src/core/process/", "compositor/src/core/process.cpp")),
    "toml-include": ("toml++ through protocol/toml.h (its warning pragmas)", ("compositor/src/", "shell/src/", "andromeda-ui/", "andromeda-app-kit/", "andromeda-services/", "andromeda-term/", "libdesk-markup/",
                     "apps/"), CPP, r"#include\s*<toml\+\+/toml\.hpp>", ("andromeda-ui/protocols/toml.h",)),
    "heap-trim": ("heap trim via heap::releaseFree (protocol/heap.h) or sys::releaseFreeHeap in andromeda-ui (C12)",
                  CPP_DIRS, CPP, r"\bmalloc_trim\s*\(", ()),
    "sync-image": ("Image::load decides sync or async decode (C14)", ("shell/src/",), CPP,
                   r"\b(setSourceFile|setSourceFileAsync|setSourceFileBlurred|reloadSourceFile)\(", ()),
    "logind-sleep": ("suspend comes from SessionActivity (Compositor1.Apps Activity, AR2); System1 alone reads logind "
                     "PrepareForSleep, the compositor only as the fallback without System1", CPP_DIRS, CPP + (".rs",),
                     r"\"PrepareForSleep\"|receive_prepare_for_sleep", ("system/crates/andromeda-system/src/login.rs",
                                          "compositor/src/server/sleep_watch.cpp")),
    "log-owner": ("one logger: protocol/log.{h,cpp}; binaries supply only log_platform hooks (the compositor also its "
                  "wlr bridge)", CPP_DIRS, CPP, r"\bvoid\s+logMessage\s*\(\s*LogLevel[^;]*\)\s*\{", ()),
    "raw-inotify": ("file watching goes through andromeda-ui DirectoryWatcher / FileWatcher; binaries without "
                    "andromeda-ui own one watcher each (compositor config + socket, indexer, agentd, update)",
                    CPP_DIRS, CPP + (".rs",), r"\binotify_(init1?|add_watch|rm_watch)\b|\binotify::|fs::inotify",
                    ("andromeda-ui/src/core/files/directory_watcher.cpp", "compositor/src/config/config_watcher.cpp",
                     "compositor/src/server/socket_recovery.cpp",
                     "indexer/src/live_index.cpp", "system/crates/andromeda-agentd/src/provider.rs",
                     "system/crates/andromeda-update/src/db_watch.rs")),
    "notify-client": ("apps send notifications through AppNotifier (andromeda-app-kit), system crates through "
                      "andromeda_rt::notify; the shell serves them", CPP_DIRS, CPP + (".rs",),
                      r"callMethod(Async)?\(\"(Notify|CloseNotification)\"\)|\"(Notify|CloseNotification)\",",
                      ("andromeda-app-kit/src/app/app_notifier_dbus.cpp", "system/crates/andromeda-rt/src/notify.rs",
                       "shell/src/dbus/notification/")),
    "rust-drop": ("D-Bus and job errors are logged, not dropped (C13)", ("system/", "apps/", "andromeda-preview/"),
                  (".rs",), r"let _ = [^;]*\.await|\.await\.ok\(\)", ()),
    "std-fs-async": ("no blocking file I/O on a daemon's runtime thread: tokio::fs or spawn_blocking (AR3 5e)",
                     ("system/", "apps/", "andromeda-preview/"), (".rs",),
                     r"\bstd::fs::\w+\s*\(|\bPath::new\([^;]*\)\.exists\(\)", ()),
    "peer-cred": ("socket peers are checked by ipc::acceptPeer / checkPeer (protocol/ipc_channel.h) or "
                  "andromeda_rt::ipc (AR4)", CPP_DIRS + ("protocol/",), CPP + (".rs",),
                  r"SOL_SOCKET\s*,\s*SO_PEER(CRED|PIDFD)\b|sockopt::Peer(Credentials|Pidfd)\b",
                  ("protocol/ipc_channel.", "system/crates/andromeda-rt/src/ipc.rs")),
    "unix-socket": ("Unix sockets are made and fds passed through protocol/ipc_channel (listenUnix, connectTo, sendFds, "
                    "recvFds) (AR4); own: the andromeda-ui platform layer, libwayland's socket, sd_notify datagrams, the "
                    "portable terminal (no SOCK_CLOEXEC on macOS)", CPP_DIRS + ("protocol/",), CPP,
                    r"\b(socket|socketCloexec)\s*\(\s*(AF|PF)_(UNIX|LOCAL)\b|\bSCM_RIGHTS\b|\b(sendmsg|recvmsg)\w*\s*\(",
                    ("protocol/ipc_channel.", "andromeda-ui/src/core/sys/", "andromeda-ui/src/wayland/wayland_connection.cpp",
                     "compositor/src/core/process.cpp", "andromeda-term/src/holder_client.", "apps/terminal/src/control_socket.cpp")),
    "secret-wipe": ("secrets are wiped only by util::secureWipe (andromeda-ui core/sys/secure_wipe.h) and held in "
                    "security::SecureBuffer (andromeda-services security/secure_buffer.h) (AR8 D5); askpass links no libdesk",
                    CPP_DIRS + ("protocol/",), CPP, r"\b(explicit_bzero|sodium_memzero|memset_s)\s*\(|volatile\s+char\s*\*",
                    ("andromeda-ui/src/core/sys/sys_linux.cpp", "andromeda-ui/src/core/sys/sys_macos.cpp",
                     "shell/src/askpass/askpass_main.cpp")),
    "bus-credentials": ("a D-Bus caller is identified by busCaller (andromeda-services dbus/caller.h) or "
                        "andromeda_rt::bus::caller; a pid alone names no caller (AR8 D3); the tray reads a pid for a "
                        "label only", CPP_DIRS + ("protocol/", "system/"), CPP + (".rs",),
                        r"GetConnection(UnixProcessID|UnixUser|Credentials)\b|"
                        r"get_connection_(unix_process_id|unix_user|credentials)\b",
                        ("andromeda-services/src/dbus/caller.", "system/crates/andromeda-rt/src/bus.rs",
                         "andromeda-services/src/dbus/tray/tray_service.cpp", "compositor/src/core/bus_caller.cpp")),
    "bus-name": ("the System1, bus-daemon and portal frontend names come from busname:: (protocol/bus_names.h); "
                 "impl portals check the frontend with requirePortalFrontend (dbus/caller.h) (C13, AR8)", CPP_DIRS, CPP,
                 r"\"(org\.andromeda\.System1|org\.freedesktop\.DBus|/org/freedesktop/DBus|"
                 r"org\.freedesktop\.portal\.Desktop)\"", ()),
    "logind-direct": ("logind is reached through LogindService (Inhibit, session lock) or System1 (C13); own owners: "
                      "compositor sleep watch, greeter (GIO launcher), Files vault guard (own GIO main loop)", CPP_DIRS, CPP,
                      r"\"org\.freedesktop\.login1[\".]",
                      ("andromeda-services/src/dbus/logind/logind_service.", "compositor/src/server/sleep_watch.cpp",
                       "shell/src/greeter/", "apps/files/src/vaults.cpp")),
    "owner-watch": ("bus name owners are followed through NameOwnerWatch (andromeda-services dbus/name_owner_watch.h) "
                    "(C13); the compositor has no andromeda-services and keeps its sd-bus matches",
                    CPP_DIRS, CPP, r"uponSignal\(\"NameOwnerChanged\"\)|member='NameOwnerChanged'",
                    ("andromeda-services/src/dbus/name_owner_watch.", "compositor/src/")),
    "reply-drop": ("an async D-Bus reply nothing reads goes to logReply (andromeda-services dbus/reply_log.h): failures "
                   "are logged, not dropped (C13)", CPP_DIRS, CPP,
                   r"uponReplyInvoke\(\[[^\]]*\]\(std::optional<sdbus::Error>[^)]*\)\s*\{\s*\}", ()),
    "uri-codec": ("file URIs, percent escapes and text/uri-list go through protocol/uri.h (C17)", CPP_DIRS,
                  CPP + (".mm",), r"\bg_filename_(to|from)_uri\s*\(|\"text/uri-list\"|\"file://\"\s*\+", ()),
    "key-names": ("chord modifier and key aliases come from key_names:: (protocol/key_names.h); each grammar keeps "
                  "only its own extra tokens (C17)", CPP_DIRS, CPP,
                  r"==\s*\"(ctrl|control|ctl|shift|alt|option|super|logo|win|meta|mod4|esc|del|enter)\"", ()),
    "app-executable": ("apps start through appd: the app is a library, the executable only calls it (C7)",
                       ("apps/",), ("meson.build",), r"^executable\('(andromeda-[\w-]+)'", ()),
    "bare-build": ("justfile builds, tests and reconfigures run through tools/build.sh (slots, dir lock); installs "
                   "use --no-rebuild", ("",), ("justfile",),
                   r"^(?![^#\n]*tools/(?:build|f7)\.sh)[^#\n]*?(?<![\w/.-])(?:ninja\s+-C|meson\s+(?:setup|compile|test"
                   r"|install)\b|meson\s+configure\s+\S+\s+[-\"])(?![^\n]*(?:\buninstall\b|--no-rebuild))", ()),
    "e2e-wait": ("e2e scripts wait through wait_for, poll_for, log_since and wait_log in tests/e2e/wait.sh", (E2E,), (".sh",),
                 r"^\s*(wait_for|poll_for|wait_log|log_since)\s*\(\)", ("tests/e2e/wait.sh",)),
    "e2e-poll": ("a hand retry loop: wait through poll_for or wait_for (tests/e2e/wait.sh) with a function for the step; "
                 "settle loops that compare two reads and the 10 ms first-frame timer are exempt", (E2E,), (".sh",),
                 r"for _ in \$\(seq [^)]*\); do(?:[^\n]*\n){0,4}?[^\n]*\b(?:break|return 0)\b(?:[^\n]*\n){0,2}?[^\n]*\bsleep\b",
                 ("tests/e2e/wait.sh", "tests/e2e/wallpaper_first_frame.sh", "tests/e2e/control_center_vbar.sh",
                  "tests/e2e/default_apps_watch.sh", "tests/e2e/settings_portal.sh")),
    "index-client": ("andromeda-index queries go through IndexClient (andromeda-services system/index_client.h)",
                     CPP_DIRS, CPP, r"andromeda-index\.sock", ("andromeda-services/src/system/index_client.cpp", "indexer/src/")),
    "harness-wait": ("compositor harness checks wait through await_until and its await_* owners in "
                     "compositor/tests/harness/lib.sh", (HARNESS + "checks/",), (".sh",),
                     r"^\s*(wait_for_count|wait_for_windows|wait_for_window_count|wait_for_field|wait_field|"
                     r"wait_for_active|wait_for_focus|wait_for_window|wait_mapped|wait_for_workspace\w*|"
                     r"wait_for_log\w*)\s*\(\)", ()),
    "poll-deadlines": ("per-source poll deadlines live in andromeda-ui PollSchedule (prepare/dispatch/forget); a loop "
                       "keeps no PollSource*-to-time map", CPP_DIRS, CPP,
                       r"<\s*(?:const\s+)?PollSource\s*\*\s*,[^;>]*time_point", ("andromeda-ui/src/core/poll_schedule",)),
    "xdg-dirs": ("HOME-relative XDG base dirs come from protocol/xdg_dirs.h (xdg::configHome, runtimeDir, dataDirs...)",
                 CPP_DIRS + ("protocol/",), CPP,
                 r"getenv\(\"XDG_(?:(?:CONFIG|DATA|STATE|CACHE)_HOME|RUNTIME_DIR|(?:DATA|CONFIG)_DIRS)\"\)", ()),
    "protocol-copy": ("a Wayland protocol XML used by more than one module lives once in protocol/; module protocols/ "
                      "dirs link to it", ("",), ("/protocols/",), r"", ()),
    "main-io": ("a file write blocks its thread for 100s of ms under disk load: write through protocol/async_file_writer.h "
                "(writeFileAsync, runFileOpAsync; the sync owners writeFileReplacing, writeKernelAttribute, writeTextFileAtomic "
                "report a disk write on a running loop at run time), or put the raw write inside a runFileOpAsync, "
                "SharedWorker::post or BlockingPool::run call", ("compositor/src/", "shell/src/", "andromeda-ui/src/", "apps/",
                "andromeda-app-kit/src/", "andromeda-preview/"),
                CPP, r"\bstd::ofstream\b|\b(fsync|fdatasync)\s*\(|\bfopen\s*\([^;]*\"[wa]\+?b?x?\"",
                ("compositor/src/config/generated_file.", "compositor/src/util/private_state_file.",
                 "shell/src/config/atomic_file.", "shell/src/security/encrypted_file_store.", "apps/files/src/state_file.",
                 "andromeda-app-kit/src/app/state_store.", "apps/files/src/exif_date.", "apps/files/src/pdf_save.cpp", "apps/files/src/photo_save.cpp",
                 "apps/player/src/music_library.", "apps/viewer/src/save_file.")),
    "final-path-write": ("a write to the final path leaves a truncated file after a full disk or a crash: replace the file "
                         "whole (writeFileReplacing / writeFileAsync in protocol/async_file_writer.h, writeTextFileAtomic, "
                         "Files writeStateFile, andromeda-app-kit StateStore); sysfs, markers and debug dumps are allowlisted",
                         CPP_DIRS + ("shell/tools/",), CPP,
                         r"\bstd::ofstream\b(?:\s+\w+)?\s*\((?![^,)]*(?i:tmp|temp|part|\.new))",
                         ("shell/src/config/atomic_file.", "apps/files/src/state_file.", "andromeda-app-kit/src/app/state_store.")),
    "toml-wrapper": ("toml++ comes in through protocol/toml.h, which silences its warnings under the project flags",
                     CPP_DIRS + ("shell/tools/", "protocol/"), CPP, r"#include\s*<toml\+\+/", ("protocol/toml.h",)),
    "app-desk-ui": ("apps get andromeda-ui only through andromeda-app-kit's desk_app_dep (AR7)",
                    ("apps/",), ("meson.build",), r"subproject\('andromeda-ui'|\b_?desk_ui_dep\b", ()),
    "defer-this": ("a deferred call that captures this can run after its owner is freed (a tab or window closed in the "
                   "same loop pass): DeferredCall::callLaterIfAlive (andromeda-ui core/deferred_call.h) with the owner's alive "
                   "token; a surface's closed callback is already deferred and dropped with the surface",
                   CPP_DIRS, CPP, r"DeferredCall::callLater\(\s*\[(?![^\]]*(?:[Aa]live|Guard))[^\]]*\bthis\b",
                   ("andromeda-ui/src/core/deferred_call.",)),
    "request-gen": ("a hand-rolled request counter: a late reply applies only while its request is current, through "
                    "LatestRequest (andromeda-ui core/latest_request.h: begin, cancel, current)",
                    CPP_DIRS, CPP, r"\+\+m_\w*(?:Generation|Serial|Seq|Request|Ticket|Epoch)\w*\b",
                    ("andromeda-ui/src/core/latest_request.",)),
    "log-names": ("every log line reaches the log file, and a report holds that file: a user's own words go in as "
                  "Private{...} (protocol/log.h); paths and addresses are hidden without it", CPP_DIRS + ("protocol/",), CPP,
                  r"\b(?:k?[Ll]og(?:ger)?\s*\.\s*(?:debug|info|warn|error)|log(?:Debug|Info|Warn|Error))\s*\(", ()),
    "settings-file": ("a settings or data file that [file] in protocol/settings-scopes.toml does not list: say there which "
                      "part of an exported setup carries it, or that it is never exported (docs/setup-file.md)",
                      CPP_DIRS + ("protocol/",), CPP + (".rs",),
                      r"\"(?:[^\"\n]*/)?([\w.-]+\.(?:toml|jsonl?|enc|conf))\"", ()),
    # Why each file in core-check-allow.txt is not a BoundedCache:
    # lock_screen.h holds one capture per output while the screen is locked; window_switcher.cpp holds the pictures of
    # the cards it shows and drops them when it hides; kitty_images.h holds the textures of the placements on screen;
    # tray_service.h holds the menus of the live tray items; luau_host.h holds the modules require() has loaded, which
    # must stay the same objects; annotation_raster.cpp is libdesk-markup, which links no andromeda-ui (text sizes,
    # emptied at 512); editorconfig.cpp is the editor app's parsed files under its own mutex, emptied at its cap.
    "cache-map": ("a map of textures, decoded images, layouts, measurements or lookups is a cache: use BoundedCache "
                  "(andromeda-ui util/bounded_cache.h), which has a name, a cap and a place in `msg debug-caches`",
                  ("shell/src/", "andromeda-ui/src/", "andromeda-app-kit/src/", "andromeda-services/src/", "andromeda-term/src/",
                   "libdesk-markup/src/", "apps/"), CPP,
                  r"^\s*(?:(?:static|thread_local|mutable|inline)\s+)*std::(?:unordered_)?"
                  r"(?:map<[^;=()]*,[^;=()]*"
                  r"\b(?:\w*Texture(?:Handle)?|\w*Image(?:Data|File)?|ScreencopyImage|PangoLayout|ShapedText|\w*Snapshot|"
                  r"\w*TextMetrics|TypeExtent|ResolvedIcon)\b(?!\s*\*)[^;=()]*>\s+\w+"
                  r"|(?:map|set)<[^;=()]*>\s+\w*(?:[Cc]ache|[Mm]emo(?!ry))\w*)\s*(?:;|\{)", ()),
    "notice-raw": ("a message of the shell names what a tap opens: notify::*, service_notice or "
                   "NotificationManager::addInternal with a ShellNotice; NotificationRequest is for the two D-Bus "
                   "protocols (docs/app-contracts.md)", ("shell/src/",), CPP,
                   r"\baddInternalActionCallback\b|\bNotificationRequest\b|\baddOrReplace\s*\(",
                   ("shell/src/notification/", "shell/src/dbus/notification/")),
    "app-object": ("an object on an app's own bus name is exported in DeskApp::exportObjects, before the first message "
                   "is read (docs/app-contracts.md); the exempt files export for a second name before they request it, "
                   "or hold the object exportObjects makes", ("apps/",), CPP, r"\bsdbus::createObject\b",
                   ("apps/files/src/app_chooser_portal.cpp", "apps/files/src/email_portal.cpp",
                    "apps/files/src/file_manager1.cpp", "apps/files/src/open_folders.cpp",
                    "apps/files/src/picker_portal.cpp", "apps/files/src/print_portal.cpp",
                    "apps/files/src/system_portals.cpp", "apps/player/src/mpris_server.cpp",
                    "apps/terminal/src/control_dbus.cpp")),
    "view-pending": ("the service that owns a value holds Requested<T> (core/requested.h) and views read it; a view keeps "
                     "no pending flag of its own (docs/app-contracts.md)", ("shell/src/shell/", "apps/"), CPP,
                     r"\bm_pending\w*(?:Enabled|On)\b", ()),
}
SCOPES = "protocol/settings-scopes.toml"
UNCLAIMED = set()


def unstaged():
    """--staged: paths whose working-tree text differs from the index; read() takes those from the index."""
    if not STAGED:
        return set()
    out = subprocess.run(["git", "-C", ROOT, "diff-files", "--name-only", "-z"], capture_output=True, text=True, check=True).stdout
    return set(filter(None, out.split("\0")))


UNSTAGED = unstaged()


def read(path):
    if path in UNSTAGED:
        shown = subprocess.run(["git", "-C", ROOT, "show", f":{path}"], capture_output=True)
        return shown.stdout.decode("utf-8", "replace") if shown.returncode == 0 else ""
    return open(os.path.join(ROOT, path), encoding="utf-8", errors="replace").read()


def tracked():
    listed = ["--cached"] if STAGED else ["--cached", "--others", "--exclude-standard"]
    out = subprocess.run(["git", "-C", ROOT, "ls-files", *listed], capture_output=True, text=True, check=True).stdout
    return [p for p in out.splitlines()
            if (not SKIP.search(p) or p.startswith((E2E, HARNESS)) and p.endswith(".sh")) and os.path.isfile(os.path.join(ROOT, p))]


def _span_end(text, start, open_ch, close_ch):
    depth = 0
    for i in range(start, len(text)):
        if text[i] == open_ch:
            depth += 1
        elif text[i] == close_ch:
            depth -= 1
            if depth == 0:
                return i
    return len(text)


def async_hits(text, rx):
    """Matches inside async fn bodies and async blocks, outside spawn_blocking arguments."""
    inside = [(m.end() - 1, _span_end(text, m.end() - 1, "{", "}"))
              for m in re.finditer(r"\basync\s+(?:fn\b[^{;]*|move\s*)?\{", text)]
    blocking = [(m.end() - 1, _span_end(text, m.end() - 1, "(", ")"))
                for m in re.finditer(r"\bspawn_blocking\s*\(", text)]
    return [m.group(0) for m in rx.finditer(text)
            if any(a <= m.start() <= b for a, b in inside) and not any(a <= m.start() <= b for a, b in blocking)]


WORKER_CALL = re.compile(r"\b(?:runFileOpAsync|startDownload|SharedWorker::instance\(\)\.post(?:<[^>]*>)?|BlockingPool::instance\(\)\.run(?:<[^>]*>)?)\s*\(")


def outside_workers(text, rx):
    """Matches outside the argument list of a call that runs its work off the loop thread."""
    spans = [(m.end() - 1, _span_end(text, m.end() - 1, "(", ")")) for m in WORKER_CALL.finditer(text)]
    return [m.group(0) for m in rx.finditer(text) if not any(a <= m.start() <= b for a, b in spans)]


def outside_function(text, rx, name):
    """Matches outside the body of function `name` (the one place a rule allows its pattern)."""
    bodies = [(m.end() - 1, _span_end(text, m.end() - 1, "{", "}"))
              for m in re.finditer(rf"\b{re.escape(name)}\([^()]*\)\s*\{{", text)]
    return [m.group(0) for m in rx.finditer(text) if not any(a <= m.start() <= b for a, b in bodies)]


def whole_seconds(text, name):
    """True when `name` is a constant defined in `text` as std::chrono seconds, minutes or hours."""
    return bool(name) and re.search(rf"\b{re.escape(name)}\s*=\s*std::chrono::(?:seconds|minutes|hours)\(", text) is not None


# What holds a user's own words by its name: file names, titles, typed text, networks, workspaces, events, the login name.
USER_WORDS = re.compile(r"(?<!configRootPath\(\)\.)\bfilename\(\)|\bdisplayName\(\)|\b\w*(?:[Tt]itle|[Ss]sid|[Pp]assage|[Pp]laylist)\b(?!\s*\()|"
                        r"\bm_(?:filter|\w*[Qq]uery|searchText|plainText)\b|\b(?:query(?!->)|typed|keysym|codepoint|calendarName|user)\b|"
                        r"\b\w*[Ww]orkspace\w*(?:\(\))?(?:->|\.)name\b|getenv\(\"USER\"\)")


def log_names(text, rx):
    """Log calls with an argument that names a user's own words outside Private{...}. `x.empty()` and `x.size()` say none."""
    hits = []
    for m in rx.finditer(text):
        call = re.sub(r'"(?:\\.|[^"\\\n])*"', lambda s: s[0] if s[0] == '"USER"' else '""', text[m.end() - 1:m.end() + 3000])
        call = call[:_span_end(call, 0, "(", ")")]
        for hidden in iter(lambda: re.search(r"\bPrivate(?:Quotes)?\{", call), None):
            call = call[:hidden.start()] + call[_span_end(call, hidden.end() - 1, "{", "}") + 1:]
        if USER_WORDS.search(re.sub(r"[\w.>-]+(?:\.|->)(?:empty|size|length|has_value)\(\)", "", call)):
            hits.append(m.group(0))
    return hits


def claimed_files():
    """The file names that [file] in the scopes data lists."""
    listed = tomllib.loads(read(SCOPES)).get("file", {})
    return {os.path.basename(path) for paths in listed.values() for path in paths}


def scan():
    found = {}
    files = tracked()
    claimed = claimed_files()
    xml_names = [os.path.basename(p) for p in files if re.match(r"(protocol|[\w-]+/protocols)/[^/]+\.xml$", p)]
    for rule, (_, dirs, suffixes, pattern, owners) in RULES.items():
        rx = re.compile(pattern, re.M)
        for path in files:
            if rule == "protocol-copy":
                if path.endswith(".xml") and "/protocols/" in path and not os.path.islink(os.path.join(ROOT, path)) \
                        and xml_names.count(os.path.basename(path)) > 1:
                    found[(rule, path)] = 1
                continue
            if not path.startswith(dirs) or not path.endswith(suffixes) or path.startswith(owners):
                continue
            full = os.path.join(ROOT, path)
            if os.path.islink(full) and os.path.relpath(os.path.realpath(full), ROOT).startswith(owners):
                continue
            text = read(path)
            if path.endswith(CPP):
                text = LINE_COMMENT.sub("", text)
            if rule == "std-fs-async":
                hits = async_hits(text, rx)
            elif rule == "main-io":
                hits = outside_workers(text, rx)
            elif rule == "log-names":
                hits = log_names(text, rx)
            elif rule == "clipboard-wait":
                hits = outside_function(text, rx, "ClipboardService::drainPendingWrites")
            elif rule == "app-object":
                hits = outside_function(text, rx, "exportObjects")
            elif rule == "shell-timer":
                hits = [m for m in rx.finditer(text) if not whole_seconds(text, m.group(1))]
            elif rule == "settings-file":
                hits = [name for name in rx.findall(text) if name not in claimed]
                UNCLAIMED.update(hits)
            else:
                hits = rx.findall(text) if rule != "app-executable" else [
                    m.group(1) for m in rx.finditer(text) if f"shared_library('{m.group(1)}'" not in text]
            if hits:
                found[(rule, path)] = len(hits)
    return found


def load():
    allow = {}
    if os.path.exists(ALLOW):
        for line in read(os.path.relpath(ALLOW, ROOT)).splitlines():
            if line.strip() and not line.startswith("#"):
                rule, path, count = line.split()
                allow[(rule, path)] = int(count)
    return allow


def write(found):
    with open(ALLOW, "w") as f:
        f.write("# core-check allowlist: rule path count. Counts only fall; tools/core-check.py --update after a fix.\n")
        for (rule, path), count in sorted(found.items()):
            f.write(f"{rule} {path} {count}\n")


def main():
    found, allow = scan(), load()
    if "--init" in sys.argv:
        write(found)
        print(f"core-check: wrote {len(found)} entries")
        return 0
    rose = {k: v for k, v in found.items() if v > allow.get(k, 0)}
    fell = {k: v for k, v in allow.items() if found.get(k, 0) < v}
    for (rule, path), count in sorted(rose.items()):
        print(f"core-check: {path}: {rule} x{count} (allowed {allow.get((rule, path), 0)}): {RULES[rule][0]}")
    if rose:
        if UNCLAIMED:
            print(f"core-check: not listed in {SCOPES}: {', '.join(sorted(UNCLAIMED))}")
        return 1
    if fell and "--update" in sys.argv:
        write(found)
    elif fell:
        print(f"core-check: {len(fell)} counts fell; tighten with tools/core-check.py --update")
    total = sum(found.values())
    print(f"core-check: ok, {total} allowlisted violations in {len(RULES)} rules")
    return 0


if __name__ == "__main__":
    sys.exit(main())
