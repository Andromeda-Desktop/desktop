#pragma once

#include "session.h"
#include "settings.h"
#include "ui/text/document_input.h"
#include "ui/themes/theme_package.h"

#include <functional>
#include <memory>
#include <string>

class Node;
class Renderer;

namespace editor {

  // How a document's text looks: one description the editor's panes and the Preferences preview both build from.
  struct TextStyle {
    std::string family; // empty: the interface font
    float size = 13.0F; // px, scaled
    bool prose = false; // Markdown in the interface font
    desk::themes::ThemeSpec scheme = desk::themes::Theme::System;
    ThemePalette palette;
    bool themed = false; // not the System scheme: the palette's colours replace the role colours
  };

  // The monospace family and size of the settings; also what the line numbers use.
  [[nodiscard]] std::string monoFamily(const EditorSettings& settings);
  // A scheme other than System: its palette's colours replace the desktop's role colours.
  [[nodiscard]] bool isThemed(const desk::themes::ThemeSpec& scheme);
  [[nodiscard]] TextStyle textStyle(const EditorSettings& settings, const desk::themes::ThemeSpec& scheme, const Page& page,
                                    float scale);
  // Font, size, tabs, wrap, colours and syntax colours of a field showing `page`'s text. `ready` runs when the
  // language's grammar has loaded.
  void styleField(desk::text::DocumentInput& field, const TextStyle& style, const EditorSettings& settings,
                  const Page& page, std::function<void()> ready);

  // The line numbers beside a field: `node` holds the labels (none when line numbers are off); `update` numbers the
  // lines `field` shows now and marks the caret's line.
  struct Gutter {
    std::unique_ptr<Node> node;
    std::function<void(desk::text::DocumentInput& field, const desk::text::Document& document, Renderer& measure)> update;
  };
  [[nodiscard]] Gutter lineNumbers(const TextStyle& style, const EditorSettings& settings, float width, float height);

} // namespace editor
