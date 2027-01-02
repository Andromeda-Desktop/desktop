#include "viewer_window.h"

#include "app/app_window.h"
#include "bar_parts.h"
#include "calendar/bikram_sambat.h"
#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <format>
#include <utility>

// What the toolbar of a Word file has beside the looks of letters: its styles, words by other words, letters in another
// case, a look taken from one place to another, signs and dates.
namespace viewer {

  namespace {
    constexpr float kCardWide = 76.0F;
    constexpr float kCardHigh = 68.0F; // the two rows of the toolbar
    constexpr float kPaperHigh = 46.0F;
    constexpr float kReplaceWide = 340.0F;
    constexpr float kSignSide = 32.0F;
    constexpr std::size_t kSignsAcross = 10;

    // The ones people look for, and what belongs to writing here.
    constexpr std::array kSigns{
        "–", "—", "…", "“", "”", "‘", "’", "«", "»", "•", //
        "।", "॥", "ॐ", "ऽ", "रू", "₹", "$", "€", "£", "¥", //
        "±", "×", "÷", "=", "≠", "≈", "≤", "≥", "∞", "√", //
        "½", "¼", "¾", "²", "³", "°", "‰", "µ", "π", "Ω", //
        "←", "→", "↑", "↓", "↔", "✓", "✗", "★", "☐", "☑", //
        "©", "®", "™", "§", "¶", "†", "№", "α", "β", "Δ"};

    std::vector<std::string> datesNow() {
      const std::chrono::zoned_time now{std::chrono::current_zone(), std::chrono::system_clock::now()};
      const auto local = now.get_local_time();
      const auto day = std::chrono::floor<std::chrono::days>(local);
      const std::chrono::year_month_day date{day};
      std::vector<std::string> out;
      if (const auto nepali = bikram_sambat::fromGregorian(std::chrono::sys_days{day.time_since_epoch()})) {
        out.push_back(std::format("{} {} {}", bikram_sambat::nepaliNumber(nepali->year), bikram_sambat::nepaliMonthName(nepali->month),
                                  bikram_sambat::nepaliNumber(nepali->day)));
        out.push_back(std::format("{} {}, {}", bikram_sambat::monthName(nepali->month), nepali->day, nepali->year));
      }
      out.push_back(std::format("{:%B} {}, {}", date, static_cast<unsigned>(date.day()), static_cast<int>(date.year())));
      out.push_back(std::format("{} {:%B} {}", static_cast<unsigned>(date.day()), date, static_cast<int>(date.year())));
      out.push_back(std::format("{:%Y-%m-%d}", date));
      out.push_back(std::format("{:%H:%M}", std::chrono::floor<std::chrono::minutes>(local)));
      return out;
    }
  } // namespace

  float ViewerWindow::styleCardStep() const { return (kCardWide + Tokens::spaceP4) * m_window.uiScale(); }

  // As many as the toolbar has room for; the width is taken before the file says which it has, so that nothing after it
  // moves. Each shows letters in its own look on white paper.
  std::unique_ptr<Flex> ViewerWindow::buildStyles(std::size_t cards) {
    const float s = m_window.uiScale();
    const float gap = Tokens::spaceP4 * s;
    const float round = Style::scaledRadius(Tokens::radiusR8, s);
    auto row = ui::row({.align = FlexAlign::Center, .gap = gap});
    auto strip = ui::row({.align = FlexAlign::Center, .gap = gap, .width = static_cast<float>(cards) * (kCardWide * s + gap) - gap, .height = kCardHigh * s});
    const auto shown = shownStyles(cards);
    const bool here = cards == 1;
    for (const WordEdit::Style* style : shown) {
      Button* out = nullptr;
      auto card = ui::button({.out = &out, .variant = ButtonVariant::Ghost, .customPalette = litPalette(), .tooltip = style->name, .padding = 0.0F,
                              .radius = round, .width = kCardWide * s, .height = kCardHigh * s,
                              .onClick = [this, here, id = style->id] { here ? wordStyles() : wordLook("y" + id); }});
      const float inset = Tokens::spaceP4 * s;
      const float wide = kCardWide * s - 2.0F * inset;
      const float high = kPaperHigh * s - inset;
      auto inside = ui::column({.align = FlexAlign::Center, .width = kCardWide * s, .height = kCardHigh * s});
      inside->setPadding(inset, 0.0F, 0.0F, 0.0F);
      inside->setHitTestVisible(false); // the press is the card's
      auto paper = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .fill = fixedColorSpec(rgbHex(0xFFFFFF)),
                            .radius = Style::scaledRadius(Tokens::radiusR4, s), .border = colorSpecFromRole(ColorRole::Separator),
                            .borderWidth = std::max(1.0F, 0.5F * s), .clipChildren = true, .width = wide, .height = high});
      Label* sample = nullptr;
      paper->addChild(ui::label({.out = &sample, .text = "AaBbCc", .maxLines = 1}));
      dressCard(*sample, *style);
      inside->addChild(std::move(paper));
      auto name = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .width = wide, .height = (kCardHigh - kPaperHigh) * s});
      Label* called = nullptr;
      name->addChild(ui::label({.out = &called, .text = style->name, .fontSize = 11.0F * s, .color = colorSpecFromRole(ColorRole::Label2), .maxWidth = wide, .maxLines = 1,
                                .ellipsize = TextEllipsize::End}));
      inside->addChild(std::move(name));
      card->addChild(std::move(inside));
      Accessible& a = card->inputArea()->accessibleState();
      a.name = style->name;
      if (here) {
        m_wordBar.styleSample = sample;
        m_wordBar.styleName = called;
      } else {
        m_wordBar.styles.emplace_back(style->id, out);
      }
      strip->addChild(std::move(card));
    }
    row->addChild(std::move(strip));
    row->addChild(ui::button({.out = &m_wordBar.moreStyles, .glyph = std::string("chevron-down"), .glyphSize = Tokens::sizeSymbolInline * s,
                              .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("viewer.word.styles"), .padding = 0.0F, .radius = round,
                              .width = Tokens::spaceP20 * s, .height = kCardHigh * s, .onClick = [this] { wordStyles(); }}));
    return row;
  }

  void ViewerWindow::dressCard(Label& sample, const WordEdit::Style& style) const {
    // Larger styles are larger here too, within what the card holds.
    sample.setFontSize(std::clamp(10.0F + (style.size - 10.0F) * 0.4F, 9.0F, 17.0F) * m_window.uiScale());
    sample.setFontWeight(style.bold ? FontWeight::Bold : FontWeight::Normal);
    sample.setFontFamily(style.font);
    sample.setColor(fixedColorSpec(rgbHex(style.color.value_or(0x202124))));
  }

  void ViewerWindow::showStyleHere() {
    if (m_wordBar.styleSample == nullptr || !m_wordEdit) {
      return;
    }
    const auto& styles = m_wordEdit->styles();
    const auto style = std::ranges::find(styles, m_wordEdit->looks().style, &WordEdit::Style::id);
    if (style != styles.end() && style->name != m_wordBar.styleName->text()) {
      dressCard(*m_wordBar.styleSample, *style);
      m_wordBar.styleName->setText(style->name);
      m_window.invalidate();
    }
  }

  std::vector<const WordEdit::Style*> ViewerWindow::shownStyles(std::size_t most) const {
    std::vector<const WordEdit::Style*> out;
    if (m_wordEdit) {
      for (const WordEdit::Style& style : m_wordEdit->styles()) {
        if (out.size() < most) {
          out.push_back(&style);
        }
      }
    }
    return out;
  }

  // What a menu opens under: the button, or where the tool was picked when its section is not the one that shows.
  Node* ViewerWindow::wordAnchor(Button* own) const {
    for (Node* one : std::initializer_list<Node*>{own, m_wordBar.rest, m_searchOnTop ? static_cast<Node*>(m_searchInput) : nullptr, m_wordBar.paragraph}) {
      if (one != nullptr) {
        return one;
      }
    }
    return m_officeButton;
  }

  void ViewerWindow::wordStylesKnown() {
    if (office()) {
      DeferredCall::callLaterIfAlive(m_alive, [this] { m_window.rebuildBars(); });
    }
  }

  // All of them, by name.
  void ViewerWindow::wordStyles() {
    if (!m_wordEdit) {
      return;
    }
    std::vector<ContextMenuControlEntry> entries;
    std::vector<std::string> ids;
    for (const WordEdit::Style& style : m_wordEdit->styles()) {
      entries.push_back({.id = static_cast<std::int32_t>(ids.size()), .label = style.name, .radio = true,
                         .toggleState = m_wordEdit->looks().style == style.id ? 1 : 0});
      ids.push_back(style.id);
    }
    wordMenuAt(wordAnchor(m_wordBar.moreStyles), std::move(entries), [this, ids = std::move(ids)](std::int32_t id) {
      if (static_cast<std::size_t>(id) < ids.size()) {
        wordLook("y" + ids[static_cast<std::size_t>(id)]);
      }
    });
  }

  // Letters of another size: large ones, small ones.
  void ViewerWindow::wordCase() {
    std::vector<ContextMenuControlEntry> entries;
    for (const auto& [how, name] : {std::pair{3, "viewer.word.case-sentence"}, std::pair{1, "viewer.word.case-lower"}, std::pair{0, "viewer.word.case-upper"},
                                    std::pair{2, "viewer.word.case-words"}}) {
      entries.push_back({.id = how, .label = i18n::tr(name)});
    }
    wordMenuAt(wordAnchor(m_wordBar.letterCase != nullptr ? m_wordBar.letterCase : m_wordBar.letters), std::move(entries), [this](std::int32_t how) {
      if (m_wordEdit && how >= 0) {
        m_wordEdit->recase(static_cast<std::uint32_t>(how));
        m_wordEdit->focus();
      }
    });
  }

  // The look at the caret goes to what is chosen next.
  void ViewerWindow::pickUpLook() {
    if (!m_wordEdit || !std::exchange(m_painter, {}).empty()) {
      syncWordBar(); // a second press puts it down
      return;
    }
    const WordEdit::Looks& now = m_wordEdit->looks();
    m_painter = {std::format("b{:d}", now.bold), std::format("i{:d}", now.italic), std::format("u{:d}", now.under), std::format("s{:d}", now.struck),
                 std::format("r{}", now.raised), now.color ? std::format("c{:06x}", *now.color) : "c-"};
    if (now.size > 0.0F) {
      m_painter.push_back(std::format("z{}", now.size));
    }
    if (!now.font.empty()) {
      m_painter.push_back("f" + now.font);
    }
    syncWordBar();
  }

  void ViewerWindow::paintWords() {
    if (!m_wordEdit || m_painter.empty()) {
      return;
    }
    m_wordEdit->then([this] { // what is selected is known then
      if (m_painter.empty()) {
        return;
      }
      if (!m_wordEdit->selected()) {
        m_wordEdit->selectWord();
      }
      m_wordEdit->dress(std::exchange(m_painter, {}));
      syncWordBar();
    });
  }

  void ViewerWindow::wordSigns() {
    const float pad = Tokens::spaceP12;
    const auto rows = (kSigns.size() + kSignsAcross - 1) / kSignsAcross;
    m_window.openPopover(wordAnchor(m_wordBar.signs), 2.0F * pad + static_cast<float>(kSignsAcross) * kSignSide,
                         2.0F * pad + static_cast<float>(rows) * kSignSide, [this, pad](float s) {
      auto root = ui::column({.align = FlexAlign::Start, .fill = colorSpecFromRole(ColorRole::Popover), .radius = Style::scaledMenuRadius(s), .fillWidth = true,
                              .fillHeight = true});
      root->setPadding(pad * s);
      for (std::size_t at = 0; at < kSigns.size(); at += kSignsAcross) {
        auto row = ui::row({.align = FlexAlign::Center});
        for (std::size_t i = at; i < std::min(kSigns.size(), at + kSignsAcross); ++i) {
          row->addChild(ui::button({.text = std::string(kSigns[i]), .fontSize = 16.0F * s, .variant = ButtonVariant::Ghost, .padding = 0.0F,
                                    .radius = Style::scaledRadius(Tokens::radiusR8, s), .width = kSignSide * s, .height = kSignSide * s, .onClick = [this, sign = kSigns[i]] {
                                      if (m_wordEdit) { // it stays open: a sign rarely comes alone
                                        m_wordEdit->insert(sign);
                                      }
                                    }}));
        }
        root->addChild(std::move(row));
      }
      return root;
    }, AppPopover::Side::Below);
  }

  void ViewerWindow::wordDates() {
    std::vector<ContextMenuControlEntry> entries;
    const std::vector<std::string> dates = datesNow();
    for (std::size_t i = 0; i < dates.size(); ++i) {
      entries.push_back({.id = static_cast<std::int32_t>(i), .label = dates[i]});
    }
    wordMenuAt(wordAnchor(m_wordBar.dates), std::move(entries), [this, dates](std::int32_t id) {
      if (m_wordEdit && static_cast<std::size_t>(id) < dates.size()) {
        m_wordEdit->insert(dates[static_cast<std::size_t>(id)]);
        m_wordEdit->focus();
      }
    });
  }

  void ViewerWindow::showWordCount() {
    if (m_wordCount == nullptr || !m_wordEdit || !m_wordEdit->words()) {
      return;
    }
    const auto [words, letters] = *m_wordEdit->words();
    m_wordCount->setText(i18n::tr(words == 1 ? "viewer.office.word-one" : "viewer.office.words", "count", words));
    (void)letters;
    m_window.invalidate();
  }

  // Words by other words. It stays open while the places show one after the other on the page.
  void ViewerWindow::replaceWords() {
    Node* anchor = wordAnchor(m_wordBar.replace);
    if (!m_wordEdit || anchor == nullptr) {
      return;
    }
    const float high = 2.0F * Tokens::spaceP12 + 3.0F * Tokens::sizeControlM + 2.0F * Tokens::spaceP8;
    const auto state = std::make_shared<Replacing>(Replacing{.what = m_searchText, .how = m_replaceHow});
    m_window.openPopover(anchor, kReplaceWide, high, [this, state](float s) {
      auto root = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s, .fill = colorSpecFromRole(ColorRole::Popover),
                              .radius = Style::scaledMenuRadius(s), .fillWidth = true, .fillHeight = true});
      root->setPadding(Tokens::spaceP12 * s);
      const float side = Tokens::sizeControlM * s;
      const auto seek = [this, state](bool back) {
        if (!m_wordEdit) {
          return;
        }
        m_wordEdit->seek(state->what, state->how, back, [this, state, alive = std::weak_ptr<bool>(m_alive)](std::uint32_t all, std::uint32_t at) {
          if (!alive.expired()) {
            state->all = all;
            showPlaces(*state, all == 0 && !state->what.empty() ? i18n::tr("viewer.word.none-found") : all > 0 ? std::format("{} / {}", at, all) : std::string{});
          }
        });
      };
      const auto field = [&](const char* hint, std::string value, std::string Replacing::* into, std::function<void()> enter) {
        return ui::input({.value = std::move(value), .placeholder = i18n::tr(hint), .fontSize = Style::fontSizeBody * s, .controlHeight = side,
                          .minLayoutWidth = 0.0F, .flexGrow = 1.0F, .onChange = [state, into](const std::string& text) { (*state).*into = text; },
                          .onSubmit = [enter = std::move(enter)](const std::string&) { enter(); }, .submitOnFocusLoss = false});
      };
      const auto sign = [&](const char* glyph, const char* tip, bool on, std::function<void()> run) {
        return ui::button({.glyph = std::string(glyph), .glyphSize = Tokens::sizeSymbol * s, .selected = on, .variant = ButtonVariant::Ghost,
                           .customPalette = litPalette(), .tooltip = i18n::tr(tip), .radius = Style::scaledRadius(Tokens::radiusR8, s), .width = side, .height = side,
                           .onClick = std::move(run)});
      };
      auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s});
      auto what = field("viewer.word.find-what", state->what, &Replacing::what, [seek] { seek(false); });
      what->inputArea()->setTabFocusKey(AppPopover::kFocusKey);
      line->addChild(std::move(what));
      const auto flip = [this, state](bool WordEdit::Seek::* which) {
        state->how.*which = !(state->how.*which);
        m_replaceHow = state->how;
        DeferredCall::callLaterIfAlive(m_alive, [this] { m_window.refreshPopover(); });
      };
      line->addChild(sign("letter-case", "viewer.word.match-case", state->how.letterCase, [flip] { flip(&WordEdit::Seek::letterCase); }));
      line->addChild(sign("letter-w", "viewer.word.whole-words", state->how.whole, [flip] { flip(&WordEdit::Seek::whole); }));
      root->addChild(std::move(line));
      line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s});
      const auto one = [this, state, seek] {
        if (!m_wordEdit || state->what.empty()) {
          return;
        }
        if (state->all > 0) { // the place that shows is selected
          m_wordEdit->insert(state->with);
        }
        seek(false);
      };
      line->addChild(field("viewer.word.replace-with", state->with, &Replacing::with, one));
      root->addChild(std::move(line));
      line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s, .height = side});
      line->addChild(sign("chevron-up", "viewer.word.place-before", false, [seek] { seek(true); }));
      line->addChild(sign("chevron-down", "viewer.word.place-next", false, [seek] { seek(false); }));
      line->addChild(ui::label({.out = &state->places, .text = state->said, .fontSize = Style::fontSizeCaption * s, .color = colorSpecFromRole(ColorRole::Label2),
                                .maxLines = 1}));
      line->addChild(ui::node({.flexGrow = 1.0F}));
      const auto named = [&](const char* name, ButtonVariant variant, std::function<void()> run) {
        return ui::button({.text = i18n::tr(name), .variant = variant, .paddingV = 0.0F, .paddingH = Tokens::spaceP12 * s, .radius = side / 2.0F, .height = side,
                           .onClick = std::move(run)});
      };
      line->addChild(named("viewer.word.replace", ButtonVariant::Default, one));
      line->addChild(named("viewer.word.replace-all", ButtonVariant::Primary, [this, state] {
        if (!m_wordEdit || state->what.empty()) {
          return;
        }
        m_wordEdit->replaceAll(state->what, state->with, state->how, [this, state, alive = std::weak_ptr<bool>(m_alive)](std::uint32_t times) {
          if (!alive.expired()) {
            state->all = 0;
            showPlaces(*state, times == 0 ? i18n::tr("viewer.word.none-found") : i18n::tr(times == 1 ? "viewer.word.replaced-one" : "viewer.word.replaced", "count", times));
          }
        });
      }));
      root->addChild(std::move(line));
      return root;
    }, AppPopover::Side::Below, [state, this](bool open) {
      if (!open) {
        state->places = nullptr;
        if (m_wordEdit) {
          m_wordEdit->focus();
        }
      }
    });
  }

  void ViewerWindow::showPlaces(Replacing& state, std::string said) {
    state.said = std::move(said);
    if (state.places != nullptr) {
      state.places->setText(state.said);
      m_window.invalidatePopover();
    }
  }

} // namespace viewer
