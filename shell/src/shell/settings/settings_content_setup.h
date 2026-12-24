#pragma once

#include "shell/desktop_layout/desktop_layout.h"
#include "shell/setup/setup_words.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

class Button;
class Flex;
class Node;
class Renderer;

// Nodes of the Your Setup page, its export sheet and its import sheet (mockup setup-file.html, screens 1 to 5).
namespace settings {

  struct SetupDrawing {
    float scale = 1.0F;
    Renderer* renderer = nullptr; // null before the first frame: no pictures yet
    std::function<void()> redraw; // a picture decoded late
  };

  struct SetupPreviousRow {
    std::string title;
    std::string when;
    std::function<void()> restore;
  };

  struct SetupPageView {
    desktop_layout::Miniature desktop;
    std::vector<SetupPreviousRow> previous;
    std::string previousError; // shown in place of the list when it cannot be read
    std::function<void()> onImport;
    std::function<void()> onExport;
  };

  void addSetupPage(Flex& content, const SetupDrawing& draw, SetupPageView view);

  // One line of text with a chevron that opens the list under it.
  struct SetupNotice {
    std::string text;
    std::vector<std::string> lines;
    bool open = false;
    std::function<void()> onToggle;
  };

  struct SetupPartRow {
    setup::Part part = setup::Part::Look;
    std::string value;
    bool on = false;
    bool enabled = true;
    std::function<void(bool)> onSwitch;
    std::function<void()> onOpen; // empty: no chevron
  };

  void addSetupParts(Flex& body, float scale, std::vector<SetupPartRow> rows);
  void addSetupNotice(Flex& body, float scale, std::string_view glyph, SetupNotice notice);
  // A footnote line with a symbol ("Never included: ...").
  void addSetupNote(Flex& body, float scale, std::string_view glyph, std::string text, ColorRole glyphRole);
  void addSetupBusy(Flex& body, float scale, std::string text);

  struct SetupHeadView {
    desktop_layout::Miniature picture;
    std::string name;
    std::string saved;
    std::string version;
  };
  void addSetupHead(Flex& body, const SetupDrawing& draw, const SetupHeadView& head);

  void addSetupModeRow(Flex& body, float scale, bool add, std::function<void(bool)> onChange);

  struct SetupChangesView {
    std::vector<setup::ChangeRow> rows;
    std::string defaults; // empty: no line
  };
  void addSetupChanges(Flex& body, float scale, const SetupChangesView& view);

  struct SetupCommandRow {
    std::string when;
    std::string text; // setup::commandText, never cut
    bool on = false;
    bool plugin = false;
    std::function<void(bool)> onSwitch;
  };
  void addSetupCommands(Flex& body, float scale, const std::vector<SetupCommandRow>& rows);

  struct SetupFooterButton {
    std::string text;
    bool primary = false;
    bool enabled = true;
    bool busy = false;
    std::function<void()> onClick;
    Button** out = nullptr;
  };
  [[nodiscard]] std::unique_ptr<Node>
  makeSetupFooter(float scale, std::string note, std::vector<SetupFooterButton> buttons);

} // namespace settings
