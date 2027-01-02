#include "viewer_window.h"

#include "app/app_window.h"
#include "app/command_table.h"
#include "app/app_popover.h"
#include "bar_parts.h"
#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/scroll_view.h"
#include "ui/controls/search_picker.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "tool_finder.h"
#include "util/fuzzy_match.h"

#include <array>
#include <cmath>
#include <utility>

// Office mode: the tools of a Word file in a bar across the top of the pages, instead of the few at their foot. They are
// the same ones (word_tools.h). Going from one to the other moves nothing: not the line in view, the caret or Undo.
namespace viewer {

  namespace {
    constexpr float kFontWide = 184.0F;
    constexpr float kNamesFrom = 760.0F; // the width of a window whose title line has room for the word

    constexpr float kSectionHigh = 28.0F;
    // Cards in the two rows: names of other tools go before the fourth; the last one shows the style at the caret.
    constexpr std::array<std::size_t, 2> kLeastStyles{4, 1};
    constexpr std::size_t kMostStyles = 12;
    constexpr std::size_t kMostFills = 6;

    struct OfficeTool {
      const char* id; // as Find a tool has it
      const char* glyph;
      const char* name;
    };

    std::vector<OfficeTool> toolsOf(ViewerWindow::Section section) {
      switch (section) {
      case ViewerWindow::Section::Write: return {{"edit.replace", "replace", "viewer.word.replace"}, {"edit.select-all", "select-all", "viewer.word.select-all"}};
      case ViewerWindow::Section::Insert:
        return {{"word.page-break", "page-break", "viewer.word.page-break"}, {"word.symbol", "omega", "viewer.word.symbol"}, {"word.date", "calendar", "viewer.word.date"}};
      }
      return {};
    }

    const char* nameOf(ViewerWindow::Section section) {
      return section == ViewerWindow::Section::Insert ? "viewer.office.insert" : "viewer.office.write";
    }

    // The open one of a few names beside each other: a quiet ground, as it is no button to press.
    Button::ButtonPalette tabPalette() {
      Button::ButtonPalette p = litPalette();
      for (Button::ButtonStateColors* state : {&p.normal, &p.hover, &p.pressed}) {
        state->label = colorSpecFromRole(ColorRole::Label2);
      }
      p.selected = {.bg = colorSpecFromRole(ColorRole::Fill2), .border = clearColorSpec(), .label = colorSpecFromRole(ColorRole::Label1)};
      return p;
    }

    std::unique_ptr<Node> groupLine(float s, bool two) {
      return ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP8 * s},
                     ui::box({.fill = colorSpecFromRole(ColorRole::Separator), .width = std::max(1.0F, 0.5F * s),
                              .height = (two ? 2.0F * Tokens::sizeControlM - Tokens::spaceP4 : Tokens::spaceP16) * s}));
    }
  } // namespace

  Button::ButtonPalette litPalette() {
    const ColorSpec clear = clearColorSpec();
    const Button::ButtonStateColors rest{.bg = clear, .border = clear, .label = colorSpecFromRole(ColorRole::Label1)};
    Button::ButtonPalette p{.normal = rest, .hover = rest, .pressed = rest, .disabled = rest, .selected = rest};
    p.hover.bg = colorSpecFromRole(ColorRole::Fill1);
    p.pressed.bg = colorSpecFromRole(ColorRole::Fill2);
    p.disabled.label = colorSpecFromRole(ColorRole::Label2);
    p.selected = {.bg = colorSpecFromRole(ColorRole::Accent, 0.16F), .border = clear, .label = colorSpecFromRole(ColorRole::AccentText)};
    return p;
  }

  // In the window of Office the frame stands before the file is there, so that it doesn't come in later.
  bool ViewerWindow::office() const {
    const bool word = isWord() || (m_mode == Mode::Loading && m_word && m_officeWindow.value_or(false));
    return m_office && word && !flows() && !m_window.fullscreen();
  }

  // `form`: 0 two rows with names in the section, 1 two rows without them, 2 one row, where the rest is in the menus beside
  // what stays, 3 the same in the least room. Clipboard, letters and paragraphs stand first and look the same whichever
  // section is open.
  std::unique_ptr<Flex> ViewerWindow::buildOfficeTools(int form) {
    const float s = m_window.uiScale();
    const float side = Tokens::sizeControlM * s;
    const float round = Style::scaledRadius(Tokens::radiusR8, s);
    const float gap = Tokens::spaceP4 * s;
    m_wordBar = {};
    auto bar = ui::row({.align = FlexAlign::Center});
    const auto command = [&](const char* glyph, const char* name, bool named, std::function<void()> run) {
      return ui::button({.text = named ? std::optional(i18n::tr(name)) : std::nullopt, .glyph = std::string(glyph), .glyphSize = Tokens::sizeSymbol * s,
                         .contentAlign = named ? ButtonContentAlign::Start : ButtonContentAlign::Center, .variant = ButtonVariant::Ghost,
                         .tooltip = named ? std::nullopt : std::optional(i18n::tr(name)), .radius = round,
                         .width = named ? std::nullopt : std::optional(side), .height = side, .onClick = std::move(run)});
    };
    const auto sizes = [&] {
      auto well = ui::row({.align = FlexAlign::Center, .fill = colorSpecFromRole(ColorRole::Fill1), .radius = round, .height = side});
      well->setPadding(0.0F, Tokens::spaceP4 * s, 0.0F, 0.0F);
      well->addChild(wordSizeField());
      well->addChild(wordMore(&m_wordBar.sizes, "viewer.type.size", &ViewerWindow::wordSizes, round));
      return well;
    };
    const auto row = [&] { return ui::row({.align = FlexAlign::Center, .gap = gap}); };
    const auto put = [&](Flex& to, std::initializer_list<WordTool> tools) {
      for (const WordTool tool : tools) {
        to.addChild(wordButton(tool, round));
      }
    };
    const auto two = [&](std::unique_ptr<Flex> above, std::unique_ptr<Flex> below) {
      auto both = ui::column({.align = FlexAlign::Start, .gap = gap});
      both->addChild(std::move(above));
      both->addChild(std::move(below));
      bar->addChild(std::move(both));
    };
    const auto lines = [&] {
      return ui::button({.out = &m_wordBar.lines, .glyph = std::string("line-height"), .glyphSize = Tokens::sizeSymbol * s, .variant = ButtonVariant::Ghost,
                         .tooltip = i18n::tr("viewer.word.line-space"), .radius = round, .width = side, .height = side, .onClick = [this] { wordLines(); }});
    };
    const auto tool = [this](const char* id) { return [this, id] { runTool(id); }; };
    const auto known = [this](std::string_view id, std::unique_ptr<Button> button) { // a menu or a panel opens under it
      if (id == "edit.replace") {
        m_wordBar.replace = button.get();
      } else if (id == "word.symbol") {
        m_wordBar.signs = button.get();
      } else if (id == "word.date") {
        m_wordBar.dates = button.get();
      } else if (id == "word.painter") {
        m_wordBar.painter = button.get();
      }
      return button;
    };

    if (form >= 2) {
      const bool few = m_wordBar.few = form >= 3;
      const std::size_t more = few ? 0 : m_styleCards; // tools that the width still has room for, in this order
      const auto letterCase = [&] {
        auto button = command("letter-case", "viewer.word.case", false, tool("word.case"));
        m_wordBar.letterCase = button.get();
        return button;
      };
      bar->setGap(few ? 0.0F : gap);
      bar->addChild(wordFontWell(few ? 96.0F : 120.0F, round));
      bar->addChild(ui::node({.width = gap}));
      bar->addChild(sizes());
      bar->addChild(groupLine(s, false));
      put(*bar, {WordTool::Bold});
      if (!few) {
        put(*bar, {WordTool::Italic, WordTool::Under});
      }
      bar->addChild(wordMore(&m_wordBar.letters, "viewer.word.letters", &ViewerWindow::wordLetters, round));
      bar->addChild(wordInk(false, round));
      if (more >= 2) {
        bar->addChild(wordInk(true, round));
      }
      if (more >= 6) {
        bar->addChild(letterCase());
      }
      bar->addChild(groupLine(s, false));
      if (more >= 1) {
        auto styles = command("h-1", "viewer.word.styles", false, tool("word.style"));
        m_wordBar.moreStyles = styles.get();
        bar->addChild(std::move(styles));
      }
      bar->addChild(ui::button({.out = &m_wordBar.paragraph, .glyph = std::string("align-left"), .glyphSize = Tokens::sizeSymbol * s,
                                .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("viewer.word.paragraph"), .radius = round, .width = side,
                                .height = side, .onClick = [this] { wordParagraph(); }}));
      if (more >= 4) {
        bar->addChild(lines());
      }
      bar->addChild(groupLine(s, false));
      bar->addChild(command("clipboard", "desk.edit.paste", false, tool("word.paste")));
      if (more >= 5) {
        auto painter = command("brush", "viewer.word.painter", false, tool("word.painter"));
        painter->setCustomPalette(litPalette());
        bar->addChild(known("word.painter", std::move(painter)));
      }
      if (more >= 3) {
        bar->addChild(known("edit.replace", command("replace", "viewer.word.replace", false, tool("edit.replace"))));
      }
      bar->addChild(ui::button({.out = &m_wordBar.rest, .glyph = std::string("dots"), .glyphSize = Tokens::sizeSymbol * s, .variant = ButtonVariant::Ghost,
                                .tooltip = i18n::tr("viewer.office.rest"), .radius = round, .width = side, .height = side,
                                .onClick = [this] { officeRest(); }}));
      showWordLooks();
      return bar;
    }

    auto above = row();
    auto below = row();
    above->addChild(command("clipboard", "desk.edit.paste", form == 0, tool("word.paste")));
    below->addChild(command("scissors", "desk.edit.cut", false, tool("word.cut")));
    below->addChild(command("copy", "desk.edit.copy", false, tool("word.copy")));
    auto painter = command("brush", "viewer.word.painter", false, tool("word.painter"));
    painter->setCustomPalette(litPalette());
    below->addChild(known("word.painter", std::move(painter)));
    two(std::move(above), std::move(below));
    bar->addChild(groupLine(s, true));

    above = row();
    below = row();
    above->addChild(wordFontWell(kFontWide, round));
    above->addChild(sizes());
    put(*above, {WordTool::Larger, WordTool::Smaller});
    above->addChild(ui::button({.out = &m_wordBar.letterCase, .glyph = std::string("letter-case"), .glyphSize = Tokens::sizeSymbol * s, .variant = ButtonVariant::Ghost,
                                .tooltip = i18n::tr("viewer.word.case"), .radius = round, .width = side, .height = side, .onClick = [this] { wordCase(); }}));
    put(*above, {WordTool::Plain});
    put(*below, {WordTool::Bold, WordTool::Italic, WordTool::Under, WordTool::Struck, WordTool::Below, WordTool::Above});
    below->addChild(wordInk(false, round));
    below->addChild(wordInk(true, round));
    two(std::move(above), std::move(below));
    bar->addChild(groupLine(s, true));

    above = row();
    below = row();
    put(*above, {WordTool::Out, WordTool::In});
    above->addChild(lines());
    put(*below, {WordTool::Left, WordTool::Center, WordTool::Right, WordTool::Justified});
    two(std::move(above), std::move(below));

    if (m_section == Section::Write) {
      bar->addChild(groupLine(s, true));
      bar->addChild(buildStyles(std::max(kLeastStyles[form == 0 ? 0 : 1], m_styleCards)));
    }

    // What the section has, two by two.
    const auto section = toolsOf(m_section);
    for (std::size_t i = 0; i < section.size(); i += 2) {
      if (i == 0) {
        bar->addChild(groupLine(s, true));
      }
      above = row();
      below = row();
      above->addChild(known(section[i].id, command(section[i].glyph, section[i].name, form == 0, tool(section[i].id))));
      if (i + 1 < section.size()) {
        below->addChild(known(section[i + 1].id, command(section[i + 1].glyph, section[i + 1].name, form == 0, tool(section[i + 1].id))));
      } else {
        below->addChild(ui::node({.height = side}));
      }
      two(std::move(above), std::move(below));
    }
    showWordLooks();
    return bar;
  }

  // The sections by name; the one that is open is marked.
  std::unique_ptr<Flex> ViewerWindow::buildSections() {
    const float s = m_window.uiScale();
    auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP2 * s});
    for (const Section section : {Section::Write, Section::Insert}) {
      const bool on = section == m_section;
      auto button = ui::button({.text = i18n::tr(nameOf(section)), .fontSize = Style::fontSizeBody * s, .selected = on, .variant = ButtonVariant::Ghost,
                                .customPalette = tabPalette(), .paddingV = 0.0F, .paddingH = Tokens::spaceP12 * s, .radius = Style::scaledRadius(Tokens::radiusR8, s),
                                .height = kSectionHigh * s, .onClick = [this, section] {
                                  if (std::exchange(m_section, section) != section) {
                                    DeferredCall::callLaterIfAlive(m_alive, [this] { m_window.rebuildBars(); });
                                  }
                                }});
      button->label()->setFontWeight(on ? FontWeight::SemiBold : FontWeight::Medium);
      button->inputArea()->setTabFocusKey(nameOf(section));
      row->addChild(std::move(button));
    }
    return row;
  }

  // The tools under the title line, as wide as the window.
  std::unique_ptr<Node> ViewerWindow::buildOffice(Renderer& renderer, float width) {
    const float s = m_window.uiScale();
    auto edgeLine = ui::box({.fill = colorSpecFromRole(ColorRole::Separator), .height = std::max(1.0F, 0.5F * s)});
    if (!office()) { // a PDF beside Word files: the line with the files stays, and its tools are in the bar over the pages
      auto line = ui::column({.align = FlexAlign::Stretch});
      line->setPadding(Tokens::spaceP4 * s, 0.0F, 0.0F, 0.0F);
      line->addChild(std::move(edgeLine));
      return line;
    }
    const float edge = Tokens::spaceP12 * s;
    const float room = width - 2.0F * edge;
    std::unique_ptr<Flex> tools;
    // The same width always gives the same form: the section has the room that the tools before it leave, and two rows
    // stay as long as that is enough for its signs.
    m_officeForm = officeForm(renderer, room);
    m_styleCards = styleCards(room);
    tools = buildOfficeTools(m_officeForm);
    auto both = ui::column({.align = FlexAlign::Stretch});
    auto inner = ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP4 * s});
    inner->setPadding(0.0F, edge, Tokens::spaceP8 * s, edge);
    if (m_officeForm < 2) {
      inner->addChild(buildSections());
    }
    inner->addChild(std::move(tools));
    both->addChild(std::move(inner));
    both->addChild(std::move(edgeLine));
    m_officeBar = both.get();
    return both;
  }

  int ViewerWindow::officeForm(Renderer& renderer, float room) {
    const float s = m_window.uiScale();
    if (m_officeNeeds.scale != s) { // measured once: the widths do not hang on the text
      const Section open = m_section;
      m_styleCards = 0; // the least of each form
      std::array<float, 3> needs{};
      for (const Section section : {Section::Write, Section::Insert}) {
        m_section = section;
        for (int form = 0; form < 3; ++form) {
          needs[static_cast<std::size_t>(form)] = std::max(needs[static_cast<std::size_t>(form)], buildOfficeTools(form)->measure(renderer, {}).width);
        }
      }
      m_section = open;
      m_officeNeeds = {.scale = s, .forms = needs};
    }
    int form = 0;
    while (form < 3 && m_officeNeeds.forms[static_cast<std::size_t>(form)] > room) {
      ++form;
    }
    return form;
  }

  // What the other tools leave goes to the styles, or in one row to more tools.
  std::size_t ViewerWindow::styleCards(float room) const {
    if (m_officeForm >= 3) {
      return 0;
    }
    const float spare = room - m_officeNeeds.forms[static_cast<std::size_t>(m_officeForm)];
    if (m_officeForm == 2) {
      const float each = (Tokens::sizeControlM + Tokens::spaceP4) * m_window.uiScale();
      return std::min(kMostFills, static_cast<std::size_t>(std::max(0.0F, spare / each)));
    }
    return std::min(kMostStyles, kLeastStyles[static_cast<std::size_t>(m_officeForm)] + static_cast<std::size_t>(std::max(0.0F, spare / styleCardStep())));
  }

  // The window has another width.
  void ViewerWindow::fitOffice(float width) {
    if (m_officeBar == nullptr || m_officeNeeds.scale <= 0.0F) {
      return;
    }
    const float room = width - 2.0F * Tokens::spaceP12 * m_window.uiScale();
    int form = 0;
    while (form < 3 && m_officeNeeds.forms[static_cast<std::size_t>(form)] > room) {
      ++form;
    }
    if (form != m_officeForm || (form < 3 && styleCards(room) != m_styleCards) || (width < kFootNarrow * m_window.uiScale()) != m_footNarrow) {
      DeferredCall::callLaterIfAlive(m_alive, [this] { m_window.rebuildBars(); });
    }
  }

  // What has no room in one row, by name.
  void ViewerWindow::officeRest() {
    std::vector<ContextMenuControlEntry> entries;
    std::vector<std::string> ids;
    const auto add = [&](const OfficeTool& tool) {
      entries.push_back({.id = static_cast<std::int32_t>(ids.size()), .label = i18n::tr(tool.name), .glyph = tool.glyph});
      ids.emplace_back(tool.id);
    };
    add({"word.cut", "scissors", "desk.edit.cut"});
    add({"word.copy", "copy", "desk.edit.copy"});
    add({"word.painter", "brush", "viewer.word.painter"});
    entries.push_back({.separator = true});
    add({"word.style", "h-1", "viewer.word.styles"});
    add({"word.case", "letter-case", "viewer.word.case"});
    for (const Section section : {Section::Write, Section::Insert}) {
      entries.push_back({.separator = true});
      for (const OfficeTool& tool : toolsOf(section)) {
        add(tool);
      }
    }
    wordMenuAt(m_wordBar.rest, std::move(entries), [this, ids = std::move(ids)](std::int32_t id) {
      if (static_cast<std::size_t>(id) < ids.size()) {
        runTool(ids[static_cast<std::size_t>(id)]);
      }
    });
  }

  void ViewerWindow::forgetOffice() {
    if (m_officeFoot != nullptr) {
      m_pageInput = nullptr;
      m_viewButton = nullptr;
      m_zoomLabel = m_zoomOut = m_zoomIn = nullptr;
      m_zoomSlider = nullptr;
    }
    m_officeBar = nullptr;
    m_officeFoot = nullptr;
    m_wordBar = {};
    m_wordCount = nullptr;
    forgetSearch();
  }

  void ViewerWindow::toggleOffice() {
    if (!isWord()) {
      return;
    }
    m_office = !m_office;
    saveViewState();
    if (m_officeButton != nullptr) {
      m_officeButton->setSelected(m_office);
    }
    // The line in view stays where it is on the screen: the pages begin lower, or higher, by what the toolbar takes.
    m_keepLine = true;
    if (!m_frameChanged || !m_frameChanged()) {
      rebuild(kAllParts);
    }
  }

  void ViewerWindow::insertPageBreak() {
    if (m_wordEdit) {
      m_wordEdit->pageBreak();
      m_wordEdit->focus();
    }
  }

  namespace {
    // What the Word bar has beside the tools of word_tools.h.
    struct FurtherTool {
      const char* id;
      const char* glyph;
      const char* name;
      const char* place;
    };
    constexpr std::array kFurther{
        FurtherTool{"word.font", "typography", "viewer.type.font", "viewer.office.letters"},
        FurtherTool{"word.size", "text-size", "viewer.type.size", "viewer.office.letters"},
        FurtherTool{"word.color", "palette", "viewer.word.ink", "viewer.office.letters"},
        FurtherTool{"word.marker", "highlight", "viewer.word.marker", "viewer.office.letters"},
        FurtherTool{"word.lines", "line-height", "viewer.word.line-space", "viewer.office.paragraph"},
        FurtherTool{"word.style", "h-1", "viewer.word.styles", "viewer.office.paragraph"},
        FurtherTool{"word.case", "letter-case", "viewer.word.case", "viewer.office.letters"},
        FurtherTool{"word.painter", "brush", "viewer.word.painter", "viewer.office.clipboard"},
        FurtherTool{"word.symbol", "omega", "viewer.word.symbol", "viewer.office.insert"},
        FurtherTool{"word.date", "calendar", "viewer.word.date", "viewer.office.insert"},
        FurtherTool{"word.page-break", "page-break", "viewer.word.page-break", "viewer.office.insert"},
        FurtherTool{"word.cut", "scissors", "desk.edit.cut", "viewer.office.clipboard"},
        FurtherTool{"word.paste", "clipboard", "desk.edit.paste", "viewer.office.clipboard"},
    };
    constexpr float kFindWide = 340.0F;
    constexpr float kFindHigh = 380.0F;
  } // namespace

  // Every tool and command.
  std::vector<SearchPickerOption> ViewerWindow::allTools() const {
    std::vector<SearchPickerOption> options;
    const auto add = [&](std::string id, std::string name, const char* glyph, std::string place, const std::optional<KeyChord>& key) {
      if (key && key->sym != 0) {
        place += "  " + keyChordDisplayLabel(*key);
      }
      options.push_back({.value = std::move(id), .label = std::move(name), .description = std::move(place), .icon = glyph});
    };
    for (std::size_t i = 0; i < kWordToolCount; ++i) {
      const WordToolInfo& info = infoOf(static_cast<WordTool>(i));
      add(info.id, i18n::tr(info.name), info.glyph, i18n::tr(i < static_cast<std::size_t>(WordTool::Left) ? "viewer.office.letters" : "viewer.office.paragraph"), info.key);
    }
    for (const FurtherTool& tool : kFurther) {
      add(tool.id, i18n::tr(tool.name), tool.glyph, i18n::tr(tool.place), std::nullopt);
    }
    for (const AppCommand& command : m_window.commands().commands()) {
      const bool ours = command.group == "File" || command.group == "Edit" || command.group == "View";
      if (ours && command.id != "view.find-tool" && (!command.enabled || command.enabled())) {
        add(command.id, command.label, "chevron-right", m_window.commands().groupTitle(command.group), command.shortcut);
      }
    }
    return options;
  }

  // By what people call them; Enter does it. With the toolbar the one field for the text finds them too.
  void ViewerWindow::findTool() {
    if (!isWord() || !m_wordEdit) {
      return;
    }
    if (m_searchOnTop && m_searchInput != nullptr) {
      m_toolsFirst = true;
      m_window.input().setFocus(m_searchInput->inputArea());
      return;
    }
    const Node* anchor = m_officeButton;
    if (anchor == nullptr) {
      return;
    }
    m_window.openPopover(anchor, kFindWide, kFindHigh, [this, options = allTools()](float s) {
      auto picker = std::make_unique<SearchPicker>();
      picker->setFill(colorSpecFromRole(ColorRole::Popover)); // the page lies under it
      picker->setRadius(Style::scaledMenuRadius(s));
      picker->clearBorder();
      picker->setPlaceholder(i18n::tr("viewer.office.find"));
      picker->setEmptyText(i18n::tr("viewer.office.find-none"));
      picker->setScore([](const SearchPickerOption& option, std::string_view query) {
        const double fit = tools::fits(query, option.label, tools::wordsFor(option.value));
        return fit > 0.0 ? fit : FuzzyMatch::noMatchScore;
      });
      picker->setOptions(options);
      picker->setSize(kFindWide * s, kFindHigh * s);
      picker->filterInputArea()->setTabFocusKey(AppPopover::kFocusKey);
      picker->setOnCancel([this] { m_window.closePopover(); });
      picker->setOnActivated([this](const SearchPickerOption& option) {
        DeferredCall::callLaterIfAlive(m_alive, [this, id = option.value] {
          m_window.closePopover();
          DeferredCall::callLaterIfAlive(m_alive, [this, id] { runTool(id); }); // it can open a list of its own
        });
      });
      return picker;
    });
  }

  void ViewerWindow::runTool(const std::string& id) {
    if (!m_wordEdit) {
      return;
    }
    for (std::size_t i = 0; i < kWordToolCount; ++i) {
      if (id == infoOf(static_cast<WordTool>(i)).id) {
        useWordTool(static_cast<WordTool>(i));
        return;
      }
    }
    if (id == "word.font") {
      wordFonts();
    } else if (id == "word.size") {
      wordSizes();
    } else if (id == "word.color") {
      wordInks(m_wordBar.color, true, false);
    } else if (id == "word.marker") {
      wordInks(m_wordBar.marker != nullptr ? m_wordBar.marker : m_wordBar.color, false, true);
    } else if (id == "word.lines") {
      wordLines();
    } else if (id == "word.style") {
      wordStyles();
    } else if (id == "word.case") {
      wordCase();
    } else if (id == "word.painter") {
      pickUpLook();
      m_wordEdit->focus();
    } else if (id == "word.symbol") {
      wordSigns();
    } else if (id == "word.date") {
      wordDates();
    } else if (id == "word.page-break") {
      insertPageBreak();
    } else if (id == "word.cut" || id == "word.copy") {
      m_wordEdit->copy(id == "word.cut");
      m_wordEdit->focus();
    } else if (id == "word.paste") {
      m_wordEdit->paste();
      m_wordEdit->focus();
    } else {
      m_window.commands().run(id);
    }
  }

  std::unique_ptr<Button> ViewerWindow::buildOfficeButton() {
    const float s = m_window.uiScale();
    const bool named = m_window.contentSize().first >= kNamesFrom * s;
    const float side = Tokens::sizeControlM * s;
    return ui::button({.out = &m_officeButton, .text = named ? std::optional(i18n::tr("viewer.office.mode")) : std::nullopt,
                       .glyph = std::string("layout-navbar"), .glyphSize = Tokens::sizeSymbol * s, .selected = m_office, .variant = ButtonVariant::Ghost,
                       .customPalette = litPalette(),
                       .tooltip = i18n::tr("viewer.office.mode-tip"), .radius = side / 2.0F, .width = named ? std::nullopt : std::optional(side),
                       .height = side, .onClick = [this] { m_window.commands().run("view.office"); }});
  }

} // namespace viewer
