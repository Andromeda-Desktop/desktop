# Implementation plan for independent apps

Companion to the [architecture](../README.md) and [performance foundation](../foundation/README.md). Source locations refer to [desktop 4433becb1](https://github.com/Andromeda-Desktop/desktop/tree/4433becb1). This is the proposed implementation for [FR 78](https://github.com/Andromeda-Desktop/desktop/issues/78). The local Viewer geometry change is recorded separately. No new package, command or host support is implied.

## What belongs to an app

Start at a user action and follow it all the way through installation. A PDF open needs a registered document type, a host open event, a grant, a decoder, fonts, commands, a rendering surface and a way to recover a failed request. A link dependency describes only part of this. Every required file must come from the installed product, a declared distribution dependency or the supported OS. Every optional service must have a working absence path.

| Consumer | Required for the first usable result | Add only where selected and supported |
|---|---|---|
| Viewer | App entry, window, document client, isolated document worker, image loader, access and save adapters | Desktop launch, exported menus and shared previews |
| Files | Browser, grants, native file operations, the same document contract in its own installation | Gallery media, terminal pane, Link, search, FileOps1 and Linux desktop integration |
| Terminal | andromeda-term, VT data, fonts, shell integration and its existing host-specific helpers | Linux session activation and desktop integration |
| Player | Library, queue, playback engine, codecs, audio and host video surface | Session media integration, inhibition and supported PiP |
| Editor and Calculator | Local edit and recovery engine or local calculation engine | Shell integration and exported actions |
| Link | Separately released app and its own matching helpers | Shared SDK and packaging tools at the version Link selects |

Preserve the features of existing integrated packages. A feature excluded from a new target must be explicit in that target's plan. A missing required component fails the build. A runtime provider disappearing leaves the local operation available wherever it can safely start.

## Remove hidden dependencies at their source

**1. Split the document path through every layer.** Viewer selects `preview_client_dep` in `apps/viewer/meson.build:28–40`. Yet `andromeda-preview/meson.build:20–40,60–103` unconditionally configures Wayland, DMA-BUF generation, media, audio and desktop registration. Even if Meson skips those targets, `andromeda-preview/helper/Cargo.toml` requires GStreamer and `helper/src/main.rs` dispatches both documents and media. The production helper path is compiled into the client. Arch and Debian install the full Preview package with its Sushi conflict. This explains why changing the final link line alone cannot make Viewer independent.

Split the existing Preview owner into the following build outputs. Use the same shared request types and validation in each relevant client and worker.

| Output | Build and install boundary |
|---|---|
| Document client and worker | Configure PDF, text, image decoding and their runtime data independently. Keep the Linux sandbox and sealed replies. Select the Cocoa adapter before looking up Linux dependencies. Build the Linux document worker without the media crates |
| Media | Separate worker entry and media dependencies, video surface and lazy audio module. Route media requests to this worker. Keep video thumbnail support with media |
| Desktop Preview | Quick Look window and activation, including `org.gnome.NautilusPreviewer`. Only this registration owns the Sushi conflict. Install thumbnail registrations with the corresponding worker capability |

Build distinct worker executables from shared code where they must coexist. Two feature builds installing different binaries under the same name would make the last install determine which requests work. Keep the legacy combined entry working for old clients during migration. Deliver the new worker paths and compatible packages first, then move Viewer, Files and desktop Preview callers. Retire the legacy entry only when supported clients no longer use it. Version the client/worker contract separately from the libdesk ABI. Reject an unsupported operation before dispatch.

**2. Give the terminal pane its own resources.** `apps/files/meson.build:26–36` links andromeda-term but also points into Terminal's translation tree. `apps/files/src/files_app.cpp:70–71` registers that catalog. Terminal installs the catalog and shell integration in `apps/terminal/meson.build:226–228`. Arch requires the entire Terminal app at `pkg/PKGBUILD:321`. Debian's direct Files dependencies at `debian/control:94–98` omit Terminal. That difference alone does not prove a broken installed package.

Make andromeda-term own the shared pane catalog, shell integration, terminfo and VT notices. Have native packages depend on one owner for shared files, with coordinated file ownership transfers on upgrade. Stage the same resources privately for each bundle using the pane. Keep Terminal-only sessions and agents with Terminal. Test Files with Terminal absent, present, upgraded and removed. Exercise the pane in a non-default language, launch a shell and check working-directory tracking. Preserve current integrated behavior.

**3. Make resource lookup match the installation.** `andromeda-ui/src/core/files/resource_paths.cpp:47–81,104–119` permits multiple asset roots and checks a system catalog before considering bundled catalogs. `protocol/i18n_catalog.cpp:46–49` prefers source English when available. `andromeda-term/src/shell_integration.cpp:42–58` has a source fallback. Preview's `src/helper_client.cpp:55–60` uses an override or a compiled path. The lazy loads in `andromeda-preview/src/audio_player.cpp:34–36` and `apps/player/src/mpv_lib.cpp:19` can escape a scan of startup dependencies.

Use the existing resource and host path owners. A private installation resolves its own code and catalogs relative to the installed product, including nested helpers. Native packages resolve their declared install directories. Keep source fallbacks for development builds only. Check both a clean machine and a machine with an older global installation. Move the private bundle, launch outside its directory, use a translated locale and trigger every lazy feature. Record where each helper, module and catalog actually came from. A clean launch with the wrong catalog is a failure.

**4. Separate launch delivery from provider availability.** The early `DeskApp::forwardToRunning` and later `AppServices::claim` paths both reach `andromeda-app-kit/src/app/single_instance.cpp:57–108`. Forwarding errors become false and a failed claim can run a second instance. An accepted Open with a lost reply could therefore be sent again. This is a source finding, not a reproduced double open.

Represent the outcome explicitly at both call sites and across `app_services_linux.cpp`, `app_services_none.cpp` and the native adapter. No receiver before send permits local launch. Acceptance completes delivery. Uncertain delivery stops automatic forwarding and local replay. Preserve appd's separate launch decision. Use the [operation state table](../README.md#launch-and-integration-loss) for lost replies, retaining one identity from the host event through forwarding. Test owner changes before send, after receipt and during acknowledgement. Two intentional opens still arrive twice. Exercise startup without a bus, service owner loss, transport loss and actual logout independently.

## One build plan from definition to release

1. **Resolve once.** Read the [app definition](../README.md#what-an-app-author-supplies) beside the Meson project. Expand a selected target into host, architecture, distribution and launch mode. Resolve named components using their owners' build outputs. Record app ID, release unit, source and dependency revisions, target, selected components, required service versions where applicable, direct entry and expected artifacts. Keep this record with the build. No manifest parser runs at app startup.
2. **Build the selected graph.** Let Meson own source and dependency discovery. Select the host before looking up libraries or generators. Use the existing executable wrapper and `desk_app_main` for both private and native builds. Only the native appd path needs the ABI-matched module. A private Wayland build still needs Wayland. A Cocoa build must configure with Linux development packages absent.
3. **Stage in isolation.** Install only the selected outputs into a fresh root. Extensions contribute named files with a destination, owner, role and version. Reject conflicting destinations, missing outputs and paths outside the root. Include nested helpers, runtime-loaded modules, data, licenses and required source references. Keep the extension boundary narrow so Terminal and Link cannot accidentally acquire different update or signing policies.
4. **Reconcile the result.** Compare staged files, binary dependencies and actual runtime loads against the resolved plan and host-provided libraries. For native packages inspect the dependency solver's install set too. An unexpected sibling app, portal registration or media stack in document-only Viewer is a failure. Run the real action in the final installed artifact. A link scan cannot prove optional loading works.
5. **Release by product and target.** Resolve the CalVer once through the existing release owner. Keep the shared Linux ABI gate, verify required worker versions in served repositories, and evaluate private candidates separately. Sign nested code and the outer product in order. Generate update metadata and attach installed evidence to the final digest. Rebuild affected private products when a bundled component changes. Never silently swap an installed shared library to rescue one app.

For the Viewer pilot the same definition produces two materially different results.

| Decision | Native Linux Viewer | Private Mac Viewer |
|---|---|---|
| Launch | Direct executable plus appd module using the served libdesk ABI | Direct app executable and private libdesk |
| Document engine | Declared Linux document worker and loader packages | Private sandboxed document service, subject to fidelity tests |
| Integration | Wayland, optional desktop providers, desktop associations | Cocoa events, native commands and panels, bundle associations |
| Must work without | Shell, Sushi replacement, media worker, Files or Terminal | D-Bus, Linux helper, global SDK, Files or Terminal |

**Remove duplicated release lists.** At the reference commit `pkg/deb-build.sh:29` and `.github/workflows/release-apps.yml:75–81` include Editor in the coordinated set. The explicit libdesk install list in `tools/ubuntu-deb.sh:124` omits it. The Mac selection and ABI exception in the workflow are hard-coded to Terminal. Feed all three from the resolved release units. Include Arch's package selection, Debian staging, native install smoke and private build jobs. Check static tag triggers and package metadata against those units. Keep existing tags and the pinned Link entry compatible. Compare the old and new Terminal file inventories, entitlements, associations and update behavior before retiring any existing path.

## Implementation order and review boundaries

Each row ends in a reviewable result. Keep a known-good path until its replacement passes the stated proof. The hardware baseline is deferred. It gates performance claims and adoption, not completion of this design.

| Order | Change and owner | Evidence needed to move on |
|---|---|---|
| 1 | Profile the mixed window with existing frame and glass counters. Keep the local Viewer fix independently reviewable | Separate UI work, waiting, GPU execution and actual presentation. Attribute the dominant work before choosing a renderer change |
| 2 | Extend shared Surface accounting, image lifetime and upload scheduling. Bound Viewer page nodes and search refresh. Move expensive Files ordering off input | Run the [interaction checks](../README.md#what-earns-a-smoothness-claim) with both apps active. Verify focus, edits, final detail, memory and idle |
| 3 | In AppWindow and the compositor, apply only the [coverage and reuse changes](../foundation/README.md#2-make-blur-proportional-to-what-is-visible) that reduce measured work | Identical pixels and motion, live backdrop, no false opacity. Repeat in the shell. If occlusion already removes the work, leave that path alone |
| 4 | Introduce the shared recipe with Terminal, then the Linux component split and resource ownership transfers | Terminal equivalence, working previous clients, ABI and worker compatibility, updated native install sets, no new sibling requirement. Check Link at its existing SDK pin |
| 5 | Extend Display, AppServices and CommandTable. Implement host events, composition, accessibility, grants and the shared document contract | Run the first Viewer open through both direct and integrated entries. Verify missing providers, delayed acknowledgements, crash recovery and independent PDF round trips |
| 6 | Qualify Viewer for Mac, then reuse the document path in Files with local jobs | Pass the [two-installation proof](../README.md) plus denial, conflict, cancellation and interrupted move cases. Roll back either app independently without changing documents |
| 7 | Qualify Player's output and codecs separately. Run the Wayland, Flatpak and Win32 proofs on their own tracks | Apply the [host-specific exit criteria](../README.md#delivery-order-and-exit-criteria) to each target. Link parity, Editor and Calculator remain independent decisions |

**Evidence to retain per candidate.** Record the app, source revision, component versions, target, package digest, tested upgrade source, actual resolved files, machine, OS, display, power mode, workload and sample counts. Attach correctness outcomes, latency distributions, missing counters, idle measurements, memory peaks and the rollback result. A failed or unknown result stays visible for that target. Hold its promotion and keep the prior compatible artifact available. Preserve user data and avoid replaying any unconfirmed file action during recovery.
