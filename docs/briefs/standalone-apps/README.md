# Independent Andromeda apps

**One app definition → shared build and release recipe → one independently installable product.** Keep the same app code on every host. Put frame scheduling and resource ownership in libdesk, native behavior in the host adapters and backdrop rendering in the compositor that owns the scene. Andromeda gets the shared improvements directly, including in the shell where it uses those paths.

| Read this first | Decision or deliverable |
|---|---|
| [Performance and blur](foundation/README.md) | First implementation priority. Keep the redesign and current material choices. Prove a mixed window on Andromeda before adopting the recipe |
| [Implementation plan](implementation/README.md) | Component ownership, hidden dependencies, build inputs, migration order, failure handling and release evidence |
| [Rendering audit](#rendering-audit-and-revised-rollout) | Source findings for each app and the checks that would establish smoothness |
| [Viewer results](foundation/README.md#viewer-geometry-evidence) | The only product change so far is a separate local Viewer fix. Hardware presentation and blur measurements are deferred |

Architecture proposal for [desktop #78](https://github.com/Andromeda-Desktop/desktop/issues/78) · 13 December 2026
Reviewed against [desktop main 4433becb1](https://github.com/Andromeda-Desktop/desktop/tree/4433becb1), its [Link pin eca34e48](https://github.com/Andromeda-Desktop/link/tree/eca34e48) and [Link main c99e410](https://github.com/Andromeda-Desktop/link/tree/c99e410). The app and libdesk trees match the draft's 5760b85 reference. The seven-page architecture draft is the product brief. The shared recipe is chosen. Interfaces, commands and pilot memory budgets remain proposals.

**First standalone proof.** On a clean Mac, install only Viewer. From Finder open a PDF, search for a known phrase and select the match. Open a photo while Viewer is running. On a second clean installation with only Files, press Space on the same PDF, then move to the next item in Files order. Repeat after removing Viewer from a machine that had both. No D-Bus, sibling bundle, login service, developer tools or build paths may be necessary.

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
       document preview                 video output       andromeda-term
            └─────────────────┬─────────────┴──────────────────┘
                 andromeda-app-kit + andromeda-ui
              Wayland           Cocoa          Win32 (proof)
                 └── optional Linux integrations via andromeda-services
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

- **Host** selects Wayland, Cocoa or Win32 adapters. Replace the current Wayland/else-Cocoa assumption in `andromeda-app-kit/meson.build`. Select Objective-C++ only for Cocoa. Audit common xkbcommon, GIO, GLib poll sources, Unix signals and file descriptors as part of the Win32 proof.
- **Distribution** selects shared or private dependencies. A Wayland Flatpak can run directly with private libdesk. Native Arch, Ubuntu and Debian retain the shared ABI. Both paths reach `desk_app_main`. Preserve the module naming expected by `andromeda-app-kit/src/appd/appd_main.cpp`.
- **Runtime capabilities** select an available provider for each action. The same native Linux binary must work under Andromeda, GNOME and KDE Wayland. Build flags and desktop names cannot establish that a service is running.

## Runtime ownership

| Existing owner | Extend here | Keep outside |
|---|---|---|
| `andromeda-ui/src/platform/display.h`, surfaces and input services | Window lifecycle, scale, seats, pointer and keyboard events, composition, drag and drop, clipboard and rendering surfaces | App commands, file jobs and D-Bus policy |
| `andromeda-app-kit/src/app/desk_app.cpp` and `app_services.h` | Deliver native launch, open and activation events to the existing callbacks. Supply small host adapters for grants, pickers, saving, jobs, notifications and appearance | Document parsing, app-specific decisions and platform handles in portable app code |
| `andromeda-app-kit/src/app/command_table.h` | One label, action, enabled predicate and logical shortcut per command. Dispatch against the focused window | Duplicate native menu handlers and global Ctrl-to-Command rewriting of terminal input |
| `andromeda-preview` | Typed document requests, image decode, bounded results, worker lifetime and transport validation | Tab order, Files navigation, video dependencies in document-only builds |
| `andromeda-app-kit/src/files` | Local file operations and the existing FileOps1 client as alternative providers | A second system-wide jobs service |
| `andromeda-services` | Linux integrations behind Linux targets | Dependencies from portable code, Mac bundles or Windows binaries |

Keep the direction in `docs/modules.toml`. Apps compose preview and libdesk. andromeda-app-kit must never import preview back. The existing module graph allows Linux edges, so also inspect what a portable target actually compiles, dynamically loads and installs. Exercise optional code paths with host development libraries absent.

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

Extract native primitives from `apps/terminal/src/file_actions_macos.mm` into andromeda-app-kit and move Terminal to that same provider. The current batch returns one error string, rename runs synchronously and Quick Look is a stub. Introduce per-item outcomes, conflict decisions, progress, cancellation and undo receipts only for reversible actions. Use a worker for enumeration and mutations. Route Linux jobs through FileOps1 when compatible, otherwise use a local provider before dispatch.

For a cross-volume move, copy to a temporary destination, verify completion, commit it and recheck the source identity before removing the source. If removal fails, report two copies. If the destination disappears or verification fails, keep the source. Cover symlinks, case-only rename, locked files, Trash recovery, offline drives, cloud placeholders, cancellation and insufficient space. Use native drag data with the correct grant lifetime.

Split portal hosting, FileManager1, privileged access, Unix mount monitoring, Link pages, indexed search, gallery video and terminal pane from basic browsing. Preserve them in integrated builds. An embedded terminal must bring its own required resources through andromeda-term. Standalone installs never register as the desktop portal or replace Finder.

## Delivery order and exit criteria

The [foundation sequence](foundation/README.md#3-prove-the-design-before-broad-adoption) precedes the product rollout below. Prove input, presentation, resource lifetime and visible blur work on existing apps first.

| Work | What proves it |
|---|---|
| 1. Terminal as the reference consumer | Use the recipe to stage the existing Apple silicon macOS 26+ product. Compare identity, helpers, resources, startup, shell input, PTY reconnect, notifications and updater with the current artifact. Retain Linux appd and direct launches. Remove duplicate staging only after equivalence |
| 2. Viewer on Mac | Finder cold and warm opens, active-window menus, composition, VoiceOver, appearance, native panels, accessible search results and document fidelity. Exercise helper crash and recovery. Ship independently of Files |
| 3. Files on Mac | Run the two-installation proof above. Browse, preview, drag out, copy, move, rename, Trash and recover without another Andromeda product. Unplug a drive mid-copy |
| 4. Player | Keep library and queue models. Isolate `apps/player/meson.build:30–53` Wayland surfaces, EGL, idle inhibition and media dependencies. Prove native video output, hardware decode, audio route changes, media keys, PiP, resume, subtitles, paused idle and codec distribution |
| Parallel Linux work | Install each native app on GNOME and KDE Wayland with no Andromeda session, then on Andromeda. Restart the shell while annotating, export once and reopen. Pilot Viewer Flatpak with portal grants, private helper, GPU and Wayland access, no broad home or bus permission. No X11 claim |
| Parallel Windows experiment | `andromeda-ui/meson.build:71–86` stops after the event loop. Open the existing sample in a real HWND using ANGLE/D3D11. Exercise message dispatch, DPI changes, IME, clipboard, UI Automation, Unicode paths, native dialogs and safe replacement. Prove private x64 install before selecting signed MSIX or an installer |

**Link is a compatibility consumer.** Its pinned `dist/macos/build.sh` already uses the desktop's installed static SDK, bundle tooling and updater. Keep its existing entry points compatible until Link opts in at a new pin. Its own release owns linkd, link-session, permissions and phone protocols. Its Mac test covers a simulated phone, pairing, text, a file, photo listing and mirroring. That leaves real-device permission flows, reconnect after sleep, background helper updates and hardware behavior to prove. Mac selects `wifi_direct_none.rs` and a hotspot path. Advertise only the available transport. A packaging migration alone cannot establish parity.

**Later consumers.** Editor and Calculator exist at the reference revision. Include all six in release planning. Editor needs safe saves and Calculator needs local computation independent of Shell1. A Windows Terminal needs ConPTY and per-user IPC. None blocks the first Mac pilot.

## Packaging and support

1. **Fix installation coupling first on Linux.** At the reference revision `pkg/PKGBUILD:282–288` and `debian/control` make the Preview package conflict with Sushi. Both Viewer and Files pull it in. Separate the document helper and loaders from desktop preview registration and media. Keep the conflict only on the component owning the bus name. Preserve existing integrated installs through package upgrades. Arch Files also requires Terminal, while Debian's direct dependency list differs. Check installed catalogs and pane resources with Terminal absent on both. Verify co-installation with Sushi and unchanged defaults.
2. **Keep the existing release owners.** Extend `tools/macos/bundle-libdesk.sh`, the updater and existing workflows. Replace Terminal-only selection in `.github/workflows/release-apps.yml` with eligible targets. Apply `tools/app-release-gate.sh` to shared Linux artifacts against the actual served Arch and apt indexes. If the ABI differs, hold those packages for the coordinated libdesk release. An independently verified private build can still ship. Fail closed on unavailable evidence. Preserve `tools/repo-check.py` before upload.
3. **Prove the final artifact.** Pin dependencies and helper versions. Inventory transitive libraries, lazy loads, fonts, catalogs, licenses, patches, flags and corresponding sources, especially Poppler data, FFmpeg, libmpv and patched libghostty-vt. For Mac sign nested code then the app with Developer ID, enable hardened runtime, [notarize and staple](https://developer.apple.com/documentation/security/notarizing-macos-software-before-distribution), then test the downloaded distribution. Keep update feeds separate per product and architecture. Generate signed update metadata from the final bytes. Reject wrong-product, corrupt and incompatible updates. Preserve user data across failed update and rollback.
4. **Record evidence per app × host × architecture × format × digest.** Build → native smoke → installed beta → supported. Rebuilding changes the evidence needed. Exercise clean install, second open, update from the last release, failed update, rollback and removal with another app still installed. Include keyboard, screen reader, scaling, light/dark, reduced motion, missing providers and restart. Keep Linux regression results. A cross-build or a package in a feed proves no runtime behavior.

## Rendering audit and revised rollout

**Start on the desktop.** Establish the remote builds as the reference for appearance and interaction. Fix the shared Viewer and Files costs on Linux before carrying the same work into the Mac release. Keep the Windows host proof independent. Treat the redesigned controls, keyboard behavior, motion and accessibility as part of the product. An optimization that breaks any of them fails.

### Evidence and priority

Two CPU microbenchmarks used the unmodified model and damage code from desktop `4433becb1` on an Intel Core Ultra 7 255H, GCC 16.2.1, C++23, -O3, separate translation units. No GPU was available. These are measurements of individual operations. They do not establish presented frame times, native performance or an improvement after a fix.

| Viewer geometry work | 100 pages | 500 pages | 1,000 pages | 2,000 pages |
|---|---:|---:|---:|---:|
| Current initial sizing, median ms | 0.115 | 2.774 | 3.608 | 14.263 |
| Current initial sizing, p95 ms | 0.382 | 3.669 | 3.712 | 14.299 |
| Synthetic mixed sizes, median ms | 0.071 | 1.762 | 7.063 | 28.211 |

Reproduce with `DocumentModel` at 960 px viewport width, 612 × 792 pt default, fit width. Measure one loop over `pageBox(i)` to find maximum width followed by a second over all boxes consuming width and height. Assert the resulting dimensions. Exclude setup and three warmups, then take 31 samples. The synthetic variant uses zoom 1 with explicit sizes and every seventh page landscape. It exercises a model capability. The current open path initializes from the first page and has no production caller of `setPageSize`. Do not attribute the difference between these two fixtures to orientation alone.

These first-run numbers varied substantially. A combined harness repeated the 1,000-page cases at 10.191 ms for current sizing and 2.475 ms for mixed sizing. CPU placement and clock were uncontrolled. Use the measurements to prioritize investigation, never as a fixed speed ratio. The code establishes the growth directly. Two complete passes for N pages visit 3N² − N width and preceding-height entries, or 2,999,000 at 1,000 pages. Measure production frames on a controlled host before setting a baseline.

#### 1. Viewer page lookup on the remote revision

The geometry and tile range changes below are implemented locally in `0397088c0`. See [before and after measurements](foundation/README.md#viewer-geometry-evidence). Scene reuse, stable anchors during late size changes, horizontal pan scheduling and search remain proposed work.

- **Path.** `apps/viewer/src/viewer_window.cpp:502–508,585–695,1274–1280` sends a scroll through the page queue into `queueTiles`. Even below the tile threshold it finds the widest page and visits every box before rejecting distant pages. The thumbnail sidebar adds another walk. In `document_model.cpp:66–108` each box sums preceding heights and rescans widths. This is quadratic work on the input path. At 1,000 pages the current two passes alone consume about 90% of the 4 ms allowance. At 120 Hz a whole display interval is 8.33 ms.
- **Geometry owner.** Keep the math in DocumentModel. Use direct arithmetic for uniform sizes. For mixed pages index cumulative heights in document points, keep gaps in logical pixels, cache the actual widest width separately from viewport width and locate the first visible page by binary search. Update when dimensions change. Anchor by page and local position so late dimensions, rotation, scale and zoom do not jump. Use high precision for long offsets and local coordinates for drawing.
- **Scene owner.** `buildPages` and `buildThumbs` at 1642 and 2059 allocate nodes per page. Reuse libdesk's variable-height VirtualListAdapter and recycled slots. Let it consume the model's geometry so a zoom does not trigger a second full height scan. Retain only visible and overscan slots. Pin active pointer capture and focus until released. Expose the full logical document to accessibility. Reconcile only entering and leaving pages, keeping the current pinch transform until its final commit. Route both pan axes through one visible-region update per frame. Horizontal scrolling currently updates only the offset at 1729. Test a horizontal-only pan beyond the tile margin.
- **Search.** Each page reply calls `refreshMarks` at 1083, which walks every layer and removes and recreates marks at 828–844 and 907–913. Accumulate hits in order, refresh only changed visible layers and the old and new active match, and publish progress once per frame. Keep the first match responsive and make navigation work before the full scan finishes.
- **Proof.** Compare 100, 1,000 and 10,000 pages with identical viewports, with and without thumbnails, including end jumps, tracked selection, zoom, late page sizes and search during scroll. Count page queries and live nodes. A fixed viewport must have bounded live nodes and no whole-document walk per input event. Check page hit tests, focus, highlights and final sharpness against the reference.

#### 2. Stop copying and uploading whole images during scene construction

Viewer asks for an 8192-square decode bound and keeps the returned owner (`viewer_window.cpp:73,350–361,1477–1481`). `Image::setSourceRaw` copies even tight RGBA into a temporary vector, uploads, then copies again for recovery (`andromeda-ui/src/ui/controls/image.cpp:51–54,452–484,555–563`). A returned 8192 × 8192 RGBA8 image would occupy 256 MiB per copy, up to 768 MiB of simultaneous CPU pixel storage before GPU storage. This is capacity arithmetic, not observed PSS. It contradicts the original pilot budget.

Request a display-sized first image in physical pixels, then refine visible regions. Keep one immutable validated pixel owner or a recoverable source grant. Bind the existing external texture path for unchanged content across rebuilds. Preserve the copying path for borrowed buffers without a lifetime guarantee. Convert padded or unsupported formats on workers only when required. Recreate after context loss, expire stale versions and test alpha, orientation, color and pixel accuracy. A sidebar toggle should upload zero unchanged photo bytes.

Budget by bytes as well as outstanding count. A 512-square RGBA tile costs 1 MiB. Two 2048 × 2650 base pages cost about 41.4 MiB together, already above the proposed 32 MiB reply pool despite the current two-job cap. Reserve checked stride × height before dispatch. Reduce base resolution or split oversized work into visible tiles. Never leave a request that cannot fit at the head of the queue. Track pending decode, retained CPU data, transient copies and GPU residency separately.

#### 3. Files already virtualizes rows. Sorting and uploads can still block input

`andromeda-ui/src/ui/files/file_browser.cpp:1633,1724,2429–2434,3667–3679` uses recycled views but constructs a model view, then sets sort and hidden state separately. Each can rebuild synchronously. The sort timer starts after expanded folders have been sorted. `core/files/file_model.cpp:518–548,586–648` scans rows and sorts non-name keys on the caller. A metadata-dependent sort can repeat on stat batches. The existing 100,000-file benchmark checks listing and stat completion, missing this interaction.

Initialize each view with its final settings once. Keep fast patches where order is unchanged. For expensive sorts and filters, compute order on immutable, versioned data off the UI thread. Avoid copying all rows on the input path. Batch metadata changes, discard stale results and swap a coherent order and reverse index together. Preserve selected identities, scroll anchor and keyboard focus. Include expanded folders, both panes, pickers, rename during sort and a disappearing drive. Measure click to acknowledged header separately from click to final correct order.

`render/core/thumbnail_service.cpp:278–336` grants up to 3 ms per upload call before checking again after an upload. `ui/files/file_browser.cpp:1875` calls it from layout. `render/core/async_texture_cache.cpp:246–299` drains a ready batch, and Viewer can upload on reply. Independent local limits can add up within one frame. Reuse the existing surface frame drain and texture owners to share a deadline and byte allowance across work on that UI loop. Prioritize input and visible content, then near-visible work. Keep the last good image until replacement succeeds. Bound one upload by tiling, cancel stale results before conversion and schedule remaining work on demand. Maintain progress across windows without a polling timer. Test a burst in two panes while resizing and typing.

#### 4. Preserve the renderer's existing savings

`andromeda-ui/src/render/render_context.cpp:490–623` already skips clean frames, uses buffer age and history, clips damage, finds opaque coverage and batches passes. Retain full repaint for invalid history, lost contexts and incompatible effects. The remote rounded-clip fix in `2233f943c` already protects distant edits. Start with reducing unnecessary scene changes at their owners.

A second probe passed 32 × 32 logical edits spaced 140 units apart in eight columns through `DamageRegion::add` and `toBufferPixels(1.5,1.5)`. Each edit was covered exactly once. Repaint area divided by changed area was 1.00× for eight edits, 1.38× for nine, 2.69× for sixteen and 3.53× for 32. The eight-rectangle cap bounds draw overhead. These ratios measure pixel coverage only. Compare real selection, thumbnail burst and terminal traces before changing merge policy. Accept a change only if total CPU and GPU time improve and full-redraw comparisons match, including fractional edges, shadows, translucency and clipped motion.

### Protect each redesigned experience

| Product and remote source | Preserve | Next experiment and failure condition |
|---|---|---|
| Player · `video_surface.cpp:245–303`, `player_app.cpp:1405–1451`, `mpv_player.cpp:419–469` | Fractional video buffers, one outstanding frame callback, nonblocking mpv render, immediate hover time and delayed latest preview | Each accepted hover preview creates a new player and software context. Measure rapid scrub reversals during 4K playback. Cancel obsolete work inside the worker and evaluate per-media reuse only if setup dominates. Reject stale frames, subtitle drift, extra video copies or worse drops. The earlier Linux commit `dc1f183a9` reports some 4K fullscreen drops |
| Terminal · `terminal_window.cpp:156–159`, `terminal_grid_node.cpp:286–306` | In-place session switching, dirty rows and atlas subuploads | Sidebar settle still requests a rebuild for split geometry. Measure the final tick under continuous output. If costly, relayout the split and hit regions in place. Verify hover after grabs, split drops, IME, cursor, wide glyphs and scrollback |
| Editor · `editor_view.cpp:126,196–250`, `session.cpp:79` | Visible line numbers and the real 512-file project bound | Quick Open rebuilds on each edit and folds candidates even after eight matches. Stop once the capped result is complete, retain the input and refresh results only. Preserve uncapped keyboard shortcuts, marked text and selection |
| Calculator · `calculator_app.cpp:526–540,715–823` | Asynchronous evaluation and in-place readout | Trace rapid typing with late evaluations, history and layout changes. Update only changed fields if shaping shows up. Preserve commit order, accessibility announcements and expression focus |
| Link · [mirror.cpp:86–130](https://github.com/Andromeda-Desktop/link/blob/c99e410/window/src/mirror.cpp#L86-L130) | DMA-BUF import where available and same-size texture updates otherwise | Retiring frames can wait indefinitely on a fence. Trace this separately from Mac uploads. Retain buffers until completion, observe fences asynchronously and skip superseded display frames under pressure. Never reuse a busy buffer or stall control input. Link main and the desktop pin both select SDK `7f0b320`. Prove a new pin explicitly |

### What earns a smoothness claim

1. Record identical input traces against the remote reference and candidate on the same host, hardware, power settings, data and scale. Compare cold and warm runs. Use 60 and 120 Hz where supported, fractional and Retina scale, external monitor changes, reduced motion and screen readers. Record failures separately for each host.
2. Measure input arrival → state update → layout → upload → CPU draw → GPU completion → presentation. Use existing `ANDROMEDA_PROFILE=1`, `DESK_FRAME_STATS=1` on Wayland, `tools/files-scroll-bench.sh` and launch tooling. Extend the existing FrameStatsSink on other hosts. A Cocoa display-link tick or CPU draw duration alone cannot establish presentation. Record sample count, p50/p95/p99, worst stalls, missed deadlines, dropped video frames, redraw reason, upload bytes, retained memory and idle wakes. Repeat with profiling disabled.
3. Compare incremental rendering to the same deterministic frame with `ANDROMEDA_FULL_REDRAW=1`. Include fast reversal, drag capture, composition, transient menus, reconnect, close during decode, context loss, occlusion and restore. A stale tile, lost keystroke, double action or focus jump fails even if frame times improve.
4. Apply the existing performance limits below to actual installed artifacts. Separate app work from compositor and decoder costs. Distinguish first usable content from an empty frame and final detail from a placeholder. Measure settled idle separately from video, caret blinking or a live transfer. Hidden windows stop drawing while required background work continues. Do not claim a host passed until presentation and correctness evidence both exist.

### Perf: proposed pilot limits

Follow the desktop performance rulebook §16. On the HD 520 reference target require cold content within 150 ms, p99 main-thread work ≤4 ms, next-frame input, zero missed frames during interaction and zero idle frames or timer wakeups. Report native Mac and Windows hardware separately. Measure repeated cold and warm starts, p95 frame time, p99 UI work, idle wakeups and peak memory including helpers. Report native footprint separately where PSS is unavailable.

Exercise a 1,000-page PDF, a large photo at maximum zoom and a 100,000-entry folder. Bound per-frame work by visible tiles or rows plus a fixed prefetch margin. Stream directory batches and search on workers. Move blocking work and work over 1 ms off the UI thread. Proposed starting ceilings for each pilot are 512 MiB combined peak PSS, 96 MiB decoded cache within it and 32 MiB outstanding pixel replies. Reserve bytes before dispatch, evict offscreen data first and reduce resolution under pressure. Validate on real machines before adopting these figures. Never raise them to make a failing run pass.

**Proposed acceptance command** — `just app-proof viewer files macos-arm64` runs the installed pilot scenarios and records the performance results for both artifacts. This command does not exist yet. Existing `just modules` and `just core-check` cover source boundaries only. The CPU probes in this review are design evidence only. No native release or hardware performance result is claimed.
