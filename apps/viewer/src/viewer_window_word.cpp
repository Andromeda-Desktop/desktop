#include "viewer_window.h"

#include "app/app_window.h"
#include "app/command_table.h"
#include "bar_parts.h"
#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "i18n/i18n.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/search_picker.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "word_colors.h"
#include "word_tools.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <utility>
#include <xkbcommon/xkbcommon-keysyms.h>

// The bar of a Word file: how the words at the caret look, and what else can be put in. It stands where the tools of a
// PDF do, with the page and the zoom beside it. It is built once; as the caret moves, what it shows changes in place.
namespace viewer {

  namespace {
    // Eight hues, from dark to pale; the first two rows can be read on white paper.
    constexpr std::array<std::uint32_t, 32> kInks{
        0x000000, 0x7A1F17, 0x7A3A06, 0x5E4500, 0x14492A, 0x084A50, 0x143F7F, 0x47206B, //
        0x5F6368, 0xB3261E, 0xB4540A, 0x8A6100, 0x1E6B3A, 0x0B6E75, 0x1F5FBF, 0x6B2FA0, //
        0x9AA0A6, 0xE0665D, 0xE58A45, 0xD1A126, 0x57A773, 0x43A5AD, 0x6A9BE8, 0xA273D4, //
        0xFFFFFF, 0xF4C0BB, 0xF8D3B4, 0xF5E19A, 0xBFE3CB, 0xB5E1E5, 0xC5DAFA, 0xDCC8F0};
    // The ones Word's own marker has, as a Word file can hold no others.
    constexpr std::array<std::uint32_t, 5> kMarkers{0xFFFF00, 0x00FF00, 0x00FFFF, 0xFF00FF, 0xC0C0C0};
    constexpr std::array kLineSpaces{std::pair{1.0F, "1"}, std::pair{1.15F, "1.15"}, std::pair{1.5F, "1.5"}, std::pair{2.0F, "2"}};

    constexpr float kFontsWide = 280.0F;
    constexpr float kFontsHigh = 380.0F;

    std::string sizeText(float size) {
      return size <= 0.0F ? std::string{} : std::format("{}", std::round(size * 10.0F) / 10.0F);
    }
  } // namespace

  // A look for what is chosen, or for what is typed next; the keys go on to the text.
  void ViewerWindow::wordLook(const std::string& look) {
    if (m_wordEdit) {
      m_wordEdit->look(look);
      m_wordEdit->focus();
    }
  }

  void ViewerWindow::useWordTool(WordTool tool) {
    if (m_wordEdit) {
      if (const std::string look = lookOf(tool, m_wordEdit->looks()); !look.empty()) {
        m_wordEdit->look(look);
      }
      m_wordEdit->focus();
    }
  }

  void ViewerWindow::wordMenuAt(Node* button, std::vector<ContextMenuControlEntry> entries, std::function<void(std::int32_t)> picked) {
    float x = 0.0F;
    float y = 0.0F;
    if (button == nullptr) {
      button = wordAnchor(nullptr);
    }
    const bool above = m_officeBar == nullptr; // the bar stands at the foot of the pages
    Node::mapToScene(button, 0.0F, above ? 0.0F : button->height(), x, y);
    m_window.openContextMenu(std::move(entries), x, y, [alive = std::weak_ptr<bool>(m_alive), picked = std::move(picked)](std::int32_t id) {
      if (!alive.expired()) {
        picked(id);
      }
    }, above ? AppWindow::ContextMenuOrigin::PopupButton : AppWindow::ContextMenuOrigin::Button);
  }

  std::unique_ptr<Button> ViewerWindow::wordButton(WordTool tool, float radius) {
    const float s = m_window.uiScale();
    const WordToolInfo& info = infoOf(tool);
    Button** out = &m_wordBar.tools[static_cast<std::size_t>(tool)];
    return ui::button({.out = out, .glyph = std::string(info.glyph), .glyphSize = Tokens::sizeSymbol * s, .variant = ButtonVariant::Ghost,
                       .customPalette = office() ? std::optional(litPalette()) : std::nullopt,
                       .tooltip = i18n::tr(info.name), .radius = radius, .width = Tokens::sizeControlM * s, .height = Tokens::sizeControlM * s,
                       .onClick = [this, tool] { useWordTool(tool); }});
  }

  std::unique_ptr<Button> ViewerWindow::wordMore(Button** out, const char* tip, void (ViewerWindow::*run)(), float radius) {
    const float s = m_window.uiScale();
    return ui::button({.out = out, .glyph = std::string("chevron-down"), .glyphSize = Tokens::sizeSymbolInline * s, .variant = ButtonVariant::Ghost,
                       .tooltip = i18n::tr(tip), .radius = std::min(radius, Tokens::sizeControlS * s / 2.0F), .width = Tokens::sizeControlS * s * 0.75F,
                       .height = Tokens::sizeControlM * s, .onClick = [this, run] { (this->*run)(); }});
  }

  // A well as wide as it is, whatever the font: nothing beside it moves while the caret goes through the text.
  std::unique_ptr<Button> ViewerWindow::wordFontWell(float wide, float radius) {
    const float s = m_window.uiScale();
    const float side = Tokens::sizeControlM * s;
    const float pad = Tokens::spaceP12 * s;
    const float gap = Tokens::spaceP4 * s;
    // The name keeps all the room there is, so that the chevron stands at the end.
    const float name = wide * s - 2.0F * pad - gap - Tokens::sizeSymbolInline * s;
    auto button = ui::button({.out = &m_wordBar.font, .text = i18n::tr("viewer.word.several"), .glyph = std::string("chevron-down"),
                              .glyphSize = Tokens::sizeSymbolInline * s, .contentAlign = ButtonContentAlign::Start, .variant = ButtonVariant::Ghost,
                              .tooltip = i18n::tr("viewer.type.font"), .paddingH = pad, .gap = gap, .radius = radius, .width = wide * s, .height = side,
                              .onClick = [this] { wordFonts(); }, .configure = [name](Button& b) {
                                b.setGlyphTrailing(true);
                                b.label()->setMinWidth(name);
                                b.label()->setMaxWidth(name);
                              }});
    auto back = ui::box({.fill = colorSpecFromRole(ColorRole::Fill1), .radius = radius, .width = wide * s, .height = side});
    back->setParticipatesInLayout(false);
    back->setZIndex(-1);
    button->addChild(std::move(back));
    return button;
  }

  std::unique_ptr<Input> ViewerWindow::wordSizeField() {
    const float s = m_window.uiScale();
    auto size = ui::input({.fontSize = Style::fontSizeBody * s, .controlHeight = Tokens::sizeControlM * s, .horizontalPadding = 0.0F, .frameVisible = false,
                           .minLayoutWidth = 0.0F, .textAlign = TextAlign::End, .width = Tokens::spaceP32 * s,
                           .onSubmit = [this](const std::string& text) { takeWordSize(text); },
                           .onFocusLoss = [this] { syncWordBar(); }});
    size->inputArea()->setTabFocusKey("word-size");
    m_wordBar.size = size.get();
    return size;
  }

  // A sign with a line in the color it gives.
  std::unique_ptr<Button> ViewerWindow::wordInk(bool marker, float radius) {
    const float s = m_window.uiScale();
    const float side = Tokens::sizeControlM * s;
    Button** out = marker ? &m_wordBar.marker : &m_wordBar.color;
    auto button = ui::button({.out = out, .text = marker ? std::nullopt : std::optional(std::string("A")),
                              .glyph = marker ? std::optional(std::string("highlight")) : std::nullopt, .fontSize = Style::fontSizeBody * s,
                              .glyphSize = Tokens::sizeSymbol * s, .variant = ButtonVariant::Ghost,
                              .tooltip = i18n::tr(marker ? "viewer.word.marker" : "viewer.word.ink"), .padding = 0.0F, .radius = radius, .width = side,
                              .height = side, .onClick = [this, marker] { marker ? wordMarkers() : wordColors(); }});
    if (!marker) {
      button->label()->setFontWeight(FontWeight::SemiBold);
    }
    const float wide = 14.0F * s;
    auto ink = ui::box({.out = marker ? nullptr : &m_wordBar.ink, .radius = 1.5F * s, .width = wide, .height = 3.0F * s});
    if (!marker) {
      ink->setParticipatesInLayout(false);
      ink->setPosition((side - wide) / 2.0F, side - 8.0F * s);
      button->addChild(std::move(ink));
    }
    return button;
  }

  // `fit`: 0 with all of it, 4 in the least room, where the rest is in the menus beside what stays.
  std::unique_ptr<Flex> ViewerWindow::buildWordBar(int fit) {
    const float s = m_window.uiScale();
    const float round = Tokens::sizeControlM * s / 2.0F;
    auto bar = barCapsule(s);
    m_wordBar = {}; // what a wider form had is gone
    m_wordBar.few = fit >= 2;
    bar->addChild(wordFontWell(fit == 0 ? 152.0F : fit < 3 ? 120.0F : fit < 4 ? 96.0F : 80.0F, round));
    bar->addChild(wordSizeField());
    bar->addChild(wordMore(&m_wordBar.sizes, "viewer.type.size", &ViewerWindow::wordSizes, round));
    bar->addChild(barDivider(s));
    bar->addChild(wordButton(WordTool::Bold, round));
    if (!m_wordBar.few) {
      bar->addChild(wordButton(WordTool::Italic, round));
      bar->addChild(wordButton(WordTool::Under, round));
    }
    bar->addChild(wordMore(&m_wordBar.letters, "viewer.word.letters", &ViewerWindow::wordLetters, round));
    bar->addChild(wordInk(false, round));
    bar->addChild(barDivider(s));
    bar->addChild(ui::button({.out = &m_wordBar.paragraph, .glyph = std::string("align-left"), .glyphSize = Tokens::sizeSymbol * s,
                              .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("viewer.word.paragraph"), .radius = round,
                              .width = Tokens::sizeControlM * s, .height = Tokens::sizeControlM * s, .onClick = [this] { wordParagraph(); }}));
    showWordLooks();
    return bar;
  }

  // What the bar says of the place where the caret is now.
  void ViewerWindow::syncWordBar() {
    if (m_wordBar.font == nullptr) {
      return;
    }
    showWordLooks();
    m_window.invalidate();
  }

  void ViewerWindow::showWordLooks() {
    const WordBar& bar = m_wordBar;
    const WordEdit::Looks looks = m_wordEdit ? m_wordEdit->looks() : WordEdit::Looks{};
    const bool several = looks.font.empty() && m_wordEdit && m_wordEdit->known();
    bar.font->setText(several ? i18n::tr("viewer.word.several") : looks.font);
    if (bar.size->inputArea() == nullptr || !bar.size->inputArea()->focused()) {
      bar.size->setValue(sizeText(looks.size));
    }
    for (std::size_t i = 0; i < kWordToolCount; ++i) {
      if (bar.tools[i] != nullptr) {
        bar.tools[i]->setSelected(isOn(static_cast<WordTool>(i), looks));
      }
    }
    for (const auto& [id, card] : bar.styles) {
      card->setSelected(id == looks.style);
    }
    showStyleHere();
    if (bar.painter != nullptr) {
      bar.painter->setSelected(!m_painter.empty());
    }
    // White letters stand on something dark that the bar doesn't have.
    bar.ink->setFill(looks.color ? fixedColorSpec(rgbHex(*looks.color)) : colorSpecFromRole(ColorRole::Label1));
    if (bar.paragraph != nullptr) {
      const auto way = static_cast<std::size_t>(WordTool::Left) + static_cast<std::size_t>(std::clamp(looks.align, 0, 3));
      bar.paragraph->setGlyph(infoOf(static_cast<WordTool>(way)).glyph);
    }
  }

  void ViewerWindow::takeWordSize(const std::string& text) {
    std::string number = text;
    std::ranges::replace(number, ',', '.');
    char* end = nullptr;
    const float size = std::strtof(number.c_str(), &end);
    if (end != number.c_str() && size >= kLeastWordSize && size <= kMostWordSize) {
      wordLook(std::format("z{}", std::round(size * 2.0F) / 2.0F)); // a Word file counts in halves
    } else if (m_wordEdit) {
      m_wordEdit->focus();
    }
    syncWordBar();
  }

  void ViewerWindow::wordFonts() {
    const std::string now = m_wordEdit ? m_wordEdit->looks().font : std::string{};
    m_window.openPopover(m_wordBar.font, kFontsWide, kFontsHigh, [this, now](float s) {
      std::vector<SearchPickerOption> options;
      const auto& all = typeFamilies();
      if (!now.empty() && !std::ranges::contains(all, now)) {
        options.push_back({.value = now, .label = now, .description = i18n::tr("viewer.word.font-missing")});
      }
      for (const std::string& family : all) {
        options.push_back({.value = family, .label = family, .face = family});
      }
      auto picker = std::make_unique<SearchPicker>();
      picker->setFill(colorSpecFromRole(ColorRole::Popover)); // the page lies under it
      picker->setRadius(Style::scaledMenuRadius(s));
      picker->clearBorder();
      picker->setPlaceholder(i18n::tr("viewer.word.find-font"));
      picker->setSelectedValue(now);
      picker->setOptions(std::move(options));
      picker->setSize(kFontsWide * s, kFontsHigh * s);
      picker->filterInputArea()->setTabFocusKey(AppPopover::kFocusKey);
      picker->setOnCancel([this] { m_window.closePopover(); });
      picker->setOnActivated([this](const SearchPickerOption& option) {
        // The list goes with the popover: its entry is a copy from here on.
        DeferredCall::callLaterIfAlive(m_alive, [this, family = option.value] {
          m_window.closePopover();
          wordLook("f" + family);
        });
      });
      return picker;
    }, m_officeBar == nullptr ? AppPopover::Side::Above : AppPopover::Side::Below);
  }

  void ViewerWindow::wordSizes() {
    std::vector<ContextMenuControlEntry> entries;
    const float now = m_wordEdit ? m_wordEdit->looks().size : 0.0F;
    for (const int size : kWordSizes) {
      entries.push_back({.id = size, .label = std::to_string(size), .radio = true, .toggleState = std::abs(now - static_cast<float>(size)) < 0.05F ? 1 : 0});
    }
    wordMenuAt(m_wordBar.sizes, std::move(entries), [this](std::int32_t id) { wordLook(std::format("z{}", id)); });
  }

  namespace {
    ContextMenuControlEntry entryOf(WordTool tool, const WordEdit::Looks& now, bool signs) {
      const WordToolInfo& info = infoOf(tool);
      const bool on = isOn(tool, now);
      ContextMenuControlEntry entry{.id = static_cast<std::int32_t>(tool) + 1, .label = i18n::tr(info.name),
                                    .shortcut = info.key.sym != 0 ? keyChordDisplayLabel(info.key) : std::string{}};
      if (signs) {
        entry.checkmark = on;
        entry.toggleState = on ? 1 : -1;
        entry.glyph = info.glyph;
      } else if (tool != WordTool::Plain) {
        entry.checkmark = true;
        entry.toggleState = on ? 1 : 0;
      }
      return entry;
    }

    constexpr std::int32_t kLines = 100;

    std::vector<ContextMenuControlEntry> lineEntries() {
      std::vector<ContextMenuControlEntry> entries;
      for (std::size_t i = 0; i < kLineSpaces.size(); ++i) {
        entries.push_back({.id = kLines + static_cast<std::int32_t>(i), .label = kLineSpaces[i].second});
      }
      return entries;
    }
  } // namespace

  void ViewerWindow::pickWordEntry(std::int32_t id) {
    if (id >= kLines && static_cast<std::size_t>(id - kLines) < kLineSpaces.size()) {
      wordLook(std::format("l{}", kLineSpaces[static_cast<std::size_t>(id - kLines)].first));
    } else if (id > 0 && static_cast<std::size_t>(id) <= kWordToolCount) {
      useWordTool(static_cast<WordTool>(id - 1));
    }
  }

  void ViewerWindow::wordLetters() {
    const WordEdit::Looks looks = m_wordEdit ? m_wordEdit->looks() : WordEdit::Looks{};
    std::vector<ContextMenuControlEntry> entries;
    for (const WordTool tool : {WordTool::Italic, WordTool::Under, WordTool::Struck, WordTool::Above, WordTool::Below}) {
      if (m_wordBar.few || (tool != WordTool::Italic && tool != WordTool::Under)) {
        entries.push_back(entryOf(tool, looks, false));
      }
    }
    entries.push_back({.separator = true});
    entries.push_back(entryOf(WordTool::Plain, looks, false));
    wordMenuAt(m_wordBar.letters, std::move(entries), [this](std::int32_t id) { pickWordEntry(id); });
  }

  void ViewerWindow::wordColors() { wordInks(m_wordBar.color, true, m_wordBar.marker == nullptr); }

  void ViewerWindow::wordMarkers() { wordInks(m_wordBar.marker, false, true); }

  void ViewerWindow::wordInks(Node* button, bool inks, bool markers) {
    const auto take = [this](std::string look) {
      // The panel goes with what was pressed in it.
      DeferredCall::callLaterIfAlive(m_alive, [this, look = std::move(look)] {
        m_window.closePopover();
        wordLook(look);
      });
    };
    std::vector<ColorChoice> choices;
    const std::optional<std::uint32_t> now = m_wordEdit ? m_wordEdit->looks().color : std::nullopt;
    if (inks) {
      choices.push_back({.title = i18n::tr("viewer.word.ink"), .none = i18n::tr("viewer.word.automatic"), .colors = kInks, .now = now,
                         .pick = [take](std::optional<std::uint32_t> rgb) { take(rgb ? std::format("c{:06x}", *rgb) : "c-"); },
                         .more = [this, now, take] {
                           DeferredCall::callLaterIfAlive(m_alive, [this, now, take] {
                             m_anyColor = true;
                             const PanelSize size = anyColorSize();
                             m_window.resizePopover(m_wordBar.color, size.width, size.height, AppPopover::Content::Replaced);
                           });
                         }});
    }
    if (markers) {
      choices.push_back({.title = i18n::tr("viewer.word.marker"), .none = i18n::tr("viewer.word.no-marker"), .colors = kMarkers,
                         .known = false, // the engine doesn't say yet
                         .pick = [take](std::optional<std::uint32_t> rgb) { take(rgb ? std::format("h{:06x}", *rgb) : "h-"); }});
    }
    m_anyColor = false;
    const PanelSize size = colorPanelSize(choices);
    m_window.openPopover(button, size.width, size.height, [this, now, take, choices = std::move(choices)](float s) {
      return m_anyColor ? anyColor(now.value_or(kInks[9]), s, [take](std::uint32_t rgb) { take(std::format("c{:06x}", rgb)); }) : colorPanel(choices, s);
    }, m_officeBar == nullptr ? AppPopover::Side::Above : AppPopover::Side::Below);
  }

  void ViewerWindow::wordParagraph() {
    const WordEdit::Looks looks = m_wordEdit ? m_wordEdit->looks() : WordEdit::Looks{};
    std::vector<ContextMenuControlEntry> entries;
    for (const WordTool tool : {WordTool::Left, WordTool::Center, WordTool::Right, WordTool::Justified}) {
      entries.push_back(entryOf(tool, looks, true));
    }
    entries.push_back({.separator = true});
    for (const WordTool tool : {WordTool::In, WordTool::Out}) {
      entries.push_back(entryOf(tool, looks, true));
    }
    ContextMenuControlEntry space{.label = i18n::tr("viewer.word.line-space"), .hasSubmenu = true, .glyph = "line-height"};
    space.children = lineEntries();
    entries.push_back(std::move(space));
    wordMenuAt(m_wordBar.paragraph, std::move(entries), [this](std::int32_t id) { pickWordEntry(id); });
  }

  void ViewerWindow::wordLines() {
    wordMenuAt(m_wordBar.lines != nullptr ? m_wordBar.lines : m_wordBar.paragraph, lineEntries(), [this](std::int32_t id) { pickWordEntry(id); });
  }

  // The menu of a place in the text.
  void ViewerWindow::wordTextMenu(std::size_t page, const annot::Point& at, float x, float y) {
    enum : std::int32_t { kCut = 1, kCopy, kPaste, kAll, kPrint };
    if (!m_wordEdit->covers(page, at)) { // a press beside what is chosen chooses this place
      m_wordEdit->press(page, at, true, 0, false, false);
      m_wordEdit->press(page, at, false, 0, false, false);
    }
    const bool some = m_wordEdit->covers(page, at);
    std::optional<PageLink> link;
    std::vector<ContextMenuControlEntry> entries;
    if (const PageLink* found = linkAt(page, at.x, at.y)) {
      link = *found;
      addLinkEntries(entries, *link);
      entries.push_back({.separator = true});
    }
    const auto add = [&](std::int32_t id, std::string label, std::uint32_t key, const char* glyph, bool can = true) {
      entries.push_back({.id = id, .label = std::move(label), .shortcut = keyChordDisplayLabel(KeyChord{key, KeyMod::Ctrl}), .enabled = can, .glyph = glyph});
    };
    add(kCut, i18n::tr("desk.edit.cut"), XKB_KEY_x, "scissors", some && m_wordEdit->writable());
    add(kCopy, i18n::tr("desk.edit.copy"), XKB_KEY_c, "copy", some);
    add(kPaste, i18n::tr("desk.edit.paste"), XKB_KEY_v, "clipboard", m_wordEdit->writable());
    entries.push_back({.separator = true});
    add(kAll, i18n::tr("desk.edit.select-all"), XKB_KEY_a, "select-all");
    m_window.openContextMenu(std::move(entries), x, y, [this, alive = std::weak_ptr<bool>(m_alive), link, page, generation = m_generation](std::int32_t id) {
      if (alive.expired() || generation != m_generation || !m_wordEdit || (link && pickLinkEntry(id, page, *link))) {
        return;
      }
      switch (id) {
      case kCut: m_wordEdit->copy(true); break;
      case kCopy: m_wordEdit->copy(); break;
      case kPaste: m_wordEdit->paste(); break;
      case kAll: m_wordEdit->selectAll(); break;
      default: break;
      }
      m_wordEdit->focus();
    });
  }

} // namespace viewer
