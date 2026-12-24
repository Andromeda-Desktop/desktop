## 3. Type

Inter (variable), tabular figures wherever a number changes (clock, percent, time, counts), `cv11` single-storey a off.
Line heights are multiples of 4. Optical size is set per style, never left to the renderer: `opsz` = size in px,
clamped to 14..32 (Pango maps px x 0.75 by itself, the browser maps px: pinning keeps shell and CSS identical).
Below 20 px, tracking follows Inter's dynamic metrics, tracking(em) = -0.0223 + 0.185 x e^(-0.1745 x size)
([Inter 3 dynamic metrics](https://web.archive.org/web/2023/https://rsms.me/inter/dynmetrics/)); from 20 px the
display optical size carries its own tight spacing, so tracking is 0 (adding both tightens twice).

| Style | Size / line | Weight | Tracking | Use |
|---|---|---|---|---|
| caption | 11 / 16 | 500 | +0.5 % | badges, keycaps, group headers in sidebars, timestamps |
| footnote | 12 / 16 | 400 | +0.05 % | secondary lines, section headers (600), tooltips, field help |
| body | 13 / 16 | 400 | -0.3 % | every one-line UI label; paragraphs use 13 / 20 |
| headline | 13 / 16 | 600 | -0.3 % | tile titles, row emphasis, window titles, the clock in the bar |
| title-3 | 15 / 20 | 600 | -0.9 % | dialog and alert titles, empty-state titles |
| reading | 15 / 24 | 400 | -0.9 % | text the user reads or writes in an app page (§9.17) |
| title-2 | 17 / 24 | 600 | -1.3 % | page titles in app headers |
| title-1 | 22 / 28 | 600 | 0 | large page titles, launcher section titles |
| large | 28 / 36 | 600 | 0 | onboarding, big numbers in widgets |
| display | 34 / 40 | 500 | 0 | OSD big values |
| mono | 13 / 18 | 400, 500, 600 | 0 | terminal grid and code; Fira Code, ligatures on; the grid zoom scales it, UI text size does not (user, 2026-11-15) |
| hero | 80 / 80 | 300 | 0 | lock-screen clock only (sizes S-XL in §9.15) |

- Three weights only: 400, 500, 600. 300 only at 48 px and up (hero): Apple HIG avoids Light weights at small sizes.
  700 only for the names on control center tiles, with 600 for their status text: the clearest glass (user, 2026-12-23).
- **No text below 11 px** at text size M (HIG minimums: macOS 10 pt, iOS 11 pt). Size S may reach 10 px.
- **On glass, +100 weight** for body and footnote (400 -> 500): text over blur needs the extra stem. The solid
  fallback keeps the same weight, so text never reflows when glass turns solid.
- One line: ellipsis at the end; never shrink type to fit. Two lines maximum in rows and banners; then ellipsis.
- Text size setting (S / M / L / XL = 0.92 / 1 / 1.15 / 1.3) scales sizes, rounds line heights up to the 4 grid, and
  containers grow by R2. Chrome heights (islands, dock) do not grow above L; their text truncates instead.

Sources for this chapter: `.agent/research-type.md` (Apple HIG typography, Material 3 TypographyTokens, libadwaita,
Inter docs, WCAG), checked 2026-11-02.

