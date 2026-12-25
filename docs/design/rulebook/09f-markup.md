### 9.19 The mark-up window

The approved picture is `docs/briefs/capture/capture.webp`. An app window (§9.17) that opens one picture and hands one
back.

| Part | Spec |
|---|---|
| window | default 1280 x 804, least 820 x 520; left the canvas on the page plane, right the sidebar w 296 with the window buttons |
| header | h 64 at inset 24: the picture's name body 600, its size in pixels as it will be saved in label_2; trailing Undo ghost, Copy tonal, Done primary, h 32 capsules. No Redo button; the key works |
| canvas | the finished picture, background and shadow included, as large as fits between header and tools, never above its own size; r 12 around a background |
| tools | h 56 capsule 16 from the bottom, popover plane with a 1 px separator: arrow, shape, text, number, highlighter, pen, blur, crop, each round 40, the active one tonal; divider; the color, a 24 dot with a white ring. Pressing the active shape opens rectangle, circle and line above it, pressing the color eight colors and the size |
| marks | red first, `#ff5a50`. An arrow bends; text stands in its color's capsule; numbers count up in a circle with a white ring; the highlighter is ink on a light picture and light on a dark one, so letters stay readable on both |
| moving a mark | every mark moves by dragging it and has round 12 handles in accent when it is selected; Delete removes it, the arrow keys move it by 1 and with Shift by 10, a double click edits a text |
| blur | what lies below is not blurred but replaced, and never read: the colors come from the pixels around the mark, the soft shapes from chance. The file is the same whatever was there |
| crop | the whole picture with what is cut off dimmed, eight handles |
| behind the picture | none, three gradients, plain light: swatches 40, r 12, the chosen one with the accent ring. Space, corners and shadow are sliders; the first background sets all three. Shape: as is, 1:1, 4:3, 16:9 |
| earlier | the twelve newest pictures of the Screenshots folder, two in a row, h 80, r 8, with "Just now", the time, "Yesterday", the weekday or the date. Pressing one opens it here; each keeps its marks while the window is open |
| closing | with marks that were not handed over it asks once. Copy and Done hand back the picture that shows; they ask first when a new screenshot or marks on another picture would be lost |
| after a crash | nothing is copied or saved, because something may have been hidden; a notification offers Open Again with the picture as it was taken. Only when no window could open is a screenshot delivered without marks |

**Perf:**

- **Worst-case data:** an 8K picture (7680 × 4320, 126.6 MiB straight RGBA), 200 marks (199 mixed arrows, shapes, lines, highlighters, brush strokes and text plus one full-picture blur), and twelve earlier pictures in the Screenshots folder.
- **Per-frame cost model:** the main thread only composites cached textures, updates handles/caret, and runs `hitTest` (~0.015 ms per check with 200 marks). No full-resolution raster, blur, downscale, file read, or thumbnail paint runs on the main thread. The "Just now" thumbnail redraws at most once after an interaction ends.
- **Work on workers:** `Painter` owns live preview downscaling (cached halved mip levels), mark rasterizing, frame/shadow rendering, folder scanning for earlier pictures, image file loading (one in-flight load per path), and the "Just now" thumbnail. `MarkupApp` owns a separate export thread for `composeExport` and `applyFrame` so exports survive window close and quit.
- **Budgets (§16):** cold start to first frame <= 150 ms; main-thread frame work p99 <= 4 ms; drag/resize 0 missed frames at display rate; input to visible result next frame; idle 0 frames and 0 timer wakeups; worst-case PSS <= 600 MiB (8K source 126.6 MiB, cached mip levels, export working surfaces, and 12 earlier thumbnails at 0.45 MiB raw RGBA for 124 × 80; text metrics cache capped at 512 entries per thread).
- **Measured** (not on the HD 520 reference laptop; measured on Intel Core Ultra 7 255H, 30 GiB RAM, `g++ -std=c++23 -O2`, standalone timing binary linked against `libdesk-markup/src/markup/*.cpp` and `apps/markup/src/look.cpp`):
  - `redact` full 8K (275 × 155 grid, step 28): **6.2 ms**
  - preview downscale 8K → 936 × 527 (`CAIRO_FILTER_BEST`, single pass): **1559.6 ms**
  - preview render (200 marks + full blur @ 936 × 527): **197.5 ms**
  - "Just now" thumbnail (142 × 80, downscale + 200 marks + full blur): **22.4 ms**
  - `composeExport` 8K (200 marks + full blur, no frame): **488.0 ms**
  - `applyFrame` 8K (`kFirstLook` → 8648 × 5288): **943.5 ms**
  - `hitTest` × 1000 (200 marks): **14.70 ms** (**0.015 ms** each)
  - 12 earlier thumbnails raw RGBA (124 × 80): **0.45 MiB**
  - RSS after 8K alloc: **135.7 MiB**; peak RSS across all operations: **529.3 MiB**
- **Measure command:** compile a standalone driver against `libdesk-markup/src/markup/*.cpp` and `apps/markup/src/look.cpp` with `-std=c++23 -O2 $(pkg-config --cflags --libs cairo pango pangocairo)` and run it via `tools/build.sh`.
