#pragma once

#include <pango/pango-layout.h>

#include <span>

// Strong caret rectangles for many byte indices of one layout, equal to pango_layout_get_cursor_pos for each index,
// in one walk of the layout: Pango finds the line of every index from the top, so a page of stops costs O(n^2).
// `indices` must be ascending and within the layout's text; `out` gets one rectangle per index.
void pangoStrongCarets(PangoLayout* layout, std::span<const int> indices, std::span<PangoRectangle> out);
