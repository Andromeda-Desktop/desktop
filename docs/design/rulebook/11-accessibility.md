## 11. Accessibility and focus

- **Focus ring:** 2 px accent, 2 px gap, concentric outward (R7). Shown only after keyboard input; hidden on pointer
  use. One ring on screen at a time.
- **Keyboard:** Tab moves between groups, arrows move inside a group (roving focus), Enter activates, Space toggles,
  Escape closes the topmost transient surface and returns focus to its source. Search is one key away: `/` in any
  list or Settings, Super for the launcher.
- **Increase contrast:** label_2 to 80 %, label_3 to 56 %, stroke 0.5 -> 1 px at 24 %, shell glass darkens to
  0.42x-0.34x over white (§5.3), the lens gains a 1 px label_3 outline.
- **Reduce transparency:** solid materials and scheme ink (§5.3). **Reduce motion:** §7.8.
- **Contrast floor:** text 4.5:1 (label_1, label_2, accent_text on every plane; checked over glass by §5.3); symbols
  and control edges 3:1. See deviations.md for normal shell glass over bright backgrounds.
- **Screen readers:** every control has a name and a role; the center island announces banners and live activity
  changes politely; Grow and Return move focus into and back out of the surface.

