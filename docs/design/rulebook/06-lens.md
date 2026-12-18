## 6. The lens (selection object)

The lens is a lifted pane: fill white 92 % (light) or white 14 % (dark), E1 shadow, dark: 0.5 px inner top edge
white 18 %. Inside the lens, text goes to label_1 and weight 600; the symbol takes accent_text.

| Where | Lens shape | Inset in its track |
|---|---|---|
| segmented control | capsule | 2 |
| workspace cells in the left island | capsule 24 | 4 (concentric in the 32 island) |
| tab strip | rect r 8 | 4 |
| dock (focused app) | rect r 20, 56 x 56 | 4 (concentric in the dock, r 24) |
| menu (current item) | rect r 14 | 4 (concentric in the menu, r 18) |
| grouped list in a window | rect r 8 | 4 (concentric in the card, r 12) |
| launcher grid (current cell) | rect r 16 | cell bounds |

States of any selectable item:

| State | Look |
|---|---|
| rest | no fill |
| hover | fill ladder one step (wash) |
| pressed | lens at the P2 press scale, fill dimmed 3 % |
| selected | lens |
| selected + keyboard focus | lens + focus ring (2 px accent, 2 px gap, concentric) |
| disabled | whole item 38 % opacity, no hover |

The lens never fades between items: it travels (§7.6 P1). One track has exactly one lens.

