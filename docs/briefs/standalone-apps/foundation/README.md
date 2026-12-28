# Performance and blur come first

Design for [independent Andromeda apps](../README.md) · desktop [4433becb1](https://github.com/Andromeda-Desktop/desktop/tree/4433becb1) · 13 December 2026

**Keep every current material choice.** An opaque editor pane should cost no blur work of its own. A blurred sidebar should pay for its visible pixels and the backdrop samples those pixels require. Typing in the opaque pane should leave the sidebar's blur alone. A video moving behind the sidebar must remain live. This is the first reference interaction, before packaging a new app.

This proposal changes how much work is done. It leaves the redesign, sliders, theme, typography, timing, app defaults and host appearance intact. It applies to plain blur and the blur beneath Liquid. No additional visual effect or cross-platform visual parity requirement.

**Current evidence.** The [Viewer geometry result](#viewer-geometry-evidence) isolates one CPU cost. The mixed-window hardware baseline is deferred. The [implementation plan](../implementation/README.md) records where the shared work lands and how it reaches installed apps.

## Architecture

```text
Input, host events, worker results                 Scene changes beneath glass
             │                                                 │
      existing app or shell loop                     compositor scene damage
             │                                                 │
      andromeda-ui Surface                            visible blur consumers
      frame work → retained scene                    ↓ intersect and expand
      → bounded uploads → damaged pixels ──commit──→ source repair → composite
             │                                                 │
      client submission stats                         output presentation
             └────────────── correlate by surface and frame ───┘
```

**Two owners and one measurement.** The UI loop can avoid producing unnecessary buffers. Only the compositor knows what lies behind each consumer in stacking order. Moving backdrop capture into every app would repeat work, add synchronization and give the app access to unrelated pixels. A global pacing daemon would add a round trip before input and duplicate the display scheduler. Extend the current owners in their own processes. Correlate traces offline. No new daemon, shared framebuffer, cross-process frame clock or mandatory wire protocol.

| Boundary | Keep | Proposed change |
|---|---|---|
| Host → Surface | Display callbacks, presence, current input routing | Carry the predicted presentation deadline when known and mark estimates. Keep real presentation feedback separate |
| Surface → scene | Existing pending work and render drains, frame ticks, damage and retained nodes | Account for work across every due window on the same UI thread. Coalesce replaceable updates before layout |
| Worker → texture owner | Existing request generations, thumbnail service, async cache and Viewer render budget | Reserve bytes before decode. Stage ready results for the next eligible frame instead of starting an unrestricted upload in a poll callback |
| AppWindow → platform | Material, resolved fills, shape, opacity and blur regions | Compute geometry once from the actual layout. Submit geometry, opaque coverage and visible fills coherently |
| Compositor scene → renderer | Existing scene visibility, optimized blur sources, shared blur, strength cache, probes and fused composite | Exclude proven opaque coverage before blur work. Measure invalidation, sample footprint and actual pass cost |
| Renderer → evidence | FrameStatsSink, GPU counters and live glass reports | Attribute work and misses to a frame, surface, output and reason. Missing evidence stays unknown |

## 1. Work on the path to the next frame

**Entry points.** `andromeda-app-kit/src/app/app_loop.cpp:189–192`, `shell/src/app/main_loop.cpp:622–635`, `shell/src/greeter/greeter_host.cpp:520–521` and Cocoa live resize in `andromeda-ui/src/cocoa/cocoa_surface.mm:627–630` reach the same Surface drains. Anchor accounting in `andromeda-ui/src/platform/surface.cpp:1524–1554`. Keep the shell's existing work between drains. A nested resize or a second poll wake in the same frame must not replenish the allowance. An app-only implementation would miss the shell and greeter.

**Begin before result dispatch.** Charge input and callback time already spent. Group due surfaces by their actual target time, using the earliest due deadline on a shared thread. After submitting that group, recompute remaining time for later groups. One blocked output must not pace an unrelated display. When timing is unavailable use the measured refresh interval as an estimate, never a permanent 60 Hz timer.

1. Apply keyboard, text composition, press/release, focus, accessibility and window configuration in order. Preserve motion samples needed for gestures and ink. Combine only replaceable paint state, such as repeated progress values or the latest pointer light position. File actions and document edits are never coalesced away.
2. Commit coherent model changes and invalidate the smallest affected subtree. Keep input capture and focus keyed to stable identities. Avoid measuring, shaping or rebuilding offscreen nodes. Resolve the animation at the actual frame time. Preserve the current final position and duration after stalls.
3. Service due visible uploads in the existing current graphics context. Respect both remaining CPU time and available upload bytes. Prioritize the first readable content and direct manipulation. Rotate equal-priority windows and age waiting visible requests. Defer overscan and speculative work first.
4. Draw and submit damaged surfaces once when possible. Preserve required synchronized child commits even when client damage is empty. Keep the last valid image of the same revision during refinement. Never show another file's image in a recycled slot.
5. Arm a display callback only for remaining visible work. A worker completion may wake the loop once. If no work fits until another frame, stop re-signalling the result queue. Hidden work must not keep an output ticking.

### Perf: a shared allowance

Use a monotonic clock. Compute optional time as the nonnegative minimum of remaining UI allowance and time to submission, after reserving predicted mandatory layout, drawing and handoff time. Account for elapsed work once. Estimate remaining costs from recent comparable frames, with conservative startup estimates. The existing **4 ms p99 UI target** covers all UI work for the frame. It cannot be granted separately to each pane, cache or phase. Do not force a wait to spend unused time.

For example, with 1.2 ms already spent and 1.8 ms reserved for remaining mandatory work, at most 1.0 ms remains for all optional work, less when presentation is closer. The existing 3 ms thumbnail loop alone could overrun that allowance. Keep one small visible refinement progressing by reserving it ahead of prefetch and subdividing oversized requests. If mandatory work alone exceeds the target, record the overrun and fix that owner. Never discard input, shrink a user's chosen blur or defer real work indefinitely to improve a metric.

| Refresh | Entire display interval | Proposed compositor GPU planning envelope at 25% |
|---|---:|---:|
| 60 Hz | 16.67 ms | 4.17 ms |
| 90 Hz | 11.11 ms | 2.78 ms |
| 120 Hz | 8.33 ms | 2.08 ms |
| 144 Hz | 6.94 ms | 1.74 ms |

Only 4.17 ms own GPU p99 on the HD 520 at 60 Hz is the existing reference limit. Higher-rate numbers are design targets to validate. They cover the compositor's GPU work including glass. CPU, app GPU, compositor GPU and queue residence can overlap. Judge the critical path by actual presentation. Report 150 ms cold first content, next-frame feedback, missed deadlines, peak memory and settled idle separately. Preserve the [pilot workload and memory limits](../README.md#perf-proposed-pilot-limits).

### Resource lifetime and pressure

A request progresses from queued to reserved, decoding, ready, resident and retired. The request owner can cancel pending work or supersede a revision from any active stage. The texture owner releases GPU storage after safe retirement. A canceled worker still holding memory retains its charge until it returns. A late completion releases its own reservation exactly once. Failed allocation, teardown, context loss and cancellation all need an exit. Count unique backing allocations once and simultaneous conversion, staging and GPU copies separately.

Reserve checked stride × height, output format, temporary conversion and mip levels before committing to a size. Bound pending and resident storage independently. Workers must never wait while holding the UI queue lock. When constrained, stop speculative decode, retire unused resources, then request a smaller first preview or a visible tile. Keep full-quality final rendering. On GPU reset discard stale handles, redraw once, and rehydrate visible assets before bringing back overscan.

Follow `SurfacePresence`. Shown allows ticks. Occluded, hidden and off suspend decorative animation and optional visual production while required configure, data, audio and close operations continue. Retain the latest model and pending damage. On return, validate target history and request one catch-up frame. A permanently hidden consumer cannot keep a shared queue awake.

## 2. Make blur proportional to what is visible

### Start with the actual mixed-material window

Editor selects GlassSidebar at `apps/editor/src/editor.cpp:41`. Terminal supports all four window material choices. At `andromeda-app-kit/src/app/app_window.cpp:1512–1531` every eligible non-solid window currently tessellates the outer rounded area before comparing rectangles. At 1021–1028 only fully solid windows without transparent content or an owned scene advertise opaque interiors. These are conservative requests. The compositor may already cull part of them. Measure the remaining work before claiming savings.

**Keep shape and work coverage distinct.** `compositor/src/view/view_chrome.cpp:309–341` translates the client region, `decoration.cpp:200–217` applies window policy, and `scene/surface_blur.cpp:246–323` derives the liquid rim from that region before subtracting occlusion. Simply changing the region to a sidebar rectangle could draw a new rim down the middle of the window. Preserve the original silhouette and use proven opacity to reduce work behind it. Reuse the existing occlusion path where possible.

| Existing surface | Required behavior |
|---|---|
| Opaque or Reduce Transparency | Remove the surface's blur request, probes for that effect and unnecessary intermediates. Publish only genuinely opaque coverage. A separate overlay above can still need those pixels as a source |
| GlassSidebar or GlassContent | Preserve shape, corners, seams and density sampling. Exclude fully covered interiors. Account for headers, gaps, transparent video holes, rounded card edges and moving dividers |
| Whole-window blur or Liquid | Reuse unchanged source pixels and keep readable content sharp. Do not rerasterize the client because video changed underneath |
| App-owned backdrop | Keep `GlassBackdrop::Own` and the scene's existing rendering path. Avoid double blur or applying compositor-derived density to the owned scene |
| Shell cards, menus and tooltips | Keep `setGlassCards`, popup motion, merge behavior and the returned tint ownership. Exactly one participant paints the tint |

Use one layout result for visual bounds, safe opaque interiors and effect geometry. Keep hit testing independent. Round opaque claims inward and required samples outward after the current transform. Recompute on scale, radius, content alpha, material, scene, shape, placement or host generation changes. Skip identical tessellation and Cocoa mask creation before allocating vectors. Invalidate old and new coverage during motion. Withdraw uncertain opaque claims before a fade exposes the backdrop. Respect explicit compositor rules and independent title bars.

### Damage and reuse

Use the scene's existing source damage tracking in `compositor/andromedafx/types/scene/wlr_scene.c`, including pending damage for occluded regions. For each consumer in stacking order, calculate the following in the same output pixel space.

```text
visible glass  = effect coverage ∩ output clip − proven opaque occlusion
affected glass = visible glass ∩ expanded damage from lower layers
repair         = affected glass ∪ newly exposed or invalid cached regions
source reads   = filter footprint of repair, clipped to valid source bounds
```

The first expansion finds affected output pixels. The second finds all samples needed to reconstruct those outputs. Use the real per-pass kernel support, downsample alignment, refraction displacement and sampling fringe. Avoid applying the same expansion twice within a pass. Preserve shape boundaries, filter phase and output transforms. Coordinate conversion or history uncertainty requires a conservative repair. Never trim lower-layer damage just because it falls beneath an opaque pane when a neighboring translucent pixel still samples it.

| Event | Reuse | Work still required |
|---|---|---|
| Caret, PDF highlight or typing above an unchanged source | Existing filtered source | Repair changed foreground and composite only where needed. An upper glass layer can still depend on that change |
| Pointer light, tint or opacity changes alone | Filtered pixels while sample parameters are unchanged | Re-shade affected coverage. Update visibility for newly exposed pixels |
| Video or scroll below a stationary surface | Unaffected cache regions | Repair only the influenced visible area. No frozen backdrop |
| Moving or merging cards | Valid output-space source samples at the same depth | Damage old and new shapes, bridge and rim reach. Recompute changed sample footprints |
| Blur strength changes | Compatible sharp source and existing compatible strength levels | Refilter missing levels. Do not reuse a different kernel as an exact result |
| Output scale, rotation, color pipeline, target loss or reordered sources | Only independently proven valid entries | Invalidate incompatible samples, discard stale asynchronous results and repair before display |

Share filtered work only for compatible source depth, output, transform, color space, kernel and valid region. Two overlapping translucent cards may see different lower layers. A single screen-wide blurred wallpaper would be wrong. Keep invalid portions pending until repaired. A failed or skipped submission cannot mark repaired pixels current. Eviction makes coverage unknown. Recover through the existing full path when history is lost.

### Protect the fast paths already shipping

- **Material.** `protocol/glass_material.cpp:57–106` and `andromeda-ui/src/ui/style.cpp:101–125` own the mapping. Liquid bends the blurred backdrop. The current material sets the separate sharp lens weight to zero, including when the lens slider changes refraction. Clear maps to Frosted on app windows via `windowSettings`. Keep older protocol compatibility. Measure actual lens copies before prioritizing that code.
- **Renderer.** `fx_pass.c:2087–2100,3620–3715,3817–3845` already splits eligible interiors from rims, shares blur, reuses filtered strength levels and fuses the final upsample where legal. Keep exact paths for rotations, merged shapes, flares and special clips. First measure how often each path runs and why it falls back. Avoid another cache, forced downscaling or extra full-output textures without an observed benefit.
- **Density.** `backdrop_probe.c:13–36,419–421` already batches 4 × 2 samples, uses fences and takes the second extreme. Retain its cadence, deadband and motion. The older material rulebook describes worst-spot sampling and a universal contrast floor. The later glass-density deviation and current code differ. Preserve current behavior and check readability across bright, dark and mixed backgrounds. Do not claim an unmeasured contrast floor.
- **Client ink.** `surface.cpp:403–428` quantizes lift in 1/32 steps. `render/scene/node.cpp:595–620` visits inheriting children and dirties the root. Measure visited nodes and damage while moving video sits behind a sidebar. If significant, propagate changes only to dependent paint, preserving nested overrides, inherited colors on reparent, and the existing surface-wide density value. No text shaping or relayout for a color-only update.
- **Other hosts.** Keep Cocoa's existing behind-window material and masked view. Reuse unchanged masks and avoid redundant reattachment on resize. Preserve Wayland region fallback, version checks and solid fallback where required. Profile actual host costs independently. The Andromeda compositor's GPU budget cannot be inferred from a Mac run.

## 3. Prove the design before broad adoption

Run a reference build and candidate on the same machine at the same output scale, refresh rate, power mode, theme and workload. The order below is the implementation sequence. Begin with one real mixed window so that each shared change has an observable consumer.

| Step | Work and proof | Stop condition |
|---|---|---|
| A. Baseline | Editor or Terminal with a blurred sidebar. Type on a still desktop, then play video behind and outside the sidebar. Record app, shell, compositor and presentation separately | No baseline, invalid GPU samples or no presentation evidence means performance is unverified |
| B. Frame work | Bring Viewer, Files and shared texture owners under the same UI allowance. Repeat with two windows, resize, IME and a burst of thumbnails | Input regression, starvation, changed selection, blank final tiles or new idle wakes |
| C. Coverage | Compare Solid, GlassSidebar, GlassContent and Glass. Toggle visibility, resize across scales, enter fullscreen, switch Reduce Transparency and restore | Any changed seam, stale background, new rim, clipped shadow or incorrect opacity |
| D. Blur reuse | Measure equivalent backdrops, overlap, partly occluded cards, moving windows, wallpaper, launcher and video. Change only a measured bottleneck | Pixel regression, increased GPU time or memory without a demonstrated tradeoff, or a stale recovered frame |
| E. Adoption | Repeat on the shell, greeter, standalone Wayland and Cocoa frame paths, then each installed app. Keep Link at its pin until compared | A platform without evidence remains unverified. A passing installation alone cannot qualify it |

**Counter set.** Reuse existing profiling. Collect input-to-present, deadline misses, visible and damaged pixels, blur output and expanded sample pixels, passes by level, cache hit and invalidation reasons, copies, probe captures, mask changes, upload bytes, outstanding work, memory high water and settled idle. Derive missing counters at their existing owner only while profiling. Compare time and pixels together. Smaller regions can cost more if they fragment passes.

**Correctness comparison.** Freeze identical animation time and deterministic backdrop content. Compare the incremental result with a fully recomputed compositor reference at native resolution. Client `ANDROMEDA_FULL_REDRAW` alone cannot invalidate compositor caches. Include first open, mid-motion, settle, hide, uncover, screen hotplug, fractional scale and lost graphics context. Use the existing harness cases for blur groups, merge, resampling, cache occlusion, density motion, shape order and window glass. Keep a separate unrecorded run for performance.

**Hardware acceptance.** On the HD 520 use the shipped mpv configuration and `tests/glass-live.sh` with output under `.agent/scratch/`. Compare normal materials with the Reduce Transparency baseline. Keep launcher typing on still and playing backgrounds budgeted. Retain typing over scroll and worst as stress reports. Require valid own-GPU samples and exec99 ≤4.17 ms at 60 Hz, plus zero missed presentations during steady interaction. Check settled idle separately. Record app and compositor CPU, package energy when available and GPU queue delay. Never infer battery life from CPU alone.

**Measurement correction.** The header of `tests/glass-live.sh` mentions missed frames, but lines 213–215 report intervals between logged builds above 25 ms. Idle, variable refresh and a missed deadline can produce different results. Correlate expected active presentation opportunities with actual presented or discarded frames on the same output. Report build gaps separately. Missing presentation feedback cannot yield a zero-miss result.

**Design checks completed.** A local probe ran 10,368 material evaluations across the current material, window and popover functions. A separate simplified model checked 32 routing combinations and 100,000 randomized events against recomputed one-dimensional filter samples. These checks cover selected material invariants and source invalidation logic only. They do not exercise the shipping compositor, GPU, presentation or any native app.

## Viewer geometry evidence

**Reproduced on 13 December 2026.** At `4433becb1`, `apps/viewer/src/document_model.cpp:66–108` repeatedly sums prior page heights in float and scans all widths for each page box. `viewer_window.cpp:631–637,1274–1280` repeats this work across the document for width and tile selection. The cost grows quadratically. Repeated fractional additions also shift page boundaries. The 2,000-page regression case failed final page alignment and assigned the preceding gap to the wrong page.

**Local fix `0397088c0`.** Compute uniform offsets directly. For mixed dimensions, index cumulative heights in double precision and cache the widest page in points. Invalidate on size changes and reset. Zoom reuses the index and preserves logical gaps. Page lookup uses binary search. The tile loop checks the visible range and one viewport on each side. Rebuilding the mixed index costs one linear pass after a batch of changes. Interleaved size changes and lookups can still repeat that pass. The document model test passed, the Viewer window object compiled and the patch applies cleanly to the remote reference.

**CPU probe.** Intel Core i5-6200U laptop on AC, Linux 7.3.5, GCC 16.2.1, C++23, `-O3`, separate translation units. Compare the same two full passes through the public model before and after. Find the widest box, then sum every width and height and validate the result. Use a 960 px viewport with 612 × 792 pt pages at fit width. The synthetic variant uses zoom 1 and reverses the dimensions of pages 0, 7, 14 and so on. Exclude initialization and three warmups. Report sorted samples 16 and 30 of 31 in milliseconds.

| Pages | Fit before median / p95 | Fit after median / p95 | Mixed before median / p95 | Mixed after median / p95 |
|---:|---:|---:|---:|---:|
| 100 | 0.054 / 0.064 | 0.004 / 0.004 | 0.042 / 0.056 | 0.003 / 0.003 |
| 500 | 1.249 / 1.302 | 0.019 / 0.019 | 1.108 / 1.183 | 0.013 / 0.013 |
| 1,000 | 4.950 / 4.997 | 0.037 / 0.037 | 4.299 / 4.349 | 0.026 / 0.026 |
| 2,000 | 19.761 / 19.833 | 0.074 / 0.078 | 17.251 / 17.267 | 0.053 / 0.053 |

The repeated 2,000-page fit run measured 19.763 ms before and 0.072 ms after at the median. This deliberately repeats full scans to isolate geometry. It excludes decoding, first mixed index construction, scene creation, cache walks, thumbnails, search, uploads, GPU work and presentation. The [remaining Viewer work](../README.md#1-viewer-page-lookup-on-the-remote-revision) still needs interaction measurements. The probe cannot predict scrolling FPS.

## Deferred hardware baseline

The test laptop has Intel HD 520 graphics and a 1920 × 1080 panel at 59.984 Hz. Its active desktop reported a modified `808847bd8877` build. A separate optimized compositor and Editor were built from `4433becb1` with the repository's wlroots build. An isolated headless attempt stopped when the output query could not connect to its private IPC socket. No GPU series was collected. The active desktop was left in place. A headless run can help attribute work but cannot qualify physical presentation.

For the next measurement, confirm the compositor, application and libdesk revisions, output, active material and valid GPU timestamps first. Compare the same window and scene with the backdrop still, moving behind the glass and moving only behind the opaque pane. Compare current and candidate coverage with the same visual settings. Use Reduce Transparency separately as a cost reference. A difference between glass on and off cannot identify overdraw behind an opaque pane.

Trace requested area → visible area after occlusion → expanded source footprint → filters executed → time on GPU. If the opaque area is already culled, discard the coverage hypothesis and inspect client invalidations, filter reuse and queue delay. If it survives, change only the proven opaque interior, keep the silhouette and compare the same trace with a full reference image. Reject a change that merely reduces reported area while adding GPU work or damaging the rim.
