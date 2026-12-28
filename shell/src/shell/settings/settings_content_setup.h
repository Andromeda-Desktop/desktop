#pragma once

#include "shell/desktop_layout/desktop_layout.h"
#include "shell/settings/setup_words.h"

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

namespace setup {
  class Steps;
}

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
    std::function<void(Flex&)> afterHero; // the sections between the hero card and the previous setups
  };

  void addSetupPage(Flex& content, const SetupDrawing& draw, SetupPageView view);
  // The pill button of a row of the page.
  [[nodiscard]] std::unique_ptr<Node> setupRowButton(std::string text, float scale, std::function<void()> onClick);

  // One line of text with a chevron, or a link, that opens the list under it.
  struct SetupNotice {
    std::string text;
    std::vector<std::string> lines;
    bool open = false;
    std::function<void()> onToggle;
    std::string link = {}; // the link's words; empty: a chevron
  };

  // A file or folder of the user's own in the export sheet (mockup screen 9).
  struct SetupOwnRow {
    std::string path;
    std::string detail;
    bool folder = false;
    std::function<void()> remove;
  };

  struct SetupOwnListView {
    std::vector<SetupOwnRow> rows;
    bool enabled = true; // false while the list is being changed
    std::function<void()> addFolder;
    std::function<void()> addFile;
  };

  // An entry a setup brings, in the import sheet (screen 10).
  struct SetupOwnEntryRow {
    std::string path;
    std::string detail;
    bool folder = false;
    bool on = false;
    bool open = false;
    std::vector<std::string> files;
    std::function<void()> onToggle; // shows or hides `files`
    std::function<void(bool)> onSwitch;
  };

  // The card of the steps that run after a setup is kept; nothing when none is open. `look` restyles each card for a
  // host that is not a Settings page.
  void addSetupSteps(Flex& content, float scale, setup::Steps& steps, const std::function<void(Flex&)>& look = {});

  // Names under a heading, in one card each.
  struct SetupNameList {
    std::string title; // may be empty
    std::vector<std::string> names;
  };
  void addSetupNameLists(Flex& body, float scale, const std::vector<SetupNameList>& lists);

  struct SetupPartRow {
    setup::Part part = setup::Part::Look;
    std::string name = {}; // empty: the part's own
    std::string value;
    bool on = false;
    bool enabled = true;
    std::function<void(bool)> onSwitch; // empty: no switch
    std::function<void()> onOpen;       // empty: no chevron
  };

  // A grouped card inside one of the page's dialogs.
  [[nodiscard]] Flex& addSetupCard(Flex& body, float scale);
  void addSetupParts(Flex& body, float scale, std::vector<SetupPartRow> rows);
  void addSetupNotice(Flex& body, float scale, std::string_view glyph, SetupNotice notice);
  // A footnote line with a symbol ("Never included: ...").
  void addSetupNote(Flex& body, float scale, std::string_view glyph, std::string text, ColorRole glyphRole);
  void addSetupBusy(Flex& body, float scale, std::string text);
  void addSetupOwnList(Flex& body, float scale, SetupOwnListView view);
  void addSetupOwnEntries(Flex& body, float scale, std::vector<SetupOwnEntryRow> rows);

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
