#pragma once

#include "session.h"
#include "settings.h"
#include "ui/text/document_input.h"
#include "ui/themes/theme_package.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>

class Node;
class Renderer;

namespace editor {

  // How a document's text looks: one description the editor's panes and the Preferences preview both build from.
  struct TextStyle {
    std::string family; // empty: the interface font
    float size = 13.0F; // px, scaled
    float scale = 1.0F; // ui_scale
    bool prose = false; // Markdown in the interface font
    desk::themes::ThemeSpec scheme = desk::themes::Theme::System;
    ThemePalette palette;
    bool themed = false;               // not the System scheme: the palette's colours replace the role colours
    std::uint32_t whitespaceInk = 0;   // 0xRRGGBBAA of the space and tab marks
  };

  // The monospace family and size of the settings; also what the line numbers use.
  [[nodiscard]] std::string monoFamily(const EditorSettings& settings);
  // A scheme other than System: its palette's colours replace the desktop's role colours.
  [[nodiscard]] bool isThemed(const desk::themes::ThemeSpec& scheme);
  [[nodiscard]] TextStyle textStyle(const EditorSettings& settings, const desk::themes::ThemeSpec& scheme, const Page& page,
                                    float scale);
  // Font, size, tabs, wrap, spacing, whitespace marks, colours and syntax colours of a field showing `page`'s text.
  // `ready` runs when the language's grammar has loaded.
  void styleField(desk::text::DocumentInput& field, const TextStyle& style, const EditorSettings& settings,
                  const Page& page, std::function<void()> ready);

  // The width of one character of the field's font, from the renderer.
  [[nodiscard]] float characterAdvance(const TextStyle& style, Renderer& measure);

  // Where the line numbers and the text sit in a pane `width` wide. The field is `width - spacer` wide and starts
  // after a `spacer`; the numbers are drawn at `gutterX`. "Limit line width" centres a column of `column` characters.
  struct FieldLayout {
    float spacer = 0.0F;
    float padding = 0.0F;
    float gutterX = 0.0F;
  };
  [[nodiscard]] FieldLayout fieldLayout(const TextStyle& style, const EditorSettings& settings, float advance,
                                        float width, float gutterWidth);

  // The line numbers beside a field and everything else drawn from the field's own rows: `node` holds the labels
  // (none when line numbers are off); `update` numbers the lines `field` shows now, marks the caret's line, and
  // places the current-line band, the search matches on screen (the selected one as the current), the bracket pair and
  // the column guide. `renumber` false: only the matches changed, the numbers stand.
  struct FieldChrome {
    std::unique_ptr<Node> node;
    std::function<void(desk::text::DocumentInput& field, const desk::text::Document& document, Renderer& measure,
                       std::span<const Selection> matches, bool renumber)> update;
  };
  [[nodiscard]] FieldChrome fieldChrome(const TextStyle& style, const EditorSettings& settings, const FieldLayout& layout,
                                        float advance, float gutterWidth, float height);

} // namespace editor
