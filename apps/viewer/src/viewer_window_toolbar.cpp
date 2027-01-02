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

  bool ViewerWindow::office() const { return m_office && isWord() && !flows() && !m_window.fullscreen(); }

  // `fit`: 0 with names, 1 without them, 2 in one row, where the rest is in the menus beside what stays.
  std::unique_ptr<Flex> ViewerWindow::buildOfficeTools(int fit) {
    const float s = m_window.uiScale();
    const float side = Tokens::sizeControlM * s;
    const float round = Style::scaledRadius(Tokens::radiusR8, s);
    const float gap = Tokens::spaceP4 * s;
    m_wordBar = {};
    auto bar = ui::row({.align = FlexAlign::Center});
    bar->setPadding(gap, Tokens::spaceP12 * s, Tokens::spaceP8 * s, Tokens::spaceP12 * s);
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
    const auto words = [this](void (WordEdit::*run)()) {
      return [this, run] {
        if (m_wordEdit) {
          ((*m_wordEdit).*run)();
          m_wordEdit->focus();
        }
      };
    };

    if (fit >= 2) {
      const bool few = m_wordBar.few = fit >= 3;
      bar->setGap(few ? 0.0F : Tokens::spaceP4 * s);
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
      bar->addChild(groupLine(s, false));
      bar->addChild(ui::button({.out = &m_wordBar.paragraph, .glyph = std::string("align-left"), .glyphSize = Tokens::sizeSymbol * s,
                                .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("viewer.word.paragraph"), .radius = round, .width = side,
                                .height = side, .onClick = [this] { wordParagraph(); }}));
      bar->addChild(groupLine(s, false));
      bar->addChild(command("clipboard", "desk.edit.paste", false, words(&WordEdit::paste)));
      bar->addChild(command("search", "viewer.commands.find", false, [this] { m_window.commands().run("edit.find"); }));
      showWordLooks();
      return bar;
    }

    auto above = row();
    auto below = row();
    above->addChild(command("clipboard", "desk.edit.paste", false, words(&WordEdit::paste)));
    below->addChild(command("copy", "desk.edit.copy", false, [this] {
      if (m_wordEdit) {
        m_wordEdit->copy();
        m_wordEdit->focus();
      }
    }));
    two(std::move(above), std::move(below));
    bar->addChild(groupLine(s, true));

    above = row();
    below = row();
    above->addChild(wordFontWell(kFontWide, round));
    above->addChild(sizes());
    put(*above, {WordTool::Larger, WordTool::Smaller});
    put(*below, {WordTool::Bold, WordTool::Italic, WordTool::Under, WordTool::Struck, WordTool::Above, WordTool::Below});
    below->addChild(wordInk(false, round));
    below->addChild(wordInk(true, round));
    put(*below, {WordTool::Plain});
    two(std::move(above), std::move(below));
    bar->addChild(groupLine(s, true));

    above = row();
    below = row();
    put(*above, {WordTool::Out, WordTool::In});
    above->addChild(ui::button({.out = &m_wordBar.lines, .glyph = std::string("line-height"), .glyphSize = Tokens::sizeSymbol * s,
                                .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("viewer.word.line-space"), .radius = round, .width = side,
                                .height = side, .onClick = [this] { wordLines(); }}));
    put(*below, {WordTool::Left, WordTool::Center, WordTool::Right, WordTool::Justified});
    two(std::move(above), std::move(below));
    bar->addChild(groupLine(s, true));

    above = row();
    below = row();
    above->addChild(command("search", "viewer.commands.find", fit == 0, [this] { m_window.commands().run("edit.find"); }));
    below->addChild(command("page-break", "viewer.word.page-break", fit == 0, [this] { insertPageBreak(); }));
    two(std::move(above), std::move(below));
    showWordLooks();
    return bar;
  }

  std::unique_ptr<Node> ViewerWindow::buildOffice(Renderer& renderer) {
    const float s = m_window.uiScale();
    std::unique_ptr<Flex> tools;
    for (int fit = 0; fit < 4; ++fit) {
      tools = buildOfficeTools(fit);
      if (tools->measure(renderer, {}).width <= m_areaWidth) {
        break;
      }
    }
    auto both = ui::column({.align = FlexAlign::Stretch});
    both->addChild(std::move(tools));
    both->addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Separator), .height = std::max(1.0F, 0.5F * s)}));
    return both;
  }

  void ViewerWindow::addOffice(Renderer& renderer, Node& root) {
    auto bar = buildOffice(renderer);
    m_officeHeight = bar->measure(renderer, {.maxWidth = m_areaWidth, .hasMaxWidth = true}).height;
    m_officeBar = root.insertChildAt(0, std::move(bar));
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
    if (m_toolField != nullptr) {
      m_toolField->setVisible(m_office);
    }
    syncFindButton();
    if (m_root == nullptr || m_scroll == nullptr || m_bars == nullptr) {
      rebuild(kPages);
      return;
    }
    m_window.updateInPlace([this](Renderer& renderer) {
      const float was = m_officeBar != nullptr ? m_officeHeight : 0.0F;
      std::unique_ptr<Node> old;
      if (m_officeBar != nullptr) {
        old = m_root->removeChild(std::exchange(m_officeBar, nullptr));
      }
      m_wordBar = {};
      if (office()) {
        addOffice(renderer, *m_root);
      }
      // The line in view stays where it is on the screen: the pages begin lower, or higher, by the height of the bar.
      m_scroll->requestScrollToOffset(std::max(0.0F, m_scroll->scrollOffset() + (m_officeBar != nullptr ? m_officeHeight : 0.0F) - was));
      refillBars(renderer);
    });
    m_window.input().syncPointerHover();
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
        FurtherTool{"word.page-break", "page-break", "viewer.word.page-break", "viewer.office.insert"},
        FurtherTool{"word.cut", "scissors", "desk.edit.cut", "viewer.office.clipboard"},
        FurtherTool{"word.paste", "clipboard", "desk.edit.paste", "viewer.office.clipboard"},
    };
    constexpr float kFindWide = 340.0F;
    constexpr float kFindHigh = 380.0F;
  } // namespace

  // Every tool and command by what people call it; Enter does it.
  void ViewerWindow::findTool() {
    if (!isWord() || !m_wordEdit) {
      return;
    }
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
    const Node* anchor = m_toolField != nullptr && m_toolField->visible() ? m_toolField : m_officeButton;
    if (anchor == nullptr) {
      return;
    }
    m_window.openPopover(anchor, kFindWide, kFindHigh, [this, options = std::move(options)](float s) {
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
    } else if (id == "word.page-break") {
      insertPageBreak();
    } else if (id == "word.cut") {
      m_wordEdit->copy(true);
    } else if (id == "word.paste") {
      m_wordEdit->paste();
      m_wordEdit->focus();
    } else {
      m_window.commands().run(id);
    }
  }

  std::unique_ptr<Button> ViewerWindow::buildToolField() {
    const float s = m_window.uiScale();
    const float side = Tokens::sizeControlM * s;
    const ColorSpec clear = clearColorSpec();
    const Button::ButtonStateColors rest{.bg = colorSpecFromRole(ColorRole::Fill1), .border = clear, .label = colorSpecFromRole(ColorRole::Label2)};
    Button::ButtonPalette look{.normal = rest, .hover = rest, .pressed = rest, .disabled = rest, .selected = rest};
    look.hover.bg = look.pressed.bg = colorSpecFromRole(ColorRole::Fill2);
    auto field = ui::button({.out = &m_toolField, .text = i18n::tr("viewer.office.find"), .glyph = std::string("search"), .glyphSize = Tokens::sizeSymbol * s,
                             .contentAlign = ButtonContentAlign::Start, .variant = ButtonVariant::Ghost, .customPalette = look,
                             .tooltip = i18n::tr("viewer.office.find-tip"), .radius = side / 2.0F, .width = 144.0F * s, .height = side,
                             .onClick = [this] { m_window.commands().run("view.find-tool"); }});
    field->setVisible(m_office);
    return field;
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
