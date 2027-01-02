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
    constexpr std::array kSizes{8, 9, 10, 11, 12, 14, 16, 18, 20, 24, 28, 36, 48, 72};
    constexpr float kLeast = 1.0F; // as Word takes them
    constexpr float kMost = 1638.0F;
    constexpr std::array kAligns{std::pair{"align-left", "viewer.word.left"}, std::pair{"align-center", "viewer.word.center"},
                                 std::pair{"align-right", "viewer.word.right"}, std::pair{"align-justified", "viewer.word.both"}};
    // Each can be read on white paper.
    constexpr std::array<std::uint32_t, 10> kInks{0x000000, 0x5F6368, 0xB3261E, 0xB4540A, 0x8A6100, 0x1E6B3A, 0x0B6E75, 0x1F5FBF, 0x1A3A8F, 0x6B2FA0};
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

  void ViewerWindow::wordMenuAt(Node* button, std::vector<ContextMenuControlEntry> entries, std::function<void(std::int32_t)> picked) {
    float x = 0.0F;
    float y = 0.0F;
    Node::mapToScene(button, 0.0F, 0.0F, x, y);
    m_window.openContextMenu(std::move(entries), x, y, [alive = std::weak_ptr<bool>(m_alive), picked = std::move(picked)](std::int32_t id) {
      if (!alive.expired()) {
        picked(id);
      }
    }, AppWindow::ContextMenuOrigin::PopupButton);
  }

  // `fit`: 0 with all of it, 4 in the least room, where the rest is in the menus beside what stays.
  std::unique_ptr<Flex> ViewerWindow::buildWordBar(int fit) {
    const float s = m_window.uiScale();
    const float side = Tokens::sizeControlM * s;
    const float small = Tokens::sizeControlS * s;
    auto bar = barCapsule(s);
    WordBar& now = m_wordBar;
    now = {}; // what a wider form had is gone
    now.few = fit >= 2;
    // Wells as wide as they are, whatever the font: nothing beside them moves while the caret goes through the text.
    const auto well = [&](Button** out, const char* tip, float wide, std::function<void()> run) {
      // The name keeps all the room there is, so that the chevron stands at the end.
      const float pad = Tokens::spaceP12 * s;
      const float gap = Tokens::spaceP4 * s;
      const float name = wide * s - 2.0F * pad - gap - Tokens::sizeSymbolInline * s;
      auto button = ui::button({.out = out, .text = i18n::tr("viewer.word.several"), .glyph = std::string("chevron-down"), .glyphSize = Tokens::sizeSymbolInline * s,
                                .contentAlign = ButtonContentAlign::Start, .variant = ButtonVariant::Ghost, .tooltip = i18n::tr(tip), .paddingH = pad,
                                .gap = gap, .radius = side / 2.0F, .width = wide * s, .height = side, .onClick = std::move(run),
                                .configure = [name](Button& b) {
                                  b.setGlyphTrailing(true);
                                  b.label()->setMinWidth(name);
                                  b.label()->setMaxWidth(name);
                                }});
      auto back = ui::box({.fill = colorSpecFromRole(ColorRole::Fill1), .radius = side / 2.0F, .width = wide * s, .height = side});
      back->setParticipatesInLayout(false);
      back->setZIndex(-1);
      button->addChild(std::move(back));
      bar->addChild(std::move(button));
    };
    const auto tool = [&](Button** out, const char* glyph, const char* tip, std::function<void()> run) {
      bar->addChild(ui::button({.out = out, .glyph = std::string(glyph), .glyphSize = Tokens::sizeSymbol * s, .variant = ButtonVariant::Ghost,
                                .tooltip = i18n::tr(tip), .radius = side / 2.0F, .width = side, .height = side, .onClick = std::move(run)}));
    };
    const auto more = [&](Button** out, const char* tip, std::function<void()> run) {
      bar->addChild(ui::button({.out = out, .glyph = std::string("chevron-down"), .glyphSize = Tokens::sizeSymbolInline * s,
                                .variant = ButtonVariant::Ghost, .tooltip = i18n::tr(tip), .radius = small / 2.0F, .width = small * 0.75F,
                                .height = side, .onClick = std::move(run)}));
    };
    well(&now.font, "viewer.type.font", fit == 0 ? 152.0F : fit < 3 ? 120.0F : fit < 4 ? 96.0F : 80.0F, [this] { wordFonts(); });

    auto size = ui::input({.fontSize = Style::fontSizeBody * s, .controlHeight = side, .horizontalPadding = 0.0F, .frameVisible = false,
                           .minLayoutWidth = 0.0F, .textAlign = TextAlign::End, .width = Tokens::spaceP32 * s,
                           .onSubmit = [this](const std::string& text) { takeWordSize(text); },
                           .onFocusLoss = [this] { syncWordBar(); }});
    size->inputArea()->setTabFocusKey("word-size");
    now.size = size.get();
    bar->addChild(std::move(size));
    more(&now.sizes, "viewer.type.size", [this] { wordSizes(); });
    bar->addChild(barDivider(s));

    const auto turn = [this](char what, bool WordEdit::Looks::* on) {
      return [this, what, on] { wordLook(std::format("{}{}", what, m_wordEdit && m_wordEdit->looks().*on ? 0 : 1)); };
    };
    tool(&now.bold, "bold", "viewer.type.bold", turn('b', &WordEdit::Looks::bold));
    if (!now.few) {
      tool(&now.italic, "italic", "viewer.edit.italic", turn('i', &WordEdit::Looks::italic));
      tool(&now.under, "underline", "viewer.edit.underline", turn('u', &WordEdit::Looks::under));
    }
    more(&now.letters, "viewer.word.letters", [this] { wordLetters(); });
    bar->addChild(ui::button({.out = &now.color, .text = std::string("A"), .fontSize = Style::fontSizeBody * s, .variant = ButtonVariant::Ghost,
                              .tooltip = i18n::tr("viewer.type.color"), .padding = 0.0F, .radius = side / 2.0F, .width = side, .height = side,
                              .onClick = [this] { wordColors(); }}));
    now.color->label()->setFontWeight(FontWeight::SemiBold);
    const float wide = 14.0F * s;
    auto ink = ui::box({.out = &now.ink, .radius = 1.5F * s, .width = wide, .height = 3.0F * s});
    ink->setParticipatesInLayout(false);
    ink->setPosition((side - wide) / 2.0F, side - 8.0F * s);
    now.color->addChild(std::move(ink));
    bar->addChild(barDivider(s));
    tool(&now.align, "align-left", "viewer.word.paragraph", [this] { wordParagraph(); });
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
    bar.font->setText(looks.font.empty() ? i18n::tr("viewer.word.several") : looks.font);
    if (bar.size->inputArea() == nullptr || !bar.size->inputArea()->focused()) {
      bar.size->setValue(sizeText(looks.size));
    }
    bar.bold->setSelected(looks.bold);
    if (bar.italic != nullptr) {
      bar.italic->setSelected(looks.italic);
      bar.under->setSelected(looks.under);
    }
    // White letters stand on something dark that the bar doesn't have.
    bar.ink->setFill(looks.color ? fixedColorSpec(rgbHex(*looks.color)) : colorSpecFromRole(ColorRole::Label1));
    bar.align->setGlyph(kAligns[static_cast<std::size_t>(std::clamp(looks.align, 0, 3))].first);
  }

  void ViewerWindow::takeWordSize(const std::string& text) {
    std::string number = text;
    std::ranges::replace(number, ',', '.');
    char* end = nullptr;
    const float size = std::strtof(number.c_str(), &end);
    if (end != number.c_str() && size >= kLeast && size <= kMost) {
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
      picker->setFill(clearColorSpec());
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
    }, AppPopover::Side::Above);
  }

  void ViewerWindow::wordSizes() {
    std::vector<ContextMenuControlEntry> entries;
    const float now = m_wordEdit ? m_wordEdit->looks().size : 0.0F;
    for (const int size : kSizes) {
      entries.push_back({.id = size, .label = std::to_string(size), .radio = true, .toggleState = std::abs(now - static_cast<float>(size)) < 0.05F ? 1 : 0});
    }
    wordMenuAt(m_wordBar.sizes, std::move(entries), [this](std::int32_t id) { wordLook(std::format("z{}", id)); });
  }

  void ViewerWindow::wordLetters() {
    enum : std::int32_t { kItalic = 1, kUnder, kStruck, kAbove, kBelow, kPlain };
    const WordEdit::Looks looks = m_wordEdit ? m_wordEdit->looks() : WordEdit::Looks{};
    std::vector<ContextMenuControlEntry> entries;
    const auto add = [&](std::int32_t id, const char* name, bool on, KeyChord key = {}) {
      entries.push_back({.id = id, .label = i18n::tr(name), .shortcut = key.sym != 0 ? keyChordDisplayLabel(key) : std::string{},
                         .checkmark = true, .toggleState = on ? 1 : 0});
    };
    if (m_wordBar.few) {
      add(kItalic, "viewer.edit.italic", looks.italic, {XKB_KEY_i, KeyMod::Ctrl});
      add(kUnder, "viewer.edit.underline", looks.under, {XKB_KEY_u, KeyMod::Ctrl});
    }
    add(kStruck, "viewer.word.struck", looks.struck);
    add(kAbove, "viewer.word.above", looks.raised == 1, {XKB_KEY_plus, KeyMod::Ctrl | KeyMod::Shift});
    add(kBelow, "viewer.word.below", looks.raised == 2, {XKB_KEY_equal, KeyMod::Ctrl});
    entries.push_back({.separator = true});
    entries.push_back({.id = kPlain, .label = i18n::tr("viewer.word.plain"), .shortcut = keyChordDisplayLabel(KeyChord{XKB_KEY_space, KeyMod::Ctrl})});
    wordMenuAt(m_wordBar.letters, std::move(entries), [this, looks](std::int32_t id) {
      switch (id) {
      case kItalic: wordLook(looks.italic ? "i0" : "i1"); break;
      case kUnder: wordLook(looks.under ? "u0" : "u1"); break;
      case kStruck: wordLook(looks.struck ? "s0" : "s1"); break;
      case kAbove: wordLook(looks.raised == 1 ? "r0" : "r1"); break;
      case kBelow: wordLook(looks.raised == 2 ? "r0" : "r2"); break;
      case kPlain: wordLook("x"); break;
      default: break;
      }
    });
  }

  void ViewerWindow::wordColors() {
    enum : std::int32_t { kAuto = 1, kNoMarker, kInk = 100, kMarker = 200 };
    const std::optional<std::uint32_t> now = m_wordEdit ? m_wordEdit->looks().color : std::nullopt;
    std::vector<ContextMenuControlEntry> entries;
    entries.push_back({.label = i18n::tr("viewer.word.ink"), .header = true});
    entries.push_back({.id = kAuto, .label = i18n::tr("viewer.word.automatic"), .radio = true, .toggleState = now ? 0 : 1});
    const auto dots = [&](std::int32_t first, std::span<const std::uint32_t> colors, std::int32_t from) {
      ContextMenuControlEntry row;
      for (std::size_t i = 0; i < colors.size(); ++i) {
        row.dots.push_back({.id = first + from + static_cast<std::int32_t>(i), .color = fixedColorSpec(rgbHex(colors[i])),
                            .selected = first == kInk && now == colors[i]});
      }
      entries.push_back(std::move(row));
    };
    dots(kInk, std::span(kInks).first(5), 0);
    dots(kInk, std::span(kInks).subspan(5), 5);
    entries.push_back({.separator = true});
    entries.push_back({.label = i18n::tr("viewer.word.marker"), .header = true});
    dots(kMarker, kMarkers, 0);
    entries.push_back({.id = kNoMarker, .label = i18n::tr("viewer.word.no-marker")});
    wordMenuAt(m_wordBar.color, std::move(entries), [this](std::int32_t id) {
      if (id == kAuto || id == kNoMarker) {
        wordLook(id == kAuto ? "c-" : "h-");
      } else if (id >= kMarker && static_cast<std::size_t>(id - kMarker) < kMarkers.size()) {
        wordLook(std::format("h{:06x}", kMarkers[static_cast<std::size_t>(id - kMarker)]));
      } else if (id >= kInk && static_cast<std::size_t>(id - kInk) < kInks.size()) {
        wordLook(std::format("c{:06x}", kInks[static_cast<std::size_t>(id - kInk)]));
      }
    });
  }

  void ViewerWindow::wordParagraph() {
    enum : std::int32_t { kAlign = 10, kIn = 20, kOut, kLines = 30 };
    constexpr std::array kKeys{XKB_KEY_l, XKB_KEY_e, XKB_KEY_r, XKB_KEY_j};
    const int align = m_wordEdit ? m_wordEdit->looks().align : 0;
    std::vector<ContextMenuControlEntry> entries;
    for (std::size_t i = 0; i < kAligns.size(); ++i) {
      entries.push_back({.id = kAlign + static_cast<std::int32_t>(i), .label = i18n::tr(kAligns[i].second),
                         .shortcut = keyChordDisplayLabel(KeyChord{kKeys[i], KeyMod::Ctrl}), .checkmark = static_cast<int>(i) == align,
                         .toggleState = static_cast<int>(i) == align ? 1 : -1, .glyph = kAligns[i].first});
    }
    entries.push_back({.separator = true});
    entries.push_back({.id = kIn, .label = i18n::tr("viewer.word.further-in"), .shortcut = keyChordDisplayLabel(KeyChord{XKB_KEY_m, KeyMod::Ctrl}),
                       .glyph = "indent-increase"});
    entries.push_back({.id = kOut, .label = i18n::tr("viewer.word.further-out"),
                       .shortcut = keyChordDisplayLabel(KeyChord{XKB_KEY_m, KeyMod::Ctrl | KeyMod::Shift}), .glyph = "indent-decrease"});
    ContextMenuControlEntry space{.label = i18n::tr("viewer.word.line-space"), .hasSubmenu = true, .glyph = "line-height"};
    for (std::size_t i = 0; i < kLineSpaces.size(); ++i) {
      space.children.push_back({.id = kLines + static_cast<std::int32_t>(i), .label = kLineSpaces[i].second});
    }
    entries.push_back(std::move(space));
    wordMenuAt(m_wordBar.align, std::move(entries), [this](std::int32_t id) {
      if (id >= kLines && static_cast<std::size_t>(id - kLines) < kLineSpaces.size()) {
        wordLook(std::format("l{}", kLineSpaces[static_cast<std::size_t>(id - kLines)].first));
      } else if (id == kIn || id == kOut) {
        wordLook(id == kIn ? "n1" : "n-1");
      } else if (id >= kAlign && static_cast<std::size_t>(id - kAlign) < kAligns.size()) {
        wordLook(std::format("a{}", id - kAlign));
      }
    });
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
