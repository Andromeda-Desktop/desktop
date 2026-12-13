# Independent Andromeda apps

Architecture proposal for [desktop #78](https://github.com/Andromeda-Desktop/desktop/issues/78) · 13 December 2026
Reviewed against [desktop 5760b85](https://github.com/Andromeda-Desktop/desktop/tree/5760b85) and its [Link pin eca34e48](https://github.com/Andromeda-Desktop/link/tree/eca34e48). The seven-page architecture draft is the product brief. Only the shared recipe approach has been chosen. Interfaces, commands and budgets below are proposals.

**First proof.** On a clean Mac, install only Viewer. From Finder open a PDF, search for a known phrase and select the match. Open a photo while Viewer is running. On a second clean installation with only Files, press Space on the same PDF, then move to the next item in Files order. Repeat after removing Viewer from a machine that had both. No D-Bus, sibling bundle, login service, developer tools or build paths may be necessary.

## Two decisions that make this repeatable

1. **One product per app.** Keep the same models, commands, layout, tokens and renderer in each build. A native rewrite per OS would require every edit, selection and recovery behavior to be proved separately. Pay for native integration at the boundaries instead.
2. **One recipe per package format.** Each app declares what goes into it. Separate scripts would keep repeating packaging policy. Private bundles cost disk space and require rebuilding affected products when a bundled dependency changes. In return, a user can update or remove any app without breaking another. Retain shared libraries for distribution packages.

```text
Build time
  app definition + existing Meson targets + pinned dependency inputs
          │
          ├── native Linux ── shared libdesk ABI + app module + executable
          └── private build ── executable + private libraries, helpers, data
                                    │
                         Mac app / Flatpak / Windows package
Runtime
  Viewer             Files              Player             Terminal
  tabs, edits        selection, jobs    queue, library     PTY sessions
       └────┬───────────┘                   │                  │
       document preview                 video output       libdesk-term
            └─────────────────┬─────────────┴──────────────────┘
                 libdesk-app + libdesk-ui
              Wayland           Cocoa          Win32 (proof)
                 └── optional Linux integrations via libdesk-system
```

The recipe runs during development and release. Users install the app directly. No launcher, global runtime installer, plugin registry or new daemon. The desktop keeps its existing appd fast path. Link stays in its own repository.

## What an app author supplies

Keep source lists, compilation flags, tests and actual dependency edges in Meson. Use a small build-time definition beside the app for identity, document associations, required components, target combinations and optional packaging extensions. For example, this is the proposed Viewer pilot input, with PDF as the first registered type.

```toml
id = "dev.andromeda.Viewer"
executable = "andromeda-viewer"
documents = ["application/pdf"]
components = ["document-preview"]
targets = ["linux-native", "macos-arm64"]
```

The directory supplies the release unit. The release scripts supply CalVer and revision. Use the existing asset, icon and translation locations by convention. Derive associations for each platform from one list, adding only image types proved by the decoder. Viewer already loads images but its desktop file advertises only PDF. Keep a user's current defaults.

| Input | Owner | Output |
|---|---|---|
| App and target | Existing build tooling reads the definition, checks supported combinations and resolves named components | One build plan shared by local builds and CI. Unknown components, duplicate identities and incomplete targets fail before staging |
| Source and build options | Each app's Meson project and libdesk subprojects | One app entry, installed resources and requested helpers in a clean staging directory |
| Component | Its existing owner, such as andromeda-preview | Host-specific deliverables, runtime assets, licenses and helper compatibility. No app-maintained list of transitive libraries |
| Package format | Shared tooling under tools, existing pkg and debian rules | Native packages or a relocatable private bundle, plus inventory of binaries, loaded modules, data, versions and notices |
| Candidate | Existing release workflows | Signed artifact, digest, update metadata and installed-test evidence for that exact digest |

A packaging extension can contribute **staged files and their roles** before dependency scanning. For example, Terminal supplies ptyd, agentd, shell integration and VT resources. Link supplies its own nested session bundle. Extensions cannot change signing, skip checks or publish. Start with the two actual consumers before generalizing the input. No arbitrary commands in the definition.

**Adding an app is complete** when the existing build discovers it, its direct entry launches, every selected format contains exactly its requirements, and installed tests exercise a real user action. Derive CI matrices and release unit lists from the same definitions. Where a package format needs static metadata, generate it during packaging or compare the built package inventory to the plan. Keep system packages outside the app list.

### Keep three choices independent

- **Host** selects Wayland, Cocoa or Win32 adapters. Replace the current Wayland/else-Cocoa assumption in `libdesk-app/meson.build`. Select Objective-C++ only for Cocoa. Audit common xkbcommon, GIO, GLib poll sources, Unix signals and file descriptors as part of the Win32 proof.
- **Distribution** selects shared or private dependencies. A Wayland Flatpak can run directly with private libdesk. Native Arch, Ubuntu and Debian retain the shared ABI. Both paths reach `desk_app_main`. Preserve the module naming expected by `libdesk-app/src/appd/appd_main.cpp`.
- **Runtime capabilities** select an available provider for each action. The same native Linux binary must work under Andromeda, GNOME and KDE Wayland. Build flags and desktop names cannot establish that a service is running.

## Runtime ownership

| Existing owner | Extend here | Keep outside |
|---|---|---|
| `libdesk-ui/src/platform/display.h`, surfaces and input services | Window lifecycle, scale, seats, pointer and keyboard events, composition, drag and drop, clipboard and rendering surfaces | App commands, file jobs and D-Bus policy |
| `libdesk-app/src/app/desk_app.cpp` and `app_services.h` | Deliver native launch, open and activation events to the existing callbacks. Supply small host adapters for grants, pickers, saving, jobs, notifications and appearance | Document parsing, app-specific decisions and platform handles in portable app code |
| `libdesk-app/src/app/command_table.h` | One label, action, enabled predicate and logical shortcut per command. Dispatch against the focused window | Duplicate native menu handlers and global Ctrl-to-Command rewriting of terminal input |
| `andromeda-preview` | Typed document requests, image decode, bounded results, worker lifetime and transport validation | Tab order, Files navigation, video dependencies in document-only builds |
| `libdesk-app/src/files` | Local file operations and the existing FileOps1 client as alternative providers | A second system-wide jobs service |
| `libdesk-system` | Linux integrations behind Linux targets | Dependencies from portable code, Mac bundles or Windows binaries |

Keep the direction in `docs/modules.toml`. Apps compose preview and libdesk. libdesk-app must never import preview back. The existing module graph allows Linux edges, so also inspect what a portable target actually compiles, dynamically loads and installs. Exercise optional code paths with host development libraries absent.

### Launch and integration loss

1. Acquire the native launch event early. Buffer events until the app is ready, then drain in order through the same open path used for Open, drag and second launch. A single delivered event has one consumer. Two deliberate opens of the same URL remain two events. Suppress an empty initial window when an open is pending.
2. Create a working window with native defaults, accessible controls and a readable solid material. Discover enhancements asynchronously. Bind a mutually supported version of each advertised protocol. For services observe the owner, compatible interface and individual operations. An unknown version enables only demonstrated compatible operations.
3. Keep menus local while registration is pending. Only the current window and provider generation can acknowledge export. On owner loss invalidate pending replies, restore local controls immediately and register live windows with the next owner. Treat theme, glass, launcher actions, search, file jobs and previews independently.
4. Distinguish optional owner loss from session termination. Today `app_services_linux.cpp:27–31` maps a bus disconnect to `sessionLost`, and `desk_app.cpp:218` quits. A shell restart must never take that path. Treat transport loss alone as unavailable services while the display/session remains usable. Actual session termination flushes recoverable state and detaches callbacks.

**A missing provider and a lost reply have different consequences.** Reads can fall back after cancellation. Before dispatch, pick one provider. For appd, forwarding, save, open dialogs and file operations, use the following per-operation model. Only the operation owner changes it.

| Current | Evidence | Next and effect |
|---|---|---|
| Ready | Submit | Sent. Dispatch once with operation identity and provider generation |
| Sent | Explicit refusal before starting | Ready. A different provider may take the action |
| Sent | Definitive result | Confirmed, partial or failed. Record per-item outcomes |
| Sent | Timeout, disconnect, restart or unconfirmed cancellation | Unknown. Stop automatic dispatch and show that completion is unconfirmed |
| Unknown | Authoritative reconciliation with the original job or destination | Confirmed, partial or failed. Without proof retain unknown and offer inspection |
| Terminal result | Duplicate or late event | No change. A new user intent gets a new operation |

Ignore replies for a different operation or generation. Never infer refusal from silence. If an app restarts without a durable provider receipt, refresh visible data and never replay a pending mutation. Cancellation requests stop future work. Acknowledged cancellation reports any items already completed. A new provider may handle the next action.

## The first shared feature is a document

### Access and saving

An open request carries an opaque **file grant** with a display URL, identity and revision where available, allowed operations and a host-owned access lifetime. A display path is insufficient to reopen a document. Hold access until the last consumer releases it. For sandboxed Mac builds, resolve stored [security-scoped bookmarks](https://developer.apple.com/documentation/security/accessing-files-from-the-macos-app-sandbox), refresh stale bookmarks, balance access and request authorization again if needed. Never request full-disk access at startup. A single-file grant does not imply folder access. In particular, replace Viewer’s unconditional sibling scan in `viewer_window.cpp:336–348` with a worker scan only for an authorized folder.

A save takes a snapshot of an edit revision and an expected target revision. The host owns a temporary output and the final replacement. Give the helper only the output handle. Finish, validate, flush and check for conflicts before replacing through the host's safe-save facility. Preserve metadata and link semantics. If a host cannot guarantee safe replacement or the target changed, retain edits and offer Save As. Mark only the committed revision clean. Edits made while saving remain dirty. A failed or uncertain commit never triggers a second write.

Move the existing POSIX save sequence at `viewer_window.cpp:2390–2460` behind this boundary. Also move annotation transport at `annotations.cpp:84`. Windows needs a proven replacement path before enabling writes. Test external modification, existing destination, denied grant, no space, helper death and closing during save.

### Preview contract

```text
Viewer tab or Files selection
  → open(grant, revision) → document session, geometry, supported operations
  → request(session, request ID, operation, bounds) → typed result or error
  → cancel(request ID) / close(session)
```

- Viewer owns tabs, search order, undo and the unsaved edit history. Reuse `document_model` and `tab_set`. Files owns the current selection and next/previous order. Both use one preview client compiled into their own installations.
- Split metadata, region rendering, thumbnails, search, selection, links, outline, edits and serialization into typed operations. A pixel-only API cannot support search or accessible text. Normalize page geometry to document points with explicit orientation and crop transforms. Specify pixel layout, stride, color space and ownership. Reject malformed dimensions, overflow, inconsistent lengths, invalid coordinates and oversized results before use.
- Linux retains the Rust helper, Poppler, glycin, packet sockets and sealed memory validation. Keep `HelperMsg`, file descriptors and mapped buffers in the Linux adapter. Separate configuration of `preview_client_dep` from `preview_media_dep`, the audio module and Quick Look service. They already have different targets but configure together.
- Prototype a private sandboxed [XPC service](https://developer.apple.com/documentation/xpc) with Image I/O and PDFKit on Mac. Start with bounded copies. Give it only selected content. Compare against the Linux corpus before choosing the shipping engine. If fidelity fails, evaluate the same isolated Poppler engine on Mac. A fallback engine must pass the same checks.
- Retain Viewer’s existing render budget and generation checks. Cancel obsolete tiles, searches and selections. Apply a reply only to a live session with matching document revision and request. Release outstanding credits on every failure or close. A helper crash invalidates its sessions, preserves edits in the app and allows explicit recovery against the same revision. Never restart endlessly on a damaged file.
- Verify protected, malformed, rotated, multi-page and large PDFs, images, hit coordinates, zoom, password handling, forms, annotations, printing and export. Reopen saved fixtures with an independent reader and compare the form values and annotation semantics. If fidelity is unknown, keep the original read-only and expose only clearly described export options. Never silently flatten.

### Files and file jobs

`apps/files/src/files_window.cpp:883` currently returns from Quick Look without a bus. Route Space to the shared document client locally, with native Quick Look for suitable types and optional Linux preview integration. Preserve selection when the preview closes. Treat a denied item as a local error. Keep browsing usable.

Extract native primitives from `apps/terminal/src/file_actions_macos.mm` into libdesk-app and move Terminal to that same provider. The current batch returns one error string, rename runs synchronously and Quick Look is a stub. Introduce per-item outcomes, conflict decisions, progress, cancellation and undo receipts only for reversible actions. Use a worker for enumeration and mutations. Route Linux jobs through FileOps1 when compatible, otherwise use a local provider before dispatch.

For a cross-volume move, copy to a temporary destination, verify completion, commit it and recheck the source identity before removing the source. If removal fails, report two copies. If the destination disappears or verification fails, keep the source. Cover symlinks, case-only rename, locked files, Trash recovery, offline drives, cloud placeholders, cancellation and insufficient space. Use native drag data with the correct grant lifetime.

Split portal hosting, FileManager1, privileged access, Unix mount monitoring, Link pages, indexed search, gallery video and terminal pane from basic browsing. Preserve them in integrated builds. An embedded terminal must bring its own required resources through libdesk-term. Standalone installs never register as the desktop portal or replace Finder.

## Delivery order and exit criteria

| Work | What proves it |
|---|---|
| 1. Terminal as the reference consumer | Use the recipe to stage the existing Apple silicon macOS 26+ product. Compare identity, helpers, resources, startup, shell input, PTY reconnect, notifications and updater with the current artifact. Retain Linux appd and direct launches. Remove duplicate staging only after equivalence |
| 2. Viewer on Mac | Finder cold and warm opens, active-window menus, composition, VoiceOver, appearance, native panels, accessible search results and document fidelity. Exercise helper crash and recovery. Ship independently of Files |
| 3. Files on Mac | Run the two-installation proof above. Browse, preview, drag out, copy, move, rename, Trash and recover without another Andromeda product. Unplug a drive mid-copy |
| 4. Player | Keep library and queue models. Isolate `apps/player/meson.build:30–53` Wayland surfaces, EGL, idle inhibition and media dependencies. Prove native video output, hardware decode, audio route changes, media keys, PiP, resume, subtitles, paused idle and codec distribution |
| Parallel Linux work | Install each native app on GNOME and KDE Wayland with no Andromeda session, then on Andromeda. Restart the shell while annotating, export once and reopen. Pilot Viewer Flatpak with portal grants, private helper, GPU and Wayland access, no broad home or bus permission. No X11 claim |
| Parallel Windows experiment | `libdesk-ui/meson.build:71–86` stops after the event loop. Open the existing sample in a real HWND using ANGLE/D3D11. Exercise message dispatch, DPI changes, IME, clipboard, UI Automation, Unicode paths, native dialogs and safe replacement. Prove private x64 install before selecting signed MSIX or an installer |

**Link is a compatibility consumer.** Its pinned `dist/macos/build.sh` already uses the desktop's installed static SDK, bundle tooling and updater. Keep its existing entry points compatible until Link opts in at a new pin. Its own release owns linkd, link-session, permissions and phone protocols. Its Mac test covers a simulated phone, pairing, text, a file, photo listing and mirroring. That leaves real-device permission flows, reconnect after sleep, background helper updates and hardware behavior to prove. Mac selects `wifi_direct_none.rs` and a hotspot path. Advertise only the available transport. A packaging migration alone cannot establish parity.

**Later consumers.** Editor and Calculator exist at the reference revision, although the working checkout used for this review has four apps. Include all six in release planning. Editor needs safe saves and Calculator needs local computation independent of Shell1. A Windows Terminal needs ConPTY and per-user IPC. None blocks the first Mac pilot.

## Packaging and support

1. **Fix installation coupling first on Linux.** At the reference revision `pkg/PKGBUILD:282–288` and `debian/control` make the Preview package conflict with Sushi. Both Viewer and Files pull it in. Separate the document helper and loaders from desktop preview registration and media. Keep the conflict only on the component owning the bus name. Preserve existing integrated installs through package upgrades. Arch Files also requires Terminal, while Debian's direct dependency list differs. Check installed catalogs and pane resources with Terminal absent on both. Verify co-installation with Sushi and unchanged defaults.
2. **Keep the existing release owners.** Extend `tools/macos/bundle-libdesk.sh`, the updater and existing workflows. Replace Terminal-only selection in `.github/workflows/release-apps.yml` with eligible targets. Apply `tools/app-release-gate.sh` to shared Linux artifacts against the actual served Arch and apt indexes. If the ABI differs, hold those packages for the coordinated libdesk release. An independently verified private build can still ship. Fail closed on unavailable evidence. Preserve `tools/repo-check.py` before upload.
3. **Prove the final artifact.** Pin dependencies and helper versions. Inventory transitive libraries, lazy loads, fonts, catalogs, licenses, patches, flags and corresponding sources, especially Poppler data, FFmpeg, libmpv and patched libghostty-vt. For Mac sign nested code then the app with Developer ID, enable hardened runtime, [notarize and staple](https://developer.apple.com/documentation/security/notarizing-macos-software-before-distribution), then test the downloaded distribution. Keep update feeds separate per product and architecture. Generate signed update metadata from the final bytes. Reject wrong-product, corrupt and incompatible updates. Preserve user data across failed update and rollback.
4. **Record evidence per app × host × architecture × format × digest.** Build → native smoke → installed beta → supported. Rebuilding changes the evidence needed. Exercise clean install, second open, update from the last release, failed update, rollback and removal with another app still installed. Include keyboard, screen reader, scaling, light/dark, reduced motion, missing providers and restart. Keep Linux regression results. A cross-build or a package in a feed proves no runtime behavior.

### Perf: proposed pilot limits

Follow the desktop performance rulebook §16. On the HD 520 reference target require cold content within 150 ms, p99 main-thread work ≤4 ms, next-frame input, zero missed frames during interaction and zero idle frames or timer wakeups. Report native Mac and Windows hardware separately. Measure repeated cold and warm starts, p95 frame time, p99 UI work, idle wakeups and peak memory including helpers. Report native footprint separately where PSS is unavailable.

Exercise a 1,000-page PDF, a large photo at maximum zoom and a 100,000-entry folder. Bound per-frame work by visible tiles or rows plus a fixed prefetch margin. Stream directory batches and search on workers. Move blocking work and work over 1 ms off the UI thread. Proposed starting ceilings for each pilot are 512 MiB combined peak PSS, 96 MiB decoded cache within it and 32 MiB outstanding pixel replies. Reserve bytes before dispatch, evict offscreen data first and reduce resolution under pressure. Validate on real machines before adopting these figures. Never raise them to make a failing run pass.

**Proposed acceptance command** — `just app-proof viewer files macos-arm64` runs the installed pilot scenarios and records the performance results for both artifacts. This command does not exist yet. Existing `just modules` and `just core-check` cover source boundaries only. The architecture review supplies no native test, release or performance claim.
