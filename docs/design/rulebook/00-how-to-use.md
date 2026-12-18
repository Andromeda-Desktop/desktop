## 0. How to use this book

- Every size, gap, padding and radius comes from a scale (§2) or from a derivation rule (§2.2 R1-R9). Each
  component table in §6 and §9 names the rule next to each value. A reviewer checks a surface against the table, not
  against a screenshot.
- Values are logical pixels at `ui_scale` 1. The toolkit multiplies by the scale and snaps edges to device pixels
  once, at layout. Never snap a size on its own: snap both edges, so a gap stays equal at 1.25 and 1.5.
- `corner_radius_scale` multiplies every radius except capsules and circles; concentric radii are recomputed after
  the multiply (R7), never scaled separately.
- A new component first gets an anatomy table here. Code follows the table.
- Themes are user packages in a themes folder (anchors, background, scene, reactions), validated and made through
  the CLI. They override design tokens only; toolkit templates get no user override.

