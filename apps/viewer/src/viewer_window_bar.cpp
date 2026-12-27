#include "viewer_window.h"

#include "app/app_window.h"
#include "app/command_table.h"
#include "comparison.h"
#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/controls/segmented.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <span>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>

// The words in the caption and the bars that float over the lower edge of the pages.
namespace viewer {

  namespace {
    constexpr float kBarHeight = 44.0F;
    const float& barInset() { return Tokens::spaceP16; } // under the bars

    struct ToolLook {
      ViewerWindow::Tool tool;
      const char* glyph;
      const char* name;
    };
    using enum ViewerWindow::Tool;
    constexpr std::array kMarkTools{ToolLook{Highlight, "highlight", "viewer.tools.highlight"}, ToolLook{Underline, "underline", "viewer.tools.underline"},
                                    ToolLook{Strike, "strikethrough", "viewer.tools.strike"}, ToolLook{Note, "note", "viewer.tools.note"},
                                    ToolLook{Draw, "pencil", "viewer.tools.draw"}, ToolLook{Link, "link", "viewer.tools.link"}};
    constexpr std::array kShapeTools{ToolLook{Arrow, "arrow-up-right", "viewer.tools.arrow"}, ToolLook{Line, "line", "viewer.tools.line"},
                                     ToolLook{Square, "square", "viewer.tools.square"}, ToolLook{Circle, "circle", "viewer.tools.circle"}};
    constexpr std::array kSignTools{ToolLook{Type, "typography", "viewer.tools.type"}, ToolLook{Tick, "check", "viewer.tools.tick"},
                                    ToolLook{Sign, "signature", "viewer.tools.signature"}, ToolLook{Form, "forms", "viewer.tools.form"}};

    // The capsule with its shadow, laid out at its own size.
    std::unique_ptr<Node> floating(Renderer& renderer, std::unique_ptr<Flex> card, float s) {
      const float h = kBarHeight * s;
      card->layout(renderer);
      const float w = card->width();
      auto root = ui::node({.participatesInLayout = false});
      auto shadow = ui::box({.fill = colorSpecFromRole(ColorRole::Shadow, isResolvedLightTheme() ? Tokens::elevationE3.keyLight
                                                                                                 : Tokens::elevationE3.keyDark),
                             .radius = h / 2.0F});
      shadow->setShadow(Tokens::elevationE3.keyBlur * s, Tokens::elevationE3.keyY * s);
      shadow->setFrameSize(w, h);
      shadow->setPosition(0.0F, Tokens::elevationE3.keyY * s);
      root->addChild(std::move(shadow));
      root->addChild(std::move(card));
      root->setFrameSize(w, h);
      return root;
    }

    std::unique_ptr<Flex> capsule(float s) {
      const float h = kBarHeight * s;
      auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s, .fill = colorSpecFromRole(ColorRole::Popover),
                          .radius = h / 2.0F, .height = h});
      const float pad = (kBarHeight - Tokens::sizeControlM) / 2.0F * s; // the same around every control
      row->setPadding(0.0F, pad);
      return row;
    }

    std::unique_ptr<Node> divider(float s) {
      auto line = ui::box({.fill = colorSpecFromRole(ColorRole::Separator), .width = std::max(1.0F, 0.5F * s),
                           .height = Tokens::spaceP16 * s});
      return ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP4 * s}, std::move(line));
    }
  } // namespace

  std::span<const ViewerWindow::Word> captionWords() {
    using enum ViewerWindow::Word;
    static constexpr std::array kWords{Read, Edit, Mark, Sign, Hide, Pages};
    return kWords;
  }

  std::size_t captionIndex(ViewerWindow::Word word) {
    const auto words = captionWords();
    return static_cast<std::size_t>(std::ranges::find(words, word) - words.begin());
  }

  std::string wordName(ViewerWindow::Word word) {
    switch (word) {
    case ViewerWindow::Word::Edit: return i18n::tr("viewer.words.edit");
    case ViewerWindow::Word::Read: return i18n::tr("viewer.words.read");
    case ViewerWindow::Word::Mark: return i18n::tr("viewer.words.mark");
    case ViewerWindow::Word::Sign: return i18n::tr("viewer.words.sign");
    case ViewerWindow::Word::Hide: return i18n::tr("viewer.words.hide");
    case ViewerWindow::Word::Pages: return i18n::tr("viewer.words.pages");
    }
    return {};
  }

  void ViewerWindow::wordMenu() {
    std::vector<ContextMenuControlEntry> entries;
    const auto words = captionWords();
    for (std::size_t i = 0; i < words.size(); ++i) {
      entries.push_back({.id = static_cast<std::int32_t>(i), .label = wordName(words[i]), .radio = true,
                         .toggleState = words[i] == wordOf(m_tool) ? 1 : 0});
    }
    float x = 0.0F;
    float y = 0.0F;
    Node::mapToScene(m_wordButton, 0.0F, m_wordButton->height(), x, y);
    m_window.openContextMenu(std::move(entries), x, y, [this, alive = std::weak_ptr<bool>(m_alive)](std::int32_t id) {
      if (!alive.expired()) {
        setWord(captionWords()[static_cast<std::size_t>(id)]);
      }
    }, AppWindow::ContextMenuOrigin::PopupButton);
  }

  float ViewerWindow::barSpace() const {
    return m_mode == Mode::Pdf ? (kBarHeight + barInset()) * m_window.uiScale() : 0.0F;
  }

  float ViewerWindow::barBottom() const { return barInset() * m_window.uiScale(); }

  void ViewerWindow::coverBars(bool covered) {
    if (std::exchange(m_barsCovered, covered) != covered && m_bars != nullptr) {
      m_bars->setVisible(!covered);
      m_window.invalidate();
    }
  }

  void ViewerWindow::addBars(Renderer& renderer) {
    m_bars = m_root->addChild(ui::node({.zIndex = 20, .participatesInLayout = false}));
    m_bars->setVisible(!m_barsCovered);
    fillBars(renderer);
  }

  void ViewerWindow::forgetTools() {
    m_undoButton = nullptr;
    m_toolSwitch = nullptr;
    m_filledLabel = nullptr;
    m_saveButton = nullptr;
    m_colorRings.clear();
    if (m_formMaker) {
      m_formMaker->forgetBar();
    }
  }

  void ViewerWindow::fillBars(Renderer& renderer) {
    const float s = m_window.uiScale();
    const float gap = Tokens::spaceP8 * s;
    const float room = m_areaWidth - 2.0F * Tokens::spaceP12 * s;
    std::vector<std::unique_ptr<Node>> bars;
    // Wide, then without what the menus and keys have too, then the tools alone.
    for (int fit = 0; fit < 3; ++fit) {
      bars.clear();
      forgetTools(); // Read has none of them
      float width = 0.0F;
      const auto add = [&](std::unique_ptr<Flex> card) {
        auto bar = floating(renderer, std::move(card), s);
        width += bar->width() + (bars.empty() ? 0.0F : gap);
        bars.push_back(std::move(bar));
      };
      m_rateButton = nullptr;
      if (wordOf(m_tool) != Word::Read) {
        add(buildToolBar(fit == 0));
      } else if (aloudShown()) {
        auto tools = capsule(s);
        addAloudTools(*tools, fit < 2, s);
        add(std::move(tools));
      } else if (m_unsure) {
        auto tools = capsule(s);
        addPlaceTools(*tools, fit == 0, s);
        add(std::move(tools));
      } else if (m_comparison != nullptr && m_compareSide == 1) {
        auto tools = capsule(s);
        m_comparison->addTools(*tools, fit == 0, s);
        add(std::move(tools));
      } else if (m_comparison == nullptr && m_compareOffer) {
        auto offer = capsule(s);
        offer->addChild(ui::button({.text = i18n::tr("viewer.compare.offer"), .variant = ButtonVariant::Ghost, .radius = Tokens::sizeControlM * s / 2.0F,
                                    .height = Tokens::sizeControlM * s, .onClick = [this] { m_compareOffer(); }}));
        add(std::move(offer));
      }
      if (fit < 2 || bars.empty()) {
        add(buildPageBar(fit == 0));
      } else {
        m_pageInput = nullptr;
        m_viewButton = nullptr;
        m_zoomLabel = m_zoomOut = m_zoomIn = nullptr;
      }
      if (width <= room || fit == 2) {
        // In the middle; those of Mark stay where they began, so that no tool moves away when the shapes open beside it.
        float x = std::round((m_areaWidth - width) / 2.0F);
        if (wordOf(m_tool) == Word::Mark) {
          if (m_markBar.area == m_areaWidth) {
            x = std::clamp(m_markBar.x, std::min(x, Tokens::spaceP12 * s), std::max(x, std::floor(m_areaWidth - Tokens::spaceP12 * s - width)));
          }
          m_markBar = {.area = m_areaWidth, .x = x};
        }
        const float y = std::round(m_areaHeight - barSpace());
        for (std::unique_ptr<Node>& bar : bars) {
          bar->setPosition(x, y);
          x += bar->width() + gap;
          m_bars->addChild(std::move(bar));
        }
        break;
      }
    }
  }

  void ViewerWindow::refreshBars() {
    if (m_bars == nullptr || std::exchange(m_barsDue, true)) {
      return;
    }
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      m_barsDue = false;
      if (m_bars == nullptr) {
        return;
      }
      m_window.updateInPlace([this](Renderer& renderer) {
        std::vector<std::unique_ptr<Node>> old;
        while (!m_bars->children().empty()) {
          old.push_back(m_bars->removeChild(m_bars->children().back().get()));
        }
        m_window.input().forgetDetached();
        fillBars(renderer);
      });
      m_window.input().syncPointerHover();
    });
  }

  std::unique_ptr<Flex> ViewerWindow::buildToolBar(bool wide) {
    const float s = m_window.uiScale();
    const bool sign = wordOf(m_tool) == Word::Sign;
    auto bar = capsule(s);
    if (hiding()) {
      m_hideView->addTools(*bar, wide);
      return bar;
    }
    bar->addChild(ui::button({.out = &m_undoButton, .glyph = std::string("arrow-back-up"), .glyphSize = Tokens::sizeSymbol * s,
                              .enabled = m_depth > 0, .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("viewer.commands.undo"),
                              .radius = Tokens::sizeControlM * s / 2.0F, .width = Tokens::sizeControlM * s,
                              .height = Tokens::sizeControlM * s, .onClick = [this] { undo(); }}));
    if (arranging()) {
      m_pagesView->addTools(*bar, wide);
      bar->addChild(ui::button({.text = i18n::tr("viewer.commands.save-copy"), .variant = ButtonVariant::Primary,
                                .radius = Tokens::sizeControlM * s / 2.0F, .height = Tokens::sizeControlM * s,
                                .onClick = [this] { m_window.commands().run("file.save-copy"); }}));
      return bar;
    }
    if (m_tool == Tool::Edit && m_edit) {
      m_edit->addTools(*bar, wide);
      return bar;
    }
    if (m_tool == Tool::Form && m_formMaker) {
      m_formMaker->addTools(*bar, wide);
      return bar;
    }
    const std::span<const ToolLook> tools = sign ? std::span<const ToolLook>(kSignTools) : kMarkTools;
    const auto choice = [&](std::span<const ToolLook> looks, Segmented** out) {
      std::vector<ui::SegmentedOption> options;
      std::size_t now = 0;
      for (std::size_t i = 0; i < looks.size(); ++i) {
        options.push_back({.glyph = looks[i].glyph, .tooltip = i18n::tr(looks[i].name)});
        now = looks[i].tool == m_tool ? i : now;
      }
      return ui::segmented({.out = out, .options = std::move(options), .selectedIndex = now, .scale = s, .compact = true,
                            .onChange = [this, looks](std::size_t i) { setTool(looks[i].tool); }});
    };
    const std::uint32_t kind = markKind(m_tool);
    if (sign) {
      bar->addChild(choice(tools, &m_toolSwitch));
    } else {
      // The shapes stand behind one symbol, and open beside it with the last one used.
      std::vector<ui::SegmentedOption> options;
      std::size_t now = tools.size();
      for (std::size_t i = 0; i < tools.size(); ++i) {
        options.push_back({.glyph = tools[i].glyph, .tooltip = i18n::tr(tools[i].name)});
        now = tools[i].tool == m_tool ? i : now;
      }
      options.push_back({.glyph = "triangle-square-circle", .tooltip = i18n::tr("viewer.tools.shape")});
      bar->addChild(ui::segmented({.out = &m_toolSwitch, .options = std::move(options), .selectedIndex = now, .scale = s, .compact = true,
                                   .onChange = [this, tools](std::size_t i) { setTool(i < tools.size() ? tools[i].tool : m_shapeTool); }}));
      if (isShape(kind)) {
        bar->addChild(choice(kShapeTools, nullptr));
      }
      if (m_tool != Tool::Link && !markColors(kind).empty()) {
        bar->addChild(buildMarkColors(kind));
      }
      if (isShape(kind) || m_tool == Tool::Draw) {
        Button* pen = nullptr;
        auto button = ui::button({.out = &pen, .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("viewer.marks.pen"), .radius = Tokens::sizeControlM * s / 2.0F,
                                  .width = Tokens::sizeControlM * s, .height = Tokens::sizeControlM * s});
        pen->setOnClick([this, pen] { penMenu(pen); });
        // A line as wide as it draws.
        const float long1 = 14.0F * s;
        const float wide1 = std::clamp(penWidth(), 1.0F, 6.0F) * s;
        auto line = ui::box({.fill = colorSpecFromRole(ColorRole::Label1), .radius = wide1 / 2.0F, .width = long1, .height = wide1});
        line->setParticipatesInLayout(false);
        line->setPosition((Tokens::sizeControlM * s - long1) / 2.0F, (Tokens::sizeControlM * s - wide1) / 2.0F);
        button->addChild(std::move(line));
        bar->addChild(std::move(button));
      }
    }
    if (!sign) {
      return bar;
    }
    // Here with every tool, so none of them moves when another is taken up.
    bar->addChild(ui::button({.glyph = std::string("chevron-down"), .glyphSize = Tokens::sizeSymbolInline * s, .variant = ButtonVariant::Ghost,
                              .tooltip = i18n::tr("viewer.sign.change"), .radius = Tokens::sizeControlM * s / 2.0F,
                              .width = Tokens::sizeControlS * s, .height = Tokens::sizeControlM * s,
                              .onClick = [this] { openSignatures(std::nullopt); }}));
    if (m_filled.all > 0 && wide) {
      const bool all = m_filled.done == m_filled.all;
      bar->addChild(ui::button({.out = &m_filledLabel,
                                .text = i18n::tr(all ? "viewer.sign.all-filled" : "viewer.sign.filled", "done", m_filled.done, "all", m_filled.all),
                                .variant = ButtonVariant::Ghost,
                                .tooltip = all ? std::optional<std::string>{} : std::optional(i18n::tr("viewer.sign.next-empty")),
                                .radius = Tokens::sizeControlM * s / 2.0F, .height = Tokens::sizeControlM * s,
                                .onClick = [this] { showNextEmpty(); }}));
    }
    bar->addChild(ui::button({.out = &m_saveButton, .text = i18n::tr("viewer.commands.save-copy"), .variant = ButtonVariant::Primary,
                              .radius = Tokens::sizeControlM * s / 2.0F, .height = Tokens::sizeControlM * s,
                              .onClick = [this] { m_window.commands().run("file.save-copy"); }}));
    return bar;
  }

  std::unique_ptr<Node> ViewerWindow::buildZoom(bool framed) {
    const float s = m_window.uiScale();
    const float side = (framed ? Tokens::sizeControlS : Tokens::sizeControlM) * s;
    const float radius = framed ? Style::scaledRadius(Tokens::radiusR8, s) : side / 2.0F;
    auto zoom = ui::row({.align = FlexAlign::Center, .radius = radius});
    if (framed) {
      zoom->setFill(colorSpecFromRole(ColorRole::Fill1));
    }
    const auto step = [&](Button** button, const char* glyph, const char* tip, void (ViewerWindow::*run)()) {
      zoom->addChild(ui::button({.out = button, .glyph = std::string(glyph), .glyphSize = Tokens::sizeSymbolInline * s,
                                 .variant = ButtonVariant::Ghost, .tooltip = i18n::tr(tip), .radius = radius, .width = side,
                                 .height = side, .onClick = [this, run] { (this->*run)(); }}));
    };
    step(&m_zoomOut, "minus", "viewer.commands.zoom-out", &ViewerWindow::zoomOut);
    zoom->addChild(ui::button({.out = &m_zoomLabel, .text = zoomText(), .variant = ButtonVariant::Ghost,
                               .tooltip = i18n::tr("viewer.commands.zoom-fit"), .paddingH = framed ? std::nullopt : std::optional(Tokens::spaceP4 * s),
                               .radius = radius, .height = side, .onClick = [this] { zoomMenu(); }}));
    if (!framed) {
      m_zoomLabel->setMinWidth(Tokens::spaceP40 * s + Tokens::spaceP8 * s); // 100% and 85% keep the bar's width
    }
    step(&m_zoomIn, "plus", "viewer.commands.zoom-in", &ViewerWindow::zoomIn);
    return zoom;
  }

  std::unique_ptr<Flex> ViewerWindow::buildPageBar(bool wide) {
    const float s = m_window.uiScale();
    auto bar = capsule(s);
    if (arranging()) {
      m_pageInput = nullptr;
      m_viewButton = nullptr;
      m_zoomLabel = m_zoomOut = m_zoomIn = nullptr;
      m_pagesView->addSizes(*bar);
      return bar;
    }
    const std::string count = std::to_string(m_model.pageCount());
    const float digit = Style::fontSizeBody * 0.62F * s;
    auto page = ui::input({
        .value = std::to_string((flows() ? currentPage() : m_model.pageAt(m_scrollOffset + 1.0F)) + 1),
        .fontSize = Style::fontSizeBody * s,
        .controlHeight = Tokens::sizeControlM * s,
        .horizontalPadding = 0.0F,
        .frameVisible = false,
        .minLayoutWidth = 0.0F,
        .textAlign = TextAlign::End,
        .width = Tokens::spaceP12 * s + digit * static_cast<float>(count.size()),
        .onSubmit =
            [this](const std::string& text) {
              std::size_t number = 0;
              const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), number);
              if (ec == std::errc{} && end == text.data() + text.size() && number > 0) {
                goToPage(number - 1);
              }
              m_pageInput->setValue(std::to_string(targetPage() + 1));
            },
        .onFocusLoss =
            [this] {
              if (m_pageInput != nullptr) { // null when the bar with the field left the scene
                m_pageInput->setValue(std::to_string(currentPage() + 1));
              }
            },
    });
    page->inputArea()->setTabFocusKey("page");
    m_pageInput = page.get();
    bar->addChild(std::move(page));
    bar->addChild(ui::label({.text = "/ " + count, .fontSize = Style::fontSizeBody * s, .color = colorSpecFromRole(ColorRole::Label2),
                             .maxLines = 1}));
    m_viewButton = nullptr;
    if (wide) {
      bar->addChild(divider(s));
    }
    bar->addChild(buildZoom(false));
    m_zoomOut->setVisible(wide);
    m_zoomIn->setVisible(wide);
    if (wide) {
      bar->addChild(divider(s));
      if (canReadAloud() && (!aloudShown() || wordOf(m_tool) != Word::Read)) {
        bar->addChild(ui::button({.glyph = std::string(aloudShown() ? "player-stop" : "volume"), .glyphSize = Tokens::sizeSymbol * s,
                                  .variant = ButtonVariant::Ghost, .tooltip = i18n::tr(aloudShown() ? "viewer.aloud.stop" : "viewer.aloud.title"),
                                  .radius = Tokens::sizeControlM * s / 2.0F, .width = Tokens::sizeControlM * s, .height = Tokens::sizeControlM * s,
                                  .onClick = [this] { m_window.commands().run("view.read-aloud"); }}));
      }
      bar->addChild(ui::button({.out = &m_viewButton, .glyph = std::string("eye"), .glyphSize = Tokens::sizeSymbol * s,
                                .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("viewer.commands.page-view"),
                                .radius = Tokens::sizeControlM * s / 2.0F, .width = Tokens::sizeControlM * s,
                                .height = Tokens::sizeControlM * s,
                                .onClick = [this] { m_window.commands().run("view.page-view"); }}));
    }
    return bar;
  }

  std::unique_ptr<Node> ViewerWindow::buildMarkColors(std::uint32_t kind) {
    const float s = m_window.uiScale();
    const float cell = Tokens::sizeControlS * s;
    const float side = 14.0F * s;
    const float ringSide = side + 6.0F * s;
    auto row = ui::row({.align = FlexAlign::Center});
    m_colorRings.clear();
    for (const HighlightColor& color : markColors(kind)) {
      auto button = ui::button({.variant = ButtonVariant::Ghost, .tooltip = i18n::tr("viewer.marks." + std::string(color.name)),
                                .radius = cell / 2.0F, .width = cell, .height = cell,
                                .onClick = [this, kind, color] {
                                  setMarkColor(kind, color);
                                  if (m_shapeFocus && m_shapeFocus->id != 0) { // the one in hand gets it too
                                    change({.msg = {.op = preview::op::AnnotColor, .b = m_shapeFocus->id, .c = m_shapeFocus->rgb = color.rgb}});
                                  }
                                }});
      const auto place = [&](std::unique_ptr<Node> node, float size) {
        node->setParticipatesInLayout(false);
        node->setPosition((cell - size) / 2.0F, (cell - size) / 2.0F);
        return button->addChild(std::move(node));
      };
      m_colorRings.push_back(place(ui::box({.border = colorSpecFromRole(ColorRole::Label1), .borderWidth = 1.5F * s,
                                             .radius = ringSide / 2.0F, .width = ringSide, .height = ringSide}), ringSide));
      // A hairline, so that black shows on a dark bar.
      place(ui::box({.fill = fixedColorSpec(rgbHex(color.rgb)), .border = colorSpecFromRole(ColorRole::Label1, 0.25F), .borderWidth = 1.0F * s,
                     .radius = side / 2.0F, .width = side, .height = side}), side);
      row->addChild(std::move(button));
    }
    syncHighlighters();
    return row;
  }

  void ViewerWindow::syncHighlighters() {
    const std::uint32_t kind = markKind(m_tool);
    const auto colors = markColors(kind);
    const HighlightColor& now = markColor(kind);
    for (std::size_t i = 0; i < std::min(m_colorRings.size(), colors.size()); ++i) {
      m_colorRings[i]->setVisible(colors[i].name == now.name);
    }
    m_window.invalidate();
  }

} // namespace viewer
