## 16. Performance

Performance is part of the design, not a later pass. The spec picks the data model and threading that meet these
budgets before any code; a concept that cannot meet them at worst-case data is not a valid concept.
Reference machine: the HD 520 laptop. Measure there, or state that the number is from another machine.

| Budget | Value |
|---|---|
| Cold start to first frame with content | <= 150 ms |
| Main-thread work per frame (p99) | <= 4 ms |
| Scroll, zoom, drag, resize at worst-case data | 0 missed frames at the display rate |
| Input to its visible result | the next frame |
| Idle (nothing on screen changes) | 0 frames, 0 timer wakeups (§7.1 rule 9) |
| Memory | a PSS budget stated in the spec for worst-case data; every cache has a byte cap |
| One add-on, for work the user did not start | 1 % of a core over time; above it the shell makes it update less often and says so once |

Rules:
1. **Cost follows what is visible, not the data.** Lists and grids virtualize; documents and images render in tiles
   at the shown zoom; a search or index walks on a worker and streams results.
2. **The main thread never blocks.** No file, network or synchronous D-Bus call, decode, layout of off-screen
   content or process spawn on it. Work over 1 ms goes to a worker and comes back as a state change.
3. **Damage is local.** A change repaints only its own rect; a solid surface declares its opaque region; nothing
   rebuilds a scene or re-shapes text when its inputs did not change.
4. **Time-driven content ticks at its visible rate.** A clock ticks once a second, a spinner runs only while work
   shows, a scene steps at its own rate and stops when hidden or under battery saver.
5. **Degrade, never stall.** At budget, show a lower-resolution tile, a placeholder or a partial result first, then
   refine.

Every spec (TASK file or DESIGN.md section) has a `Perf:` block: the worst-case data (for example a 1000-page PDF,
a folder of 100 000 files, 1 GB of scrollback), the per-frame cost model, the work that runs on workers, the
budgets above with any tighter ones, and the command that measures them.

