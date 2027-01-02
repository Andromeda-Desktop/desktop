#include "viewer_window.h"

#include "app/app_window.h"
#include "app/command_table.h"
#include "bar_parts.h"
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

// The bar that floats over the lower edge of the pages: the tools, always the same ones in the same places, beside them
// the page and the zoom, and above it a strip with what the tool in hand can be set to.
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
    constexpr std::array kWordTools{ToolLook{Highlight, "highlight", "viewer.tools.highlight"}, ToolLook{Underline, "underline", "viewer.tools.underline"},
                                    ToolLook{Strike, "strikethrough", "viewer.tools.strike"}};
    constexpr std::array kDrawTools{ToolLook{Draw, "pencil", "viewer.tools.draw"}, ToolLook{Arrow, "arrow-up-right", "viewer.tools.arrow"},
                                    ToolLook{Line, "line", "viewer.tools.line"}, ToolLook{Square, "square", "viewer.tools.square"},
                                    ToolLook{Circle, "circle", "viewer.tools.circle"}};
    constexpr std::array kSignTools{ToolLook{Sign, "signature", "viewer.tools.signature"}, ToolLook{Type, "cursor-text", "viewer.tools.type"},
                                    ToolLook{Tick, "check", "viewer.tools.tick"}, ToolLook{Form, "forms", "viewer.tools.form"}};

    // What the bar has, in its order. In the least room the ones that are `spare` are in the menu of the plus alone.
    struct MainTool {
      ViewerWindow::Tool tool;
      const char* glyph;
      const char* name;
      bool spare = false;
    };
    constexpr std::array kMainTools{MainTool{Edit, "typography", "viewer.bar.text"}, MainTool{Highlight, "highlight", "viewer.tools.highlight"},
                                    MainTool{Note, "note", "viewer.tools.note", true}, MainTool{Draw, "pencil", "viewer.tools.draw"},
                                    MainTool{Sign, "signature", "viewer.words.sign"}, MainTool{Hide, "rectangle-filled", "viewer.words.hide", true}};

    // The one of them a tool belongs to; Select for none, as with what the plus offers.
    constexpr ViewerWindow::Tool mainOf(ViewerWindow::Tool tool) {
      switch (tool) {
      case Underline:
      case Strike: return Highlight;
      case Arrow:
      case Line:
      case Square:
      case Circle: return Draw;
      case Type:
      case Tick:
      case Form: return Sign;
      case Link:
      case Arrange: return Select;
      default: return tool;
      }
    }
  } // namespace

  std::unique_ptr<Node> floatingBar(Renderer& renderer, std::unique_ptr<Flex> card, float s) {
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

  std::unique_ptr<Flex> barCapsule(float s) {
    const float h = kBarHeight * s;
    auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s, .fill = colorSpecFromRole(ColorRole::Popover),
                        .radius = h / 2.0F, .height = h});
    const float pad = (kBarHeight - Tokens::sizeControlM) / 2.0F * s; // the same around every control
    row->setPadding(0.0F, pad);
    row->setBorder(colorSpecFromRole(ColorRole::Stroke), std::max(1.0F, 0.5F * s)); // a light bar on white paper has an edge
    return row;
  }

  std::unique_ptr<Node> barDivider(float s) {
    auto line = ui::box({.fill = colorSpecFromRole(ColorRole::Separator), .width = std::max(1.0F, 0.5F * s),
                         .height = Tokens::spaceP16 * s});
    return ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP4 * s}, std::move(line));
  }

  std::unique_ptr<Node> colorDot(const HighlightColor& color, Node** ring, float s, std::function<void()> run) {
    const float cell = Tokens::sizeControlS * s;
    const float side = 14.0F * s;
    const float ringSide = side + 6.0F * s;
    auto button = ui::button({.variant = ButtonVariant::Ghost, .tooltip = i18n::tr("viewer.marks." + std::string(color.name)),
                              .radius = cell / 2.0F, .width = cell, .height = cell, .onClick = std::move(run)});
    const auto place = [&](std::unique_ptr<Node> node, float size) {
      node->setParticipatesInLayout(false);
      node->setPosition((cell - size) / 2.0F, (cell - size) / 2.0F);
      return button->addChild(std::move(node));
    };
    if (ring != nullptr) {
      *ring = place(ui::box({.border = colorSpecFromRole(ColorRole::Label1), .borderWidth = 1.5F * s, .radius = ringSide / 2.0F,
                             .width = ringSide, .height = ringSide}), ringSide);
    }
    // A hairline, so that black shows on a dark bar.
    place(ui::box({.fill = fixedColorSpec(rgbHex(color.rgb)), .border = colorSpecFromRole(ColorRole::Label1, 0.25F), .borderWidth = 1.0F * s,
                   .radius = side / 2.0F, .width = side, .height = side}), side);
    return button;
  }

  float ViewerWindow::barSpace(bool strip) const {
    const float bars = m_officeBar != nullptr ? (strip ? kBarHeight : 0.0F) : strip ? 2.0F * kBarHeight + Tokens::spaceP8 : kBarHeight;
    return m_mode == Mode::Pdf ? (bars + barInset()) * m_window.uiScale() : 0.0F;
  }

  float ViewerWindow::barBottom() const { return barInset() * m_window.uiScale(); }

  // A press on a tool of the bar. With words chosen it does its work on them, and reading goes on.
  void ViewerWindow::takeTool(Tool tool) {
    if (mainOf(m_tool) == tool) {
      setWord(Word::Read); // a second press puts it down
      return;
    }
    if (m_tool == Tool::Select && chosenWords()) {
      switch (tool) {
      case Tool::Edit: changeChosen(); return;
      case Tool::Highlight: markSelection(markKind(mainOf(m_markTool) == Tool::Highlight ? m_markTool : Tool::Highlight)); return;
      case Tool::Note: noteChosen(); return;
      case Tool::Hide: hideChosen(); return;
      default: break;
      }
    }
    // Under its button a tool is the kind of it that was last in hand.
    const Tool last = tool == Tool::Highlight ? m_wordTool : tool == Tool::Draw ? m_drawTool : tool;
    setTool(last);
  }

  void ViewerWindow::moreTools(Button* plus) {
    enum : std::int32_t { kType = 1, kTick, kPicture, kLink, kForm, kNote, kHide, kArrange, kPages, kNumbers, kWatermark };
    std::vector<ContextMenuControlEntry> entries;
    const auto add = [&](std::int32_t id, const char* glyph, const char* name) {
      entries.push_back({.id = id, .label = i18n::tr(name), .glyph = glyph});
    };
    if (m_fewTools) {
      add(kNote, "note", "viewer.tools.note");
      add(kHide, "rectangle-filled", "viewer.words.hide");
      entries.push_back({.separator = true});
    }
    add(kType, "cursor-text", "viewer.tools.type");
    add(kTick, "check", "viewer.tools.tick");
    add(kPicture, "photo-plus", "viewer.edit.add-picture");
    add(kLink, "link", "viewer.tools.link");
    add(kForm, "forms", "viewer.commands.make-form");
    entries.push_back({.separator = true});
    add(kArrange, "layout-grid", "viewer.bar.arrange");
    add(kPages, "file-plus", "viewer.commands.add-pages");
    add(kNumbers, "hash", "viewer.commands.page-numbers");
    add(kWatermark, "text-caption", "viewer.commands.watermark");
    float x = 0.0F;
    float y = 0.0F;
    Node::mapToScene(plus, 0.0F, 0.0F, x, y);
    m_window.openContextMenu(std::move(entries), x, y, [this, alive = std::weak_ptr<bool>(m_alive)](std::int32_t id) {
      if (alive.expired()) {
        return;
      }
      switch (id) {
      case kType: setTool(Tool::Type); break;
      case kTick: setTool(Tool::Tick); break;
      case kPicture:
        setTool(Tool::Edit);
        m_edit->addPicture();
        break;
      case kLink: addLink(); break;
      case kForm: makeForm(); break;
      case kNote: takeTool(Tool::Note); break;
      case kHide: takeTool(Tool::Hide); break;
      case kArrange: arrange(); break;
      case kPages: addPages(); break;
      case kNumbers: numberPages(); break;
      case kWatermark: watermarkPages(); break;
      }
    }, AppWindow::ContextMenuOrigin::PopupButton);
  }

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
    m_toolSwitch = nullptr;
    if (m_officeBar == nullptr) { // else that bar has them
      m_wordBar = {};
    }
    m_filledLabel = nullptr;
    m_colorRings.clear();
    if (m_formMaker) {
      m_formMaker->forgetBar();
    }
  }

  // What stands above the bar; null for nothing.
  std::unique_ptr<Flex> ViewerWindow::buildStrip(bool wide) {
    const float s = m_window.uiScale();
    if (arranging()) {
      return nullptr; // the bar itself has its tools
    }
    if (m_tool != Tool::Select) {
      return buildToolStrip(wide);
    }
    auto strip = barCapsule(s);
    if (aloudShown()) {
      addAloudTools(*strip, wide, s);
    } else if (m_unsure) {
      addPlaceTools(*strip, wide, s);
    } else if (m_comparison != nullptr && m_compareSide == 1) {
      m_comparison->addTools(*strip, wide, s);
    } else if (m_comparison == nullptr && m_compareOffer) {
      strip->addChild(ui::button({.text = i18n::tr("viewer.compare.offer"), .variant = ButtonVariant::Ghost, .radius = Tokens::sizeControlM * s / 2.0F,
                                  .height = Tokens::sizeControlM * s, .onClick = [this] { m_compareOffer(); }}));
    } else {
      return nullptr;
    }
    return strip;
  }

  void ViewerWindow::fillBars(Renderer& renderer) {
    const float s = m_window.uiScale();
    const bool apart = m_officeBar != nullptr; // the tools are at the top, and the page and zoom at the foot
    const float between = apart ? 0.0F : Tokens::spaceP8 * s;
    const float edge = Tokens::spaceP12 * s;
    const float room = m_areaWidth - 2.0F * edge;
    forgetTools(); // Read has none of them
    m_rateButton = nullptr;
    // With names, without them, then without what the menus and keys have too. The width alone decides, so that no tool
    // moves when another is taken up.
    std::unique_ptr<Node> tools;
    std::unique_ptr<Node> page;
    for (int fit = 0; fit < 5; ++fit) {
      tools = apart ? ui::node({}) : floatingBar(renderer, buildToolBar(fit), s);
      page = apart ? ui::node({}) : floatingBar(renderer, buildPageBar(fit), s);
      if (tools->width() + between + page->width() <= room) {
        break;
      }
    }
    const float y = std::round(m_areaHeight - barSpace(false));
    const float x = std::max(edge, std::round((m_areaWidth - tools->width() - between - page->width()) / 2.0F));
    std::unique_ptr<Node> strip;
    for (const bool wide : {true, false}) {
      if (auto card = buildStrip(wide)) {
        strip = floatingBar(renderer, std::move(card), s);
        if (strip->width() <= room) {
          break;
        }
        if (wide) {
          forgetTools();
        }
      }
    }
    m_strip = strip != nullptr;
    if (strip) {
      // Over the tools it belongs to.
      const float at = std::round(x + (tools->width() - strip->width()) / 2.0F);
      strip->setPosition(std::clamp(at, edge, std::max(edge, m_areaWidth - edge - strip->width())), std::round(m_areaHeight - barSpace(true)));
      m_bars->addChild(std::move(strip));
    }
    page->setPosition(x + tools->width() + between, y);
    tools->setPosition(x, y);
    m_bars->addChild(std::move(tools));
    m_bars->addChild(std::move(page));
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
        refillBars(renderer);
      });
      m_window.input().syncPointerHover();
    });
  }

  void ViewerWindow::refillBars(Renderer& renderer) {
    std::vector<std::unique_ptr<Node>> old;
    while (!m_bars->children().empty()) {
      old.push_back(m_bars->removeChild(m_bars->children().back().get()));
    }
    m_window.input().forgetDetached();
    fillBars(renderer);
  }

  // `fit`: 0 with the names, 4 in the least room.
  std::unique_ptr<Flex> ViewerWindow::buildToolBar(int fit) {
    const float s = m_window.uiScale();
    const float side = Tokens::sizeControlM * s;
    auto bar = barCapsule(s);
    if (isWord()) {
      return buildWordBar(fit);
    }
    m_fewTools = fit >= 3;
    if (arranging()) {
      m_pagesView->addTools(*bar, fit == 0);
      bar->addChild(ui::button({.text = i18n::tr("viewer.bar.done"), .variant = ButtonVariant::Primary, .radius = side / 2.0F, .height = side,
                                .onClick = [this] { setWord(Word::Read); }}));
      return bar;
    }
    for (const MainTool& tool : kMainTools) {
      if (m_fewTools && tool.spare) {
        continue;
      }
      const bool on = mainOf(m_tool) == tool.tool;
      const std::string name = i18n::tr(tool.name);
      bar->addChild(ui::button({.text = fit == 0 ? std::optional(name) : std::nullopt, .glyph = std::string(tool.glyph),
                                .glyphSize = Tokens::sizeSymbol * s, .selected = on, .variant = ButtonVariant::Ghost,
                                .tooltip = fit == 0 ? std::nullopt : std::optional(name), .radius = side / 2.0F,
                                .width = fit == 0 ? std::nullopt : std::optional(side), .height = side,
                                .onClick = [this, which = tool.tool] { takeTool(which); }}));
    }
    bar->addChild(barDivider(s));
    Button* plus = nullptr;
    auto more = ui::button({.out = &plus, .glyph = std::string("plus"), .glyphSize = Tokens::sizeSymbol * s, .selected = m_tool == Tool::Link,
                            .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("viewer.bar.more"), .radius = side / 2.0F, .width = side, .height = side});
    plus->setOnClick([this, plus] { moreTools(plus); });
    bar->addChild(std::move(more));
    return bar;
  }

  // What the tool in hand can be set to; null when that is nothing.
  std::unique_ptr<Flex> ViewerWindow::buildToolStrip(bool wide) {
    const float s = m_window.uiScale();
    const bool sign = wordOf(m_tool) == Word::Sign;
    auto bar = barCapsule(s);
    if (m_tool == Tool::Note || m_tool == Tool::Link) {
      bar->addChild(ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP8 * s},
                            ui::label({.text = i18n::tr(m_tool == Tool::Note ? "viewer.bar.note-hint" : "viewer.bar.link-hint"), .fontSize = Style::fontSizeBody * s,
                                       .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1})));
      return bar;
    }
    if (hiding()) {
      m_hideView->addTools(*bar, wide);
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
    const std::span<const ToolLook> tools = sign ? std::span<const ToolLook>(kSignTools) : mainOf(m_tool) == Tool::Draw ? std::span<const ToolLook>(kDrawTools) : kWordTools;
    std::vector<ui::SegmentedOption> options;
    std::size_t now = 0;
    for (std::size_t i = 0; i < tools.size(); ++i) {
      options.push_back({.glyph = tools[i].glyph, .tooltip = i18n::tr(tools[i].name)});
      now = tools[i].tool == m_tool ? i : now;
    }
    bar->addChild(ui::segmented({.out = &m_toolSwitch, .options = std::move(options), .selectedIndex = now, .scale = s, .compact = true,
                                 .onChange = [this, tools](std::size_t i) { setTool(tools[i].tool); }}));
    const std::uint32_t kind = markKind(m_tool);
    if (!sign) {
      if (!markColors(kind).empty()) {
        bar->addChild(buildMarkColors(kind));
      }
      if (mainOf(m_tool) == Tool::Draw) {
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

  void ViewerWindow::goToTyped(const std::string& text) {
    std::size_t number = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), number);
    if (ec == std::errc{} && end == text.data() + text.size() && number > 0) {
      goToPage(number - 1);
    }
    if (m_pageInput != nullptr) {
      m_pageInput->setValue(std::to_string(targetPage() + 1));
    }
  }

  std::unique_ptr<Flex> ViewerWindow::buildPageBar(int fit) {
    const float s = m_window.uiScale();
    const bool wide = fit < 2;
    auto bar = barCapsule(s);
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
            [this](const std::string& text) { goToTyped(text); },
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
      bar->addChild(barDivider(s));
    }
    if (fit < 4) {
      bar->addChild(buildZoom(false));
      m_zoomOut->setVisible(wide);
      m_zoomIn->setVisible(wide);
    } else { // the keys and the wheel zoom as ever
      m_zoomLabel = m_zoomOut = m_zoomIn = nullptr;
    }
    if (wide) {
      bar->addChild(barDivider(s));
      if (canReadAloud()) { // it stays while it reads, so that nothing beside it moves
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
    auto row = ui::row({.align = FlexAlign::Center});
    m_colorRings.clear();
    for (const HighlightColor& color : markColors(kind)) {
      Node* ring = nullptr;
      row->addChild(colorDot(color, &ring, s, [this, kind, color] {
        setMarkColor(kind, color);
        if (m_shapeFocus && m_shapeFocus->id != 0) { // the one in hand gets it too
          change({.msg = {.op = preview::op::AnnotColor, .b = m_shapeFocus->id, .c = m_shapeFocus->rgb = color.rgb}});
        }
      }));
      m_colorRings.push_back(ring);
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
