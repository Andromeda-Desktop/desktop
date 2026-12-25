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
