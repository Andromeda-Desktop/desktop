# Andromeda design rulebook

Status: approved 2026-11-02. Built on "The Lens" (.agent/mockups/language.html).
`docs/design/rulebook.html` is the one page to read: these chapters with live, interruptible demos and the deviation
map (build: `python3 docs/design/build_rulebook.py`). This book is the only design source. A value that is not in
this book, or not derived by one of its rules, is a bug. `protocol/design-tokens.toml` holds the same values as data;
when the two differ, this book wins and the TOML is fixed.

Chapters live in `rulebook/`; read only the chapter you need. `§9.14` means chapter 9, section 9.14.

- rulebook/00-how-to-use.md: 0. How to use this book
- rulebook/01-principles.md: 1. Principles
- rulebook/02-space-size-shape.md: 2. Space, size and shape
- rulebook/03-type.md: 3. Type
- rulebook/04-colour.md: 4. Colour
- rulebook/05-material-depth.md: 5. Material and depth
- rulebook/06-lens.md: 6. The lens (selection object)
- rulebook/07-motion.md: 7. Motion
- rulebook/08-layout.md: 8. Layout and composition
- rulebook/09a-components-chrome.md: 9 Components: notation, 9.1-9.4 bar islands, center island, control center sheet, dock
- rulebook/09b-components-controls.md: 9.5-9.13 buttons, fields, lists, indicators, menus, dialogs, notifications, windows, states
- rulebook/09c-launcher-lock-cc.md: 9.14-9.16, 9.18-9.20 launcher, lock screen, control center, on-screen keyboard, photo edits, photo library
- rulebook/09d-apps.md: 9.17 app windows, the design language for every app
- rulebook/09e-capture.md: 9.18 recording
- rulebook/09f-markup.md: 9.19 the mark-up window
- rulebook/10-icons-cursors.md: 10. Icons and cursors
- rulebook/11-accessibility.md: 11. Accessibility and focus
- rulebook/12-density.md: 12. Density
- rulebook/13-sound.md: 13. Sound
- rulebook/14-writing.md: 14. Writing
- rulebook/15-review-checklist.md: 15. Review checklist
- rulebook/16-performance.md: 16. Performance
