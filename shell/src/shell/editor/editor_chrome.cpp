#include "shell/editor/editor_chrome.h"

#include "design_tokens.h"
#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "render/scene/image_node.h"
#include "render/scene/input_dispatcher.h"
#include "render/scene/node.h"
#include "shell/editor/shape_pad.h"
#include "tokens/desktop_edit.h"
#include "tokens/editor.h"
#include "tokens/lock.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/scroll_view.h"
#include "ui/controls/segmented.h"
#include "ui/controls/slider.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <string_view>
#include <utility>

namespace editor {

  struct EditorChrome::PictureNode {
    Image* image = nullptr;
    Button* button = nullptr;
    std::string source;
    float x = 0.0F;
    bool asked = false;
  };

  namespace {

    // The design of Dec 30 (docs/design/rulebook 9.15 "Editor"), in px at scale 1.
    const float& kEdge = Tokens::componentEditorEdge;
    const float& kTopEdge = Tokens::componentEditorTopEdge;
    const float& kTopHeight = Tokens::componentEditorTop;
    const float& kTrayWidth = Tokens::componentEditorTrayWidth;
    const float& kTrayClosed = Tokens::componentEditorTrayClosed;
    const float& kTrayRadius = Tokens::componentEditorTrayRadius;
    const float& kRowHeight = Tokens::componentEditorRow;
    const float& kRowBottom = Tokens::componentEditorRowBottom;
    const float& kContentTop = Tokens::componentEditorContentTop;
    const float& kTileWidth = Tokens::componentEditorTileWidth;
    const float& kTileHeight = Tokens::componentEditorTileHeight;
    const float& kTileGap = Tokens::componentEditorTileGap;
    const float& kTileGapMost = Tokens::componentEditorTileGapMost;
    const float& kNameHeight = Tokens::componentEditorName;
    const float& kAddWidth = Tokens::componentEditorAddWidth;
    const float& kCardWidth = Tokens::componentEditorCardWidth;
    const float& kCardTop = Tokens::componentEditorCardTop;
    const float& kFontTile = Tokens::componentEditorFontTile;
    constexpr int kFontColumns = 4;
    const float& kWordsHeight = Tokens::componentEditorWords;
    // The card shows at least the field at its top, with its name and the room around it.
    float cardLeast() noexcept { return 2.0F * kWordsHeight; }
    const float& kPadWidth = Tokens::componentEditorPadWidth;
    const float& kPadHeight = Tokens::componentEditorPadHeight;
    const float& kSwatch = Tokens::componentEditorSwatch;
    const float& kSwatchCell = Tokens::componentEditorSwatchCell;
    const float& kAllTileWidth = Tokens::componentEditorAllTileWidth;
    const float& kAllTileHeight = Tokens::componentEditorAllTileHeight;
    const float& kAllHeight = Tokens::componentEditorAllHeight;
    const float& kSliderWidth = Tokens::componentEditorSliderWidth;
    const float& kSliderLeast = Tokens::componentEditorSliderLeast;
    const float& kSliderName = Tokens::componentEditorSliderName;
    const float& kFilterWidth = Tokens::componentEditorFilterWidth;
    // Below this width the tabs of the open tray show their symbols alone.
    const float& kWordyRow = Tokens::componentEditorWordyRow;

    struct TabFace {
      const char* glyph;
      const char* name;
    };
    constexpr std::array<TabFace, kTabs.size()> kTabFaces{{
        {"photo", "editor.tabs.pictures"},
        {"sparkles", "editor.tabs.looks"},
        {"clock", "editor.tabs.clock"},
        {"typography", "editor.tabs.text"},
        {"layout-grid", "editor.tabs.widgets"},
    }};

    constexpr std::array<const char*, kClockSliders> kSliderNames{
        "editor.clock.weight", "editor.clock.width", "editor.clock.round",
        "editor.clock.size",   "editor.clock.slant", "editor.clock.frost",
        "editor.text.spacing", "editor.text.tilt",
    };

    float mix(float a, float b, float t) { return a + (b - a) * t; }

    // A choice on the glass: white with dark ink while it is the current one.
    Button::ButtonPalette choicePalette(bool on, ColorSpec rest) {
      Button::ButtonPalette palette;
      const ColorSpec ink = colorSpecFromRole(on ? ColorRole::SolidRegular : ColorRole::Label1);
      const ColorSpec clear = clearColorSpec();
      const ColorSpec fill = on ? colorSpecFromRole(ColorRole::Label1) : rest;
      palette.normal = {.bg = fill, .border = clear, .label = ink};
      palette.hover = {.bg = on ? fill : colorSpecFromRole(ColorRole::Fill2), .border = clear, .label = ink};
      palette.pressed = {.bg = on ? fill : colorSpecFromRole(ColorRole::Fill3), .border = clear, .label = ink};
      palette.disabled = {
          .bg = rest, .border = clear, .label = colorSpecFromRole(ColorRole::Label3)
      };
      palette.selected = palette.normal;
      palette.keyboard = palette.normal;
      return palette;
    }

    ColorSpec quiet() { return colorSpecFromRole(ColorRole::Fill1); }

    // Lays `child` over its parent's box, outside the parent's own layout.
    template <typename T> T* over(Node& parent, std::unique_ptr<T> child, float x, float y) {
      child->setParticipatesInLayout(false);
      child->setHitTestVisible(false);
      child->setPosition(x, y);
      return static_cast<T*>(parent.addChild(std::move(child)));
    }

    // What the card's nodes are built from: `clock` without the values its controls show.
    ClockTools builtFrom(ClockTools clock) {
      clock.font = -1;
      // The field shows the words itself; the samples of the fonts follow them.
      if (clock.words) {
        clock.words = std::string{};
      }
      clock.note = clock.note.empty() ? "" : "note";
      clock.material = 0;
      clock.colour = -1;
      clock.all.clear();
      clock.allPicked = -1;
      for (std::size_t i = 0; i < clock.sliders.size(); ++i) {
        const auto slider = static_cast<ClockSlider>(i);
        Range& range = clock.sliders[i];
        range.value = 0.0F;
        // The pad shows its two axes as shares of their ranges.
        if (slider == ClockSlider::Weight || slider == ClockSlider::Width) {
          range = {.min = 0.0F, .max = range.usable() ? 1.0F : 0.0F};
        }
      }
      for (Chip& toggle : clock.toggles) {
        toggle.on = false;
      }
      return clock;
    }

    PictureTools builtFrom(PictureTools pictures) {
      pictures.picked = -1;
      pictures.filter = 0;
      pictures.scope = pictures.scope.empty() ? "" : "scope";
      pictures.blur = pictures.blur.has_value() ? std::optional(0.0F) : std::nullopt;
      pictures.dim = pictures.dim.has_value() ? std::optional(0.0F) : std::nullopt;
      return pictures;
    }

    LookTools builtFrom(LookTools looks) {
      looks.picked = -1;
      return looks;
    }

    // The row beside the tabs; its tiles are compared for themselves.
    WidgetTools builtFrom(WidgetTools widgets) {
      widgets.tiles.clear();
      widgets.filter = 0;
      widgets.query.clear();
      widgets.empty.clear();
      return widgets;
    }

    float share(const Range& range) {
      return range.usable() ? std::clamp((range.value - range.min) / (range.max - range.min), 0.0F, 1.0F) : 0.5F;
    }

  } // namespace

  EditorChrome::EditorChrome(Host host) : m_host(std::move(host)) {}

  EditorChrome::~EditorChrome() { clear(); }

  void EditorChrome::clear() {
    if (m_root == nullptr) {
      return;
    }
    for (AnimationManager::Id* id : {&m_trayAnim, &m_cardAnim, &m_shownAnim, &m_arrivedAnim}) {
      if (*id != 0) {
        m_host.animations.cancel(*id);
        *id = 0;
      }
    }
    m_syncing = true;
    const std::unique_ptr<Node> gone = m_parent->removeChild(m_root);
    m_host.dispatcher.forgetDetached();
    m_syncing = false;
    m_root = nullptr;
    m_top = nullptr;
    m_message = nullptr;
    m_messageText = nullptr;
    m_messageRect = {};
    m_sides = nullptr;
    m_undo = m_redo = nullptr;
    m_tray = nullptr;
    m_tabs = {};
    m_tabRow = nullptr;
    m_content = nullptr;
    m_contentTab.reset();
    m_contentFonts = false;
    m_lookFronts.clear();
    m_lookFront.reset();
    m_lookDepth.reset();
    m_pictures.clear();
    m_scroll = nullptr;
    m_choices.clear();
    m_choiceNames.clear();
    m_rowChips.clear();
    m_blur = m_dim = nullptr;
    m_card = nullptr;
    m_cardScroll = nullptr;
    m_words = nullptr;
    m_fonts.clear();
    m_toggles.clear();
    m_note = nullptr;
    m_colours.clear();
    m_materials = nullptr;
    m_pad = nullptr;
    m_sliders = {};
    m_builtClock = {};
    m_builtScale = 0.0F;
  }

  void EditorChrome::build(Node& parent) {
    clear();
    m_parent = &parent;
    m_root = parent.addChild(ui::node({}));
    // The glass under its parts sets the ink of all of them.
    m_card = m_root->addChild(ui::node({}));
    m_card->setClipChildren(true);
    m_card->setVisible(false);
    m_tray = m_root->addChild(ui::node({}));
    m_tray->setClipChildren(true);
  }

  void EditorChrome::setTools(EditorTools tools) { m_tools = std::move(tools); }

  void EditorChrome::setAway(bool away) {
    if (std::exchange(m_away, away) != away && m_root != nullptr) {
      drive(m_shownAnim, m_shown, away ? 0.0F : 1.0F);
    }
  }

  bool EditorChrome::open() const noexcept {
    return m_tools.allFonts || (m_tools.tab.has_value() && !opensCard(m_tools.tab));
  }

  float EditorChrome::contentHeight() const noexcept {
    if (m_tools.allFonts) {
      return kAllHeight;
    }
    return kContentTop + kTileHeight + kNameHeight;
  }

  void EditorChrome::drive(AnimationManager::Id& id, float& value, float to) {
    if (id == 0 && value == to) {
      return;
    }
    id = m_host.animations.drive(
        id, value, to, Style::spring(to > value ? Tokens::springOpen : Tokens::springClose),
        [this, &value](float v) {
          value = v;
          place();
          m_host.redraw();
        },
        [this, &id, &value] {
          id = 0;
          value = value > 0.5F ? 1.0F : 0.0F;
          place();
          m_host.relayout();
        },
        m_root, 0.0F, Unit::Progress, true
    );
    if (id == 0) {
      value = to;
      place();
      m_host.redraw();
    }
  }

  std::unique_ptr<Button> EditorChrome::chip(const Chip& chip, std::function<void()> press) const {
    return ui::button({
        .text = chip.name,
        .glyph = chip.glyph.empty() ? std::nullopt : std::optional(chip.glyph),
        .name = chip.name,
        .fontSize = Tokens::typeFootnote.size * m_scale,
        .glyphSize = Tokens::sizeSymbolInline * m_scale,
        .enabled = chip.enabled,
        .customPalette = choicePalette(chip.on, quiet()),
        .minHeight = Tokens::spaceP32 * m_scale,
        .maxHeight = Tokens::spaceP32 * m_scale,
        .paddingV = 0.0F,
        .paddingH = Tokens::spaceP12 * m_scale,
        .gap = Tokens::spaceP8 * m_scale,
        .radius = Tokens::spaceP16 * m_scale,
        .onClick = std::move(press),
        .configure = [&](Button& button) {
          if (button.label() != nullptr) {
            button.label()->setFontWeight(FontWeight::SemiBold);
          }
        },
    });
  }

  void EditorChrome::buildTop() {
    if (m_top != nullptr) {
      (void)m_root->removeChild(m_top);
      m_host.dispatcher.forgetDetached();
    }
    const float s = m_scale;
    const auto step = [&](Button*& out, const char* glyph, const char* name, std::function<void()> press) {
      return ui::button({
          .out = &out,
          .glyph = glyph,
          .name = i18n::tr(name),
          .glyphSize = Tokens::sizeSymbol * s,
          .customPalette = choicePalette(false, clearColorSpec()),
          .tooltip = i18n::tr(name),
          .minWidth = Tokens::spaceP32 * s,
          .minHeight = Tokens::spaceP32 * s,
          .padding = 0.0F,
          .radius = Tokens::spaceP16 * s,
          .onClick = std::move(press),
      });
    };
    auto sides = ui::segmented({
        .out = &m_sides,
        .options = std::vector<ui::SegmentedOption>{
            {.label = i18n::tr("editor.desktop")}, {.label = i18n::tr("editor.lock-screen")}
        },
        .selectedIndex = std::to_underlying(m_tools.side),
        .scale = s,
        .onChange = [this](std::size_t index) {
          if (!m_syncing) {
            m_host.listener.showSide(static_cast<Side>(index));
          }
        },
    });
    sides->setThumbRoles(ColorRole::Label1, ColorRole::SolidRegular);
    auto done = ui::button({
        .text = i18n::tr("editor.done"),
        .fontSize = Tokens::typeBody.size * s,
        .variant = ButtonVariant::Primary,
        .minWidth = 84.0F * s,
        .minHeight = Tokens::spaceP32 * s,
        .paddingV = 0.0F,
        .paddingH = Tokens::spaceP16 * s,
        .radius = Tokens::spaceP16 * s,
        .onClick = [this] { m_host.listener.finishEditing(); },
    });
    auto row = ui::row(
        {.out = &m_top, .align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .paddingV = 0.0F,
         .paddingH = Tokens::spaceP8 * s, .minHeight = kTopHeight * s},
        step(m_undo, "arrow-back-up", "editor.undo", [this] { m_host.listener.undoStep(); }),
        step(m_redo, "arrow-forward-up", "editor.redo", [this] { m_host.listener.redoStep(); }), std::move(sides),
        std::move(done)
    );
    m_root->insertChildAt(0, std::move(row));
    if (m_message != nullptr) {
      (void)m_root->removeChild(m_message);
    }
    auto message = ui::row(
        {.out = &m_message, .align = FlexAlign::Center, .paddingV = Tokens::spaceP8 * s,
         .paddingH = Tokens::spaceP16 * s},
        ui::label({
            .out = &m_messageText,
            .text = m_tools.message,
            .fontSize = Tokens::typeBody.size * s,
            .color = colorSpecFromRole(ColorRole::Label1),
            .maxLines = 2,
        })
    );
    message->setHitTestVisible(false);
    m_root->insertChildAt(1, std::move(message));
  }

  void EditorChrome::buildTray() {
    if (m_tabRow != nullptr) {
      (void)m_tray->removeChild(m_tabRow);
      m_host.dispatcher.forgetDetached();
    }
    const float s = m_scale;
    auto row = ui::row({.out = &m_tabRow, .align = FlexAlign::Center, .gap = Tokens::spaceP4 * s});
    for (std::size_t i = 0; i < kTabs.size(); ++i) {
      const std::string name = i18n::tr(kTabFaces[i].name);
      row->addChild(ui::button({
          .out = &m_tabs[i],
          .text = name,
          .glyph = kTabFaces[i].glyph,
          .name = name,
          .fontSize = Tokens::typeBody.size * s,
          .glyphSize = Tokens::sizeSymbolInline * s,
          .customPalette = choicePalette(false, clearColorSpec()),
          .minHeight = kRowHeight * s,
          .paddingV = 0.0F,
          .paddingH = Tokens::spaceP16 * s,
          .gap = Tokens::spaceP8 * s,
          .radius = kRowHeight * 0.5F * s,
          .onClick = [this, i] {
            const bool same = m_tools.tab == kTabs[i] && !m_tools.allFonts;
            m_host.listener.showTab(same ? std::nullopt : std::optional(kTabs[i]));
          },
          .configure = [](Button& button) {
            if (button.label() != nullptr) {
              button.label()->setFontWeight(FontWeight::SemiBold);
            }
          },
      }));
    }
    m_tray->addChild(std::move(row));
  }

  void EditorChrome::dropContent(Node*& content) {
    if (content == nullptr) {
      return;
    }
    const bool before = std::exchange(m_syncing, true);
    const std::unique_ptr<Node> gone = m_tray->removeChild(content);
    m_host.dispatcher.forgetDetached();
    m_syncing = before;
    content = nullptr;
    m_lookFronts.clear();
    m_lookFront.reset();
    m_lookDepth.reset();
    m_pictures.clear();
    m_scroll = nullptr;
    m_choices.clear();
    m_choiceNames.clear();
    m_rowChips.clear();
    m_widgetStrip = nullptr;
    m_stills.clear();
    m_search = nullptr;
    m_blur = m_dim = nullptr;
  }

  std::unique_ptr<Node> EditorChrome::clockSample(
      Renderer& renderer, const ClockSample& sample, float width, float height, float size, const Swatch* ink
  ) const {
    auto box = ui::node({});
    box->setSize(width, height);
    box->setHitTestVisible(false);
    if (sample.lines.empty()) {
      auto glyph = ui::glyph({
          .glyph = sample.glyph, .glyphSize = size, .color = colorSpecFromRole(ColorRole::Label1)
      });
      glyph->measure(renderer);
      glyph->setPosition(std::round((width - glyph->width()) * 0.5F), std::round((height - glyph->height()) * 0.5F));
      box->addChild(std::move(glyph));
      return box;
    }
    const auto count = static_cast<float>(sample.lines.size());
    std::vector<std::unique_ptr<Label>> lines;
    float font = size / count;
    // The widest line at `font`, then once more at the size that fits.
    for (int pass = 0; pass < 2; ++pass) {
      lines.clear();
      float widest = 0.0F;
      for (const std::string& text : sample.lines) {
        auto label = ui::label({
            .text = text, .fontSize = font, .fontWeight = static_cast<FontWeight>(sample.weight),
            .fontFamily = sample.family, .maxLines = 1
        });
        if (ink != nullptr) {
          label->setColor(ink->from);
        } else {
          label->setColor(colorSpecFromRole(ColorRole::Label1));
        }
        label->setVariations(sample.variations);
        label->setTracking(sample.tracking);
        label->setStroke(sample.stroke);
        label->measure(renderer);
        widest = std::max(widest, label->width());
        lines.push_back(std::move(label));
      }
      if (widest <= width || widest <= 0.0F) {
        break;
      }
      font *= width / widest;
    }
    const float step = font * (count > 1.0F ? 0.92F : 1.0F);
    float y = (height - step * count) * 0.5F;
    for (std::unique_ptr<Label>& line : lines) {
      line->setPosition(
          std::round((width - line->width()) * 0.5F), std::round(y + (step - line->height()) * 0.5F)
      );
      y += step;
      box->addChild(std::move(line));
    }
    return box;
  }

  std::unique_ptr<Flex> EditorChrome::labelledSlider(
      const std::string& name, const Range& range, std::function<void(float)> changed, Slider*& out, float width
  ) {
    const float s = m_scale;
    auto slider = ui::slider({
        .out = &out,
        .minValue = range.min,
        .maxValue = range.max,
        .step = 0.0,
        .value = range.value,
        .trackHeight = Style::sliderTrackHeight * s,
        .thumbSize = Style::sliderThumbSize * s,
        .controlHeight = Tokens::spaceP24 * s,
        .width = width,
        .height = Tokens::spaceP24 * s,
        .onValueChanged = [this, changed = std::move(changed)](double value) {
          if (!m_syncing) {
            changed(static_cast<float>(value));
          }
        },
        .onDragEnd = [this] {
          if (!m_syncing) {
            m_host.listener.settled();
          }
        },
    });
    slider->accessibleState().name = name;
    return ui::column(
        {.align = FlexAlign::Stretch, .gap = Tokens::spaceP2 * s},
        ui::label({
            .text = name,
            .fontSize = Tokens::typeFootnote.size * s,
            .fontWeight = FontWeight::SemiBold,
            .color = colorSpecFromRole(ColorRole::Label2),
            .maxLines = 1,
        }),
        std::move(slider)
    );
  }

  void EditorChrome::rebuildPictures(Renderer& renderer) {
    dropContent(m_content);
    m_content = m_tray->addChild(ui::node({}));
    m_builtPictures = builtFrom(m_tools.pictures);
    const float s = m_scale;
    const PictureTools& tools = m_tools.pictures;
    const float add = kAddWidth * s;
    const float stripWidth = std::max(0.0F, m_body.w - add - kTileGap * s);
    auto scroll = ui::scrollView({
        .out = &m_scroll,
        .contentScale = s,
        .orientation = ScrollOrientation::Horizontal,
        .scrollbarVisible = false,
        .viewportPaddingH = 0.0F,
        .viewportPaddingV = 0.0F,
        .onScrollChanged = [this](float) { m_host.relayout(); },
    });
    scroll->setSize(stripWidth, m_body.h);
    Flex* tiles = scroll->content();
    tiles->setDirection(FlexDirection::Horizontal);
    tiles->setAlign(FlexAlign::Start);
    tiles->setGap(kTileGap * s);
    const float radius = Style::scaledRadius(Tokens::radiusR16, s);
    float x = 0.0F;
    for (std::size_t i = 0; i < tools.tiles.size(); ++i) {
      const PictureTile& tile = tools.tiles[i];
      auto node = std::make_unique<PictureNode>();
      auto button = ui::button({
          .out = &node->button,
          .customPalette = choicePalette(false, quiet()),
          .tooltip = tile.name,
          .padding = 0.0F,
          .radius = radius,
          .width = kTileWidth * s,
          .height = kTileHeight * s,
          .onClick = [this, i] { m_host.listener.pickPicture(i); },
          .configure = [&](Button& each) {
            each.setMinWidth(kTileWidth * s);
            each.setMinHeight(kTileHeight * s);
            each.setFocusRingInset(true);
            each.setAccessible({
                .role = AccessibleRole::RadioButton,
                .name = tile.name,
                .checked = static_cast<int>(i) == tools.picked,
                .actionName = "press",
            });
          },
      });
      if (tile.kind == PictureTile::Kind::Colour) {
        auto fill = ui::box({.radius = radius});
        fill->setFill(tile.colour);
        fill->setSize(kTileWidth * s, kTileHeight * s);
        over(*button, std::move(fill), 0.0F, 0.0F);
      } else {
        auto image = std::make_unique<Image>();
        image->setFit(ImageFit::Cover);
        image->setRadius(radius);
        image->setAsyncReadyCallback([this] { m_host.redraw(); });
        node->image = over(*button, std::move(image), 0.0F, 0.0F);
        node->source = tile.image;
      }
      const std::string badge = tile.kind == PictureTile::Kind::Live ? i18n::tr("editor.pictures.live-badge")
          : tile.kind == PictureTile::Kind::OtherSide                ? tile.name
                                                                     : std::string{};
      if (!badge.empty()) {
        auto text = ui::label({
            .text = badge,
            .fontSize = Tokens::typeCaption.size * s,
            .fontWeight = FontWeight::SemiBold,
            .maxWidth = (kTileWidth - 32.0F) * s,
            .maxLines = 1,
        });
        // On its own dark ground over any picture, whatever ink the glass has.
        text->setColor(rgba(1.0F, 1.0F, 1.0F, 1.0F));
        text->measure(renderer);
        const float height = Tokens::spaceP20 * s;
        const float width = text->width() + Tokens::spaceP16 * s;
        const float y = (kTileHeight - 8.0F) * s - height;
        auto ground = ui::box({.radius = height * 0.5F});
        ground->setFill(rgba(0.0F, 0.0F, 0.0F, 0.6F));
        ground->setSize(width, height);
        over(*button, std::move(ground), Tokens::spaceP8 * s, y);
        const float textY = y + (height - text->height()) * 0.5F;
        over(*button, std::move(text), Tokens::spaceP16 * s, std::round(textY));
      }
      node->x = x;
      x += (kTileWidth + kTileGap) * s;
      m_pictures.push_back(std::move(node));
      tiles->addChild(std::move(button));
    }
    m_content->addChild(std::move(scroll));
    if (tools.tiles.empty() && !tools.empty.empty()) {
      auto none = ui::label({
          .text = tools.empty,
          .fontSize = Tokens::typeBody.size * s,
          .color = colorSpecFromRole(ColorRole::Label2),
          .maxWidth = stripWidth,
      });
      none->measure(renderer);
      none->setPosition(
          std::round((stripWidth - none->width()) * 0.5F), std::round((kTileHeight * s - none->height()) * 0.5F)
      );
      m_content->addChild(std::move(none));
    }

    Button* adding = nullptr;
    auto addTile = ui::button({
        .out = &adding,
        .name = i18n::tr("editor.pictures.add"),
        .customPalette = choicePalette(false, quiet()),
        .padding = 0.0F,
        .radius = radius,
        .onClick = [this] { m_host.listener.addPicture(); },
    });
    adding->setSize(add, kTileHeight * s);
    adding->setMinWidth(add);
    adding->setMinHeight(kTileHeight * s);
    adding->setBorderDash(Tokens::spaceP4 * s, Tokens::spaceP4 * s);
    auto plus = ui::glyph({
        .glyph = "photo-plus", .glyphSize = Tokens::spaceP24 * s, .color = colorSpecFromRole(ColorRole::Label1)
    });
    plus->measure(renderer);
    const float plusX = std::round((add - plus->width()) * 0.5F);
    over(*adding, std::move(plus), plusX, std::round(24.0F * s));
    const auto line = [&](const char* text, float y, bool main) {
      auto label = ui::label({
          .text = i18n::tr(text),
          .fontSize = (main ? Tokens::typeBody.size : Tokens::typeFootnote.size) * s,
          .fontWeight = main ? FontWeight::SemiBold : FontWeight::Normal,
          .color = colorSpecFromRole(main ? ColorRole::Label1 : ColorRole::Label2),
          .maxWidth = add - Tokens::spaceP16 * s,
          .maxLines = 1,
      });
      label->measure(renderer);
      const float at = std::round((add - label->width()) * 0.5F);
      over(*adding, std::move(label), at, std::round(y * s));
    };
    line("editor.pictures.add", 56.0F, true);
    line("editor.pictures.drop", 76.0F, false);
    addTile->setPosition(m_body.w - add, 0.0F);
    m_content->addChild(std::move(addTile));
    adding->layout(renderer);

    // The row beside the tabs, from its end.
    auto row = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .gap = Tokens::spaceP12 * s});
    if (tools.filters.size() > 1) {
      auto filter = ui::select({
          .options = tools.filters,
          .selectedIndex = static_cast<std::size_t>(std::max(0, tools.filter)),
          .fontSize = Tokens::typeBody.size * s,
          .controlHeight = Tokens::spaceP32 * s,
          .actions = {i18n::tr("editor.pictures.folder")},
          .onAction = [this](std::size_t) { m_host.listener.choosePictureFolder(); },
          .width = kFilterWidth * s,
          .onSelectionChanged = [this](std::size_t index, std::string_view) {
            if (!m_syncing) {
              m_host.listener.filterPictures(index);
            }
          },
      });
      row->addChild(std::move(filter));
    }
    if (!tools.scope.empty()) {
      auto scope = chip({.glyph = "device-desktop", .name = tools.scope}, [this] {
        m_host.listener.switchPictureScope();
      });
      m_rowChips.push_back(scope.get());
      row->addChild(std::move(scope));
    }
    // On a narrow screen the sliders take what the filter and their names leave.
    const float sliders = (tools.blur.has_value() ? 1.0F : 0.0F) + (tools.dim.has_value() ? 1.0F : 0.0F);
    const float sliderW = std::clamp(
        (m_row.w - kFilterWidth * s) / std::max(1.0F, sliders) - kSliderName * s, kSliderLeast * s, kSliderWidth * s
    );
    const auto inlineSlider = [&](const char* key, float value, float max, Slider*& out, auto changed) {
      const std::string name = i18n::tr(key);
      auto slider = ui::slider({
          .out = &out,
          .minValue = 0.0,
          .maxValue = max,
          .step = 0.0,
          .value = value,
          .trackHeight = Style::sliderTrackHeight * s,
          .thumbSize = Style::sliderThumbSize * s,
          .controlHeight = Tokens::spaceP24 * s,
          .width = sliderW,
          .height = Tokens::spaceP24 * s,
          .onValueChanged = [this, changed](double next) {
            if (!m_syncing) {
              changed(static_cast<float>(next));
            }
          },
          .onDragEnd = [this] {
            if (!m_syncing) {
              m_host.listener.settled();
            }
          },
      });
      slider->accessibleState().name = name;
      row->addChild(ui::row(
          {.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s},
          ui::label({
              .text = name,
              .fontSize = Tokens::typeFootnote.size * s,
              .fontWeight = FontWeight::SemiBold,
              .color = colorSpecFromRole(ColorRole::Label2),
              .maxLines = 1,
          }),
          std::move(slider)
      ));
    };
    if (tools.blur.has_value()) {
      inlineSlider("editor.pictures.blur", *tools.blur, 1.0F, m_blur, [this](float v) {
        m_host.listener.setBlur(v);
      });
    }
    if (tools.dim.has_value()) {
      inlineSlider("editor.pictures.dim", *tools.dim, 1.0F, m_dim, [this](float v) { m_host.listener.setDim(v); });
    }
    row->setSize(m_row.w, m_row.h);
    row->setPosition(m_row.x - m_body.x, m_row.y - m_body.y);
    row->layout(renderer);
    m_content->addChild(std::move(row));

    if (tools.picked >= 0 && static_cast<std::size_t>(tools.picked) < m_pictures.size()) {
      // The picked one in view, with one before it.
      m_scroll->requestScrollToOffset(
          std::max(0.0F, m_pictures[static_cast<std::size_t>(tools.picked)]->x - (kTileWidth + kTileGap) * s)
      );
    }
  }

  void EditorChrome::loadPictures(Renderer& renderer) {
    if (m_scroll == nullptr) {
      return;
    }
    // One screenful beyond what shows on both sides.
    const float from = m_scroll->scrollOffset() - m_scroll->width();
    const float to = m_scroll->scrollOffset() + 2.0F * m_scroll->width();
    const float w = kTileWidth * m_scale;
    for (const std::unique_ptr<PictureNode>& tile : m_pictures) {
      if (tile->image == nullptr || tile->asked || tile->source.empty() || tile->x + w < from || tile->x > to) {
        continue;
      }
      tile->asked = true;
      tile->image->setFrameSize(w, kTileHeight * m_scale);
      tile->image->setSize(w, kTileHeight * m_scale);
      tile->image->load(renderer, tile->source, {.targetSize = static_cast<int>(w * 2.0F)});
      tile->image->layout(renderer);
    }
  }

  float EditorChrome::lookWidth() const noexcept {
    return m_tools.looks.aspect > 0.0F ? std::round(kTileHeight * m_scale * m_tools.looks.aspect) : kTileWidth * m_scale;
  }

  // A small screen: the picture, the clock, what stands in front of it, then the widgets.
  std::unique_ptr<Node> EditorChrome::lookTile(Renderer& renderer, std::size_t index, float w, float h) {
    const float s = m_scale;
    const LookTools& tools = m_tools.looks;
    const LookTile& look = tools.tiles[index];
    const float radius = Style::scaledRadius(Tokens::radiusR16, s);
    auto tile = ui::node({});
    tile->setSize(w, h);
    tile->setHitTestVisible(false);
    tile->setClipChildren(true);
    const std::string& source = look.picture ? *look.picture : tools.picture;
    const auto addPicture = [&] {
      auto image = std::make_unique<Image>();
      image->setFit(ImageFit::Cover);
      image->setRadius(radius);
      image->setAsyncReadyCallback([this] { m_host.redraw(); });
      Image* picture = over(*tile, std::move(image), 0.0F, 0.0F);
      picture->setFrameSize(w, h);
      picture->setSize(w, h);
      picture->load(renderer, source, {.targetSize = static_cast<int>(w * 2.0F)});
      picture->layout(renderer);
      return picture;
    };
    if (source.empty() || source.starts_with("color:")) {
      Color plain = tools.plain;
      if (!source.empty()) {
        (void)tryParseHexColor(std::string_view(source).substr(6), plain);
      }
      auto fill = ui::box({.radius = radius});
      fill->setFill(plain);
      fill->setSize(w, h);
      over(*tile, std::move(fill), 0.0F, 0.0F);
    } else {
      addPicture();
    }
    if (!look.clock.lines.empty() || !look.clock.glyph.empty()) {
      const float size = look.size * h;
      const float room = w * 0.94F;
      auto clock = clockSample(renderer, look.clock, room, size, size, &look.ink);
      clock->setOpacity(look.opacity);
      over(*tile, std::move(clock), std::round(w * look.middle - room * 0.5F), std::round(look.top * h));
      // The date over the time, as a line.
      const float dateW = w * 0.2F;
      const float dateH = std::max(2.0F, 2.0F * s);
      auto date = ui::box({.radius = dateH * 0.5F});
      date->setFill(rgba(1.0F, 1.0F, 1.0F, 0.85F));
      date->setSize(dateW, dateH);
      over(*tile, std::move(date), w * look.middle - dateW * 0.5F, std::round(std::max(0.03F, look.top) * h - 4.0F * s));
      if (look.behind && !look.picture && !tools.backdrop.wallpaper.empty()) {
        m_lookFronts.push_back(addPicture());
      }
    }
    for (const LookWidget& widget : look.widgets) {
      const TileStill& still = widget.still;
      if (!still.texture) {
        continue;
      }
      const float x = std::round(w * widget.x - still.width * 0.5F);
      const float y = std::round(h * widget.y - still.height * 0.5F);
      if (still.radius > 0.0F) {
        auto ground = ui::box({.radius = still.radius});
        ground->setFill(rgbaHex(Tokens::componentLockGlass));
        ground->setSize(still.ground.w, still.ground.h);
        over(*tile, std::move(ground), x + still.ground.x, y + still.ground.y);
      }
      auto image = std::make_unique<ImageNode>();
      image->setTextureId(still.texture);
      image->setPremultiplied(true);
      image->setUvRect({0.0F, 1.0F, 1.0F, -1.0F}); // a still's rows start at the bottom
      image->setFrameSize(still.width, still.height);
      over(*tile, std::move(image), x, y);
    }
    return tile;
  }

  void EditorChrome::syncLookFronts(Renderer& renderer) {
    const ClockBackdrop& backdrop = m_tools.looks.backdrop;
    std::shared_ptr<const TextureHandle> front;
    if (!m_lookFronts.empty()) {
      if (m_lookDepth == nullptr) {
        m_lookDepth = std::make_unique<ClockDepth>(WallpaperDepth::defaultCacheDir());
        m_lookDepth->setOnReady([this] { m_host.relayout(); });
      }
      front = m_lookDepth->screenFront(renderer.textureManager(), backdrop, {});
    }
    const TextureId texture = front != nullptr ? front->id : TextureId{};
    for (Image* picture : m_lookFronts) {
      picture->setVisible(texture.valid());
      picture->setShownBy(texture);
    }
    m_lookFront = std::move(front);
    if (m_lookFronts.empty()) {
      m_lookDepth.reset();
    }
  }

  void EditorChrome::rebuildLooks(Renderer& renderer) {
    m_builtLooks = builtFrom(m_tools.looks);
    const float s = m_scale;
    const LookTools& tools = m_tools.looks;
    const float radius = Style::scaledRadius(Tokens::radiusR16, s);
    const float w = lookWidth();
    const float h = kTileHeight * s;
    const float at = m_scroll != nullptr ? m_scroll->scrollOffset() : 0.0F;
    const bool again = m_scroll != nullptr && m_contentTab == Tab::Looks && !m_contentFonts;
    dropContent(m_content);
    m_content = m_tray->addChild(ui::node({}));
    auto scroll = ui::scrollView({
        .out = &m_scroll,
        .contentScale = s,
        .orientation = ScrollOrientation::Horizontal,
        .scrollbarVisible = false,
        .viewportPaddingH = 0.0F,
        .viewportPaddingV = 0.0F,
    });
    scroll->setSize(m_body.w, m_body.h);
    Flex* tiles = scroll->content();
    tiles->setDirection(FlexDirection::Horizontal);
    tiles->setAlign(FlexAlign::Start);
    const auto count = static_cast<float>(tools.tiles.size() + (tools.keeps ? 1 : 0));
    const float room = count > 1.0F ? (m_body.w - count * w) / (count - 1.0F) : 0.0F;
    const float gap = std::clamp(room, kTileGap * s, kTileGapMost * s);
    tiles->setGap(gap);
    const auto named = [&](std::unique_ptr<Node> tile, const std::string& text, Label** out) {
      tiles->addChild(ui::column(
          {.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s}, std::move(tile),
          ui::label({
              .out = out,
              .text = text,
              .fontSize = Tokens::typeFootnote.size * s,
              .fontWeight = FontWeight::SemiBold,
              .maxWidth = w,
              .maxLines = 1,
          })
      ));
    };
    if (tools.keeps) {
      auto keep = ui::button({
          .enabled = tools.canKeep,
          .customPalette = choicePalette(false, quiet()),
          .padding = 0.0F,
          .radius = radius,
          .onClick = [this] { m_host.listener.keepLook(); },
      });
      keep->setMinWidth(w);
      keep->setMinHeight(h);
      keep->setFocusRingInset(true);
      const std::string name = i18n::tr("editor.looks.keep");
      keep->setAccessible({.role = AccessibleRole::Button, .name = name, .actionName = "press"});
      const ColorSpec ink = colorSpecFromRole(tools.canKeep ? ColorRole::Label1 : ColorRole::Label3);
      auto words = ui::column(
          {.align = FlexAlign::Center, .justify = FlexJustify::Center, .gap = Tokens::spaceP4 * s},
          ui::glyph({.glyph = "plus", .glyphSize = Tokens::spaceP24 * s, .color = ink}),
          ui::label({
              .text = name,
              .fontSize = Tokens::typeFootnote.size * s,
              .fontWeight = FontWeight::SemiBold,
              .color = ink,
              .maxWidth = w - Tokens::spaceP16 * s,
              .maxLines = 1,
          })
      );
      words->setSize(w, h);
      words->layout(renderer);
      over(*keep, std::move(words), 0.0F, 0.0F);
      tiles->addChild(std::move(keep));
    }
    for (std::size_t i = 0; i < tools.tiles.size(); ++i) {
      const LookTile& look = tools.tiles[i];
      if (look.apart) {
        auto line = ui::box({});
        line->setFill(colorSpecFromRole(ColorRole::Separator));
        line->setSize(std::max(1.0F, std::round(s)), h);
        tiles->addChild(std::move(line));
      }
      const bool on = static_cast<int>(i) == tools.picked;
      Button* button = nullptr;
      auto tile = ui::button({
          .out = &button,
          .customPalette = choicePalette(false, quiet()),
          .padding = 0.0F,
          .radius = radius,
          .onClick = [this, i] { m_host.listener.pickLook(i); },
      });
      button->setMinWidth(w);
      button->setMinHeight(h);
      button->setFocusRingInset(true);
      button->setAccessible({
          .role = AccessibleRole::RadioButton, .name = look.name, .checked = on, .actionName = "press"
      });
      over(*button, lookTile(renderer, i, w, h), 0.0F, 0.0F);
      m_choices.push_back(button);
      std::unique_ptr<Node> whole = std::move(tile);
      if (look.removable) {
        // Beside the tile, not in it: a button within a button cannot be reached by the keyboard.
        auto both = ui::node({});
        both->setSize(w, h);
        button->setSize(w, h);
        button->layout(renderer);
        both->addChild(std::move(whole));
        const float side = Tokens::spaceP24 * s;
        Button* remove = nullptr;
        auto cross = ui::button({
            .out = &remove,
            .glyph = "x",
            .glyphSize = Tokens::sizeSymbolInline * s,
            .customPalette = choicePalette(true, quiet()),
            .padding = 0.0F,
            .radius = side * 0.5F,
            .onClick = [this, i] { m_host.listener.removeLook(i); },
        });
        cross->setMinWidth(side);
        cross->setMinHeight(side);
        cross->setSize(side, side);
        cross->setAccessible(
            {.role = AccessibleRole::Button, .name = i18n::tr("editor.looks.remove-named", "name", look.name),
             .actionName = "press"}
        );
        cross->layout(renderer);
        cross->setPosition(w - side - Tokens::spaceP4 * s, Tokens::spaceP4 * s);
        both->addChild(std::move(cross));
        whole = std::move(both);
      }
      Label* name = nullptr;
      named(std::move(whole), look.name, &name);
      m_choiceNames.push_back(name);
    }
    m_content->addChild(std::move(scroll));
    float to = again ? at : 0.0F;
    if (tools.picked >= 0) {
      // The one in use in view, with one before it where the strip opens.
      const auto picked = static_cast<std::size_t>(tools.picked);
      const auto lines = static_cast<float>(
          std::ranges::count(tools.tiles.begin(), tools.tiles.begin() + tools.picked + 1, true, &LookTile::apart)
      );
      const float x = static_cast<float>(picked + (tools.keeps ? 1 : 0)) * (w + gap)
          + lines * (std::max(1.0F, std::round(s)) + gap);
      to = again ? std::clamp(at, std::min(x, x + w - m_body.w), x) : std::max(0.0F, x - w - gap);
    }
    m_scroll->requestScrollToOffset(std::max(0.0F, to));
    m_choiceShown = tools.picked;

    auto row = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .gap = Tokens::spaceP8 * s});
    for (std::size_t i = 0; i < tools.chips.size(); ++i) {
      row->addChild(chip(tools.chips[i], [this, i] { m_host.listener.pressLookChip(i); }));
    }
    row->setSize(m_row.w, m_row.h);
    row->setPosition(m_row.x - m_body.x, m_row.y - m_body.y);
    row->layout(renderer);
    m_content->addChild(std::move(row));
  }

  void EditorChrome::rebuildWidgets(Renderer& renderer) {
    dropContent(m_content);
    m_content = m_tray->addChild(ui::node({}));
    rebuildWidgetTiles(renderer);
    const float s = m_scale;
    const WidgetTools& tools = m_builtWidgets;
    const float gap = Tokens::spaceP8 * s;
    // As the desktop's own row: the search, the categories in the room that is left, then the buttons.
    auto buttons = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .gap = gap});
    for (std::size_t i = 0; i < tools.chips.size(); ++i) {
      buttons->addChild(chip(tools.chips[i], [this, i] { m_host.listener.pressWidgetChip(i); }));
    }
    const float buttonsW = tools.chips.empty() ? 0.0F : std::ceil(buttons->measure(renderer, {}).width);
    const float rowX = m_row.x - m_body.x;
    const float rowY = m_row.y - m_body.y;
    buttons->setSize(buttonsW, m_row.h);
    buttons->setPosition(rowX + m_row.w - buttonsW, rowY);
    m_content->addChild(std::move(buttons));
    if (tools.filters.empty()) {
      return;
    }
    const float searchW = std::min(Tokens::componentDesktopEditSearchWidth * s, m_row.w * 0.4F);
    const float searchH = Tokens::componentDesktopEditButtonHeight * s;
    const float searchY = std::round(rowY + (m_row.h - searchH) * 0.5F);
    auto ground = ui::box({.radius = searchH * 0.5F});
    ground->setFill(quiet());
    ground->setSize(searchW, searchH);
    ground->setPosition(rowX, searchY);
    ground->setHitTestVisible(false);
    m_content->addChild(std::move(ground));
    const float inset = Tokens::spaceP12 * s;
    auto glass = ui::glyph({
        .glyph = "search", .glyphSize = Tokens::spaceP16 * s, .color = colorSpecFromRole(ColorRole::Label2)
    });
    glass->measure(renderer);
    const bool rtl = Style::rtl();
    glass->setPosition(
        rtl ? rowX + searchW - inset - glass->width() : rowX + inset,
        std::round(searchY + (searchH - glass->height()) * 0.5F)
    );
    glass->setHitTestVisible(false);
    m_content->addChild(std::move(glass));
    const float lead = inset + (Tokens::spaceP16 + Tokens::spaceP4) * s;
    auto search = ui::input({
        .out = &m_search,
        .value = m_tools.widgets->query,
        .placeholder = i18n::tr("desktop-widgets.edit.search"),
        .fontSize = Tokens::typeBody.size * s,
        .controlHeight = searchH,
        .horizontalPadding = Tokens::spaceP4 * s,
        .frameVisible = false,
        .onChange = [this](const std::string& text) {
          if (!m_syncing) {
            m_host.listener.searchWidgets(text);
          }
        },
    });
    search->setSize(searchW - lead - inset, searchH);
    search->setPosition(rowX + (rtl ? inset : lead), searchY);
    m_content->addChild(std::move(search));
    auto filters = ui::scrollView({
        .contentScale = s,
        .orientation = ScrollOrientation::Horizontal,
        .scrollbarVisible = false,
        .viewportPaddingH = 0.0F,
        .viewportPaddingV = 0.0F,
    });
    Flex* names = filters->content();
    names->setDirection(FlexDirection::Horizontal);
    names->setAlign(FlexAlign::Center);
    names->setGap(Tokens::componentDesktopEditChipGap * s);
    for (std::size_t i = 0; i < tools.filters.size(); ++i) {
      auto filter = chip({.name = tools.filters[i]}, [this, i] { m_host.listener.filterWidgets(i); });
      filter->setAccessible({
          .role = AccessibleRole::RadioButton, .name = tools.filters[i], .checked = false, .actionName = "press"
      });
      m_rowChips.push_back(filter.get());
      names->addChild(std::move(filter));
    }
    const float filtersX = rowX + searchW + Tokens::spaceP12 * s;
    const float filtersH = Tokens::spaceP32 * s;
    filters->setSize(std::max(0.0F, rowX + m_row.w - buttonsW - gap - filtersX), filtersH);
    filters->setPosition(filtersX, std::round(rowY + (m_row.h - filtersH) * 0.5F));
    m_content->addChild(std::move(filters));
  }

  void EditorChrome::rebuildWidgetTiles(Renderer& renderer) {
    const bool sameRow = m_widgetStrip != nullptr && m_tools.widgets->query == m_builtWidgets.query
        && m_tools.widgets->filter == m_builtWidgets.filter;
    const float offset = sameRow && m_scroll != nullptr ? m_scroll->scrollOffset() : 0.0F;
    if (m_widgetStrip != nullptr) {
      const std::unique_ptr<Node> gone = m_content->removeChild(m_widgetStrip);
      m_host.dispatcher.forgetDetached();
      m_widgetStrip = nullptr;
    }
    m_stills.clear();
    m_builtWidgets = m_tools.widgets.value_or(WidgetTools{});
    const float s = m_scale;
    const WidgetTools& tools = m_builtWidgets;
    const float radius = Style::scaledRadius(Tokens::radiusR20, s);
    m_widgetStrip = m_content->addChild(ui::node({}));
    m_widgetStrip->setSize(m_body.w, m_body.h);
    if (tools.tiles.empty() && !tools.empty.empty()) {
      m_scroll = nullptr;
      auto none = ui::label({
          .text = tools.empty,
          .fontSize = Tokens::typeBody.size * s,
          .color = colorSpecFromRole(ColorRole::Label2),
          .maxWidth = m_body.w,
      });
      none->measure(renderer);
      none->setPosition(
          std::round((m_body.w - none->width()) * 0.5F), std::round((kTileHeight * s - none->height()) * 0.5F)
      );
      m_widgetStrip->addChild(std::move(none));
      return;
    }
    auto scroll = ui::scrollView({
        .out = &m_scroll,
        .contentScale = s,
        .orientation = ScrollOrientation::Horizontal,
        .scrollbarVisible = false,
        .viewportPaddingH = 0.0F,
        .viewportPaddingV = 0.0F,
        // The glass under the tiles goes along.
        .onScrollChanged = [this](float) { m_host.relayout(); },
    });
    scroll->setSize(m_body.w, m_body.h);
    Flex* tiles = scroll->content();
    tiles->setDirection(FlexDirection::Horizontal);
    tiles->setAlign(FlexAlign::Start);
    tiles->setGap(Tokens::componentDesktopEditPreviewGap * s);
    const float h = Tokens::componentDesktopEditPreviewHeight * s;
    for (std::size_t i = 0; i < tools.tiles.size(); ++i) {
      const WidgetTile& widget = tools.tiles[i];
      const float w = widget.still.has_value() ? widget.still->width : kTileWidth * s;
      const bool pictured = widget.still.has_value() && widget.still->texture;
      Button* button = nullptr;
      auto tile = ui::button({
          .out = &button,
          .customPalette = choicePalette(widget.on, pictured ? clearColorSpec() : quiet()),
          .padding = 0.0F,
          .radius = radius,
          .onClick = [this, i] { m_host.listener.pickWidget(i); },
      });
      button->setMinWidth(w);
      button->setMinHeight(h);
      button->setFocusRingInset(true);
      const std::string name = widget.choice ? widget.name : i18n::tr("desktop-widgets.edit.add", "name", widget.name);
      button->setAccessible({
          .role = widget.choice ? AccessibleRole::CheckBox : AccessibleRole::Button,
          .name = name,
          .checked = widget.on,
          .actionName = "press",
      });
      if (pictured) {
        auto image = std::make_unique<ImageNode>();
        image->setTextureId(widget.still->texture);
        image->setPremultiplied(true);
        image->setUvRect({0.0F, 1.0F, 1.0F, -1.0F}); // a still's rows start at the bottom
        image->setFrameSize(widget.still->width, widget.still->height);
        over(*button, std::move(image), 0.0F, 0.0F);
        if (widget.still->radius > 0.0F) {
          m_stills.emplace_back(button, *widget.still);
        }
      } else if (!widget.glyph.empty()) {
        auto symbol = ui::glyph({
            .glyph = widget.glyph,
            .glyphSize = Tokens::spaceP32 * s,
            .color = colorSpecFromRole(widget.on ? ColorRole::SolidRegular : ColorRole::Label1),
        });
        symbol->measure(renderer);
        const float glyphX = std::round((w - symbol->width()) * 0.5F);
        const float glyphY = std::round((h - symbol->height()) * 0.5F);
        over(*button, std::move(symbol), glyphX, glyphY);
      }
      auto value = ui::label({
          .text = widget.value,
          .fontSize = Tokens::typeTitle3.size * s,
          .fontWeight = FontWeight::SemiBold,
          .color = colorSpecFromRole(widget.on ? ColorRole::SolidRegular : ColorRole::Label1),
          .maxWidth = w - Tokens::spaceP24 * s,
          .maxLines = 1,
      });
      value->measure(renderer);
      const float x = std::round((w - value->width()) * 0.5F);
      const float y = std::round((h - value->height()) * 0.5F);
      over(*button, std::move(value), x, y);
      tiles->addChild(ui::column(
          {.align = FlexAlign::Center, .gap = Tokens::componentDesktopEditCaptionGap * s}, std::move(tile),
          ui::label({
              .text = widget.name,
              .fontSize = Tokens::typeFootnote.size * s,
              .color = colorSpecFromRole(ColorRole::Label2),
              .maxWidth = w,
              .maxLines = 1,
          })
      ));
    }
    if (offset > 0.0F) {
      scroll->requestScrollToOffset(offset);
    }
    m_widgetStrip->addChild(std::move(scroll));
  }

  void EditorChrome::rebuildFonts(Renderer& renderer) {
    dropContent(m_content);
    m_content = m_tray->addChild(ui::node({}));
    m_builtFonts = m_tools.clock.all;
    const float s = m_scale;
    const float radius = Style::scaledRadius(Tokens::radiusR16, s);
    const float w = kAllTileWidth * s;
    const float h = kAllTileHeight * s;
    auto scroll = ui::scrollView({
        .out = &m_scroll,
        .contentScale = s,
        .viewportPaddingH = 0.0F,
        .viewportPaddingV = 0.0F,
    });
    scroll->setSize(m_body.w, m_body.h);
    Flex* rows = scroll->content();
    rows->setDirection(FlexDirection::Vertical);
    rows->setAlign(FlexAlign::Stretch);
    rows->setGap(Tokens::spaceP8 * s);
    const float gap = Tokens::spaceP8 * s;
    const auto columns = static_cast<std::size_t>(std::max(1.0F, std::floor((m_body.w - gap) / (w + gap))));
    Flex* row = nullptr;
    for (std::size_t i = 0; i < m_builtFonts.size(); ++i) {
      if (i % columns == 0) {
        row = static_cast<Flex*>(rows->addChild(ui::row({.align = FlexAlign::Start, .gap = gap})));
      }
      const ClockFont& font = m_builtFonts[i];
      Button* button = nullptr;
      auto tile = ui::button({
          .out = &button,
          .customPalette = choicePalette(false, quiet()),
          .padding = 0.0F,
          .radius = radius,
          .onClick = [this, i] { m_host.listener.pickFont(i, true); },
      });
      button->setMinWidth(w);
      button->setMinHeight(h);
      button->setFocusRingInset(true);
      auto sample = clockSample(renderer, font.sample, w - 24.0F * s, 40.0F * s, 34.0F * s, nullptr);
      sample->setParticipatesInLayout(false);
      sample->setPosition(12.0F * s, 18.0F * s);
      button->addChild(std::move(sample));
      auto name = ui::label({
          .text = font.name,
          .fontSize = Tokens::typeFootnote.size * s,
          .fontWeight = FontWeight::SemiBold,
          .maxWidth = w - 16.0F * s,
          .maxLines = 1,
      });
      name->measure(renderer);
      const float x = std::round((w - name->width()) * 0.5F);
      m_choiceNames.push_back(over(*button, std::move(name), x, std::round(h - 28.0F * s)));
      m_choices.push_back(button);
      row->addChild(std::move(tile));
    }
    m_content->addChild(std::move(scroll));
    if (m_tools.clock.allPicked >= 0 && static_cast<std::size_t>(m_tools.clock.allPicked) < m_choices.size()) {
      m_scroll->requestScrollIntoView(m_choices[static_cast<std::size_t>(m_tools.clock.allPicked)]);
    }
    auto back = chip({.glyph = "check", .name = i18n::tr("editor.clock.fonts-close")}, [this] {
      m_host.listener.showAllFonts(false);
    });
    auto bar = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End}, std::move(back));
    bar->setSize(m_row.w, m_row.h);
    bar->setPosition(m_row.x - m_body.x, m_row.y - m_body.y);
    bar->layout(renderer);
    m_content->addChild(std::move(bar));
  }

  void EditorChrome::rebuildCard(Renderer& renderer) {
    const float s = m_scale;
    const float offset = m_cardScroll != nullptr ? m_cardScroll->scrollOffset() : 0.0F;
    const auto focus = m_host.dispatcher.captureTabFocus();
    const bool hadFocus = focused();
    m_syncing = true;
    // The field of the words stays through all of it, with its caret.
    std::unique_ptr<Node> field;
    if (m_words != nullptr && m_tools.clock.words && m_wordsScale == s) {
      field = m_words->parent()->removeChild(m_words);
    } else {
      m_words = nullptr;
    }
    std::unique_ptr<Node> gone = m_cardScroll != nullptr ? m_card->removeChild(m_cardScroll) : nullptr;
    m_fonts.clear();
    m_toggles.clear();
    m_note = nullptr;
    m_colours.clear();
    m_materials = nullptr;
    m_pad = nullptr;
    m_sliders = {};
    m_builtClock = builtFrom(m_tools.clock);
    const ClockTools& clock = m_tools.clock;
    const float width = kCardWidth * s;
    const float pad = Tokens::spaceP16 * s;
    const float inner = width - 2.0F * pad;
    const float gap = Tokens::spaceP8 * s;

    auto scroll = ui::scrollView({
        .out = &m_cardScroll,
        .contentScale = s,
        .viewportPaddingH = pad,
        .viewportPaddingV = pad,
    });
    Flex* column = scroll->content();
    column->setDirection(FlexDirection::Vertical);
    column->setAlign(FlexAlign::Stretch);
    column->setGap(Tokens::spaceP12 * s);

    const auto heading = [&](const char* key) {
      return ui::label({
          .text = i18n::tr(key),
          .fontSize = Tokens::typeFootnote.size * s,
          .fontWeight = FontWeight::SemiBold,
          .color = colorSpecFromRole(ColorRole::Label2),
          .maxLines = 1,
          .flexGrow = 1.0F,
      });
    };

    if (clock.words) {
      column->addChild(ui::row(
          {.align = FlexAlign::Center, .gap = gap, .fillWidth = true}, heading("editor.text.words"),
          ui::button({
              .text = i18n::tr("editor.text.another"),
              .glyph = "plus",
              .fontSize = Tokens::typeFootnote.size * s,
              .glyphSize = Tokens::spaceP12 * s,
              .customPalette = choicePalette(false, clearColorSpec()),
              .minHeight = Tokens::spaceP20 * s,
              .paddingV = 0.0F,
              .paddingH = Tokens::spaceP8 * s,
              .radius = Tokens::spaceP12 * s,
              .onClick = [this] { m_host.listener.addText(); },
          })
      ));
      if (field == nullptr) {
        field = ui::input({
            .out = &m_words,
            .value = *clock.words,
            .placeholder = i18n::tr("editor.text.placeholder"),
            .fontSize = Tokens::typeBody.size * s,
            .surfaceOpacity = 0.35F,
            .height = kWordsHeight * s,
            .onChange = [this](const std::string& text) {
              if (!m_syncing && text != m_wordsShown) {
                m_wordsShown = text;
                m_host.listener.setWords(text);
              }
            },
            .onFocusLoss = [this] { m_host.listener.settled(); },
            .configure = [](Input& input) { input.setMultiline(true); },
        });
        m_wordsScale = s;
        m_wordsShown = *clock.words;
      }
      column->addChild(std::move(field));
    }

    auto fontHead = ui::row({.align = FlexAlign::Center, .gap = gap, .fillWidth = true}, heading("editor.clock.font"));
    if (clock.more) {
      fontHead->addChild(ui::button({
          .text = i18n::tr("editor.clock.all-fonts"),
          .glyph = "chevron-right",
          .fontSize = Tokens::typeFootnote.size * s,
          .glyphSize = Tokens::spaceP12 * s,
          .customPalette = choicePalette(false, clearColorSpec()),
          .minHeight = Tokens::spaceP20 * s,
          .paddingV = 0.0F,
          .paddingH = Tokens::spaceP8 * s,
          .radius = Tokens::spaceP12 * s,
          .onClick = [this] { m_host.listener.showAllFonts(true); },
          .configure = [](Button& button) { button.setGlyphTrailing(true); },
      }));
    }
    column->addChild(std::move(fontHead));

    const float tileW = (inner - gap * static_cast<float>(kFontColumns - 1)) / static_cast<float>(kFontColumns);
    const float tileH = kFontTile * s;
    Flex* fontRow = nullptr;
    for (std::size_t i = 0; i < clock.fonts.size(); ++i) {
      if (i % static_cast<std::size_t>(kFontColumns) == 0) {
        fontRow = static_cast<Flex*>(column->addChild(ui::row({.align = FlexAlign::Start, .gap = gap})));
      }
      const ClockFont& font = clock.fonts[i];
      Button* button = nullptr;
      auto tile = ui::button({
          .out = &button,
          .customPalette = choicePalette(false, quiet()),
          .tooltip = font.name,
          .padding = 0.0F,
          .radius = Style::scaledRadius(Tokens::radiusR12, s),
          .onClick = [this, i] { m_host.listener.pickFont(i, false); },
      });
      button->setMinWidth(tileW);
      button->setMinHeight(tileH);
      button->setAccessible({.role = AccessibleRole::RadioButton, .name = font.name, .actionName = "press"});
      auto sample = clockSample(renderer, font.sample, tileW - 16.0F * s, tileH, 24.0F * s, nullptr);
      sample->setParticipatesInLayout(false);
      sample->setPosition(8.0F * s, 0.0F);
      button->addChild(std::move(sample));
      m_fonts.push_back(button);
      fontRow->addChild(std::move(tile));
    }

    const Range& weight = clock.sliders[std::to_underlying(ClockSlider::Weight)];
    const Range& wide = clock.sliders[std::to_underlying(ClockSlider::Width)];
    // A font with one weight and one width has no shape to set.
    const bool shaped = weight.usable() || wide.usable();
    if (shaped) {
      column->addChild(heading("editor.clock.shape"));
    }
    const float padW = kPadWidth * s;
    auto shape = std::make_unique<ShapePad>();
    m_pad = shape.get();
    shape->setAccessible({.role = AccessibleRole::Slider, .name = i18n::tr("editor.clock.shape")});
    shape->setAxes(wide.usable(), weight.usable());
    shape->setNames(
        weight.usable() ? i18n::tr("editor.clock.heavy") : std::string{},
        weight.usable() ? i18n::tr("editor.clock.thin") : std::string{}
    );
    shape->setEnabled(weight.usable() || wide.usable());
    shape->arrange(renderer, padW, kPadHeight * s, s);
    shape->setOnChange([this](float x, float y) {
      const Range& w = m_tools.clock.sliders[std::to_underlying(ClockSlider::Weight)];
      const Range& across = m_tools.clock.sliders[std::to_underlying(ClockSlider::Width)];
      m_host.listener.setClockShape(mix(w.min, w.max, y), mix(across.min, across.max, x));
    });
    shape->setOnSettled([this] { m_host.listener.settled(); });
    const float sideW = shaped ? inner - padW - pad : inner;
    auto side = ui::column({.align = FlexAlign::Stretch, .gap = gap, .width = sideW});
    side->setMinWidth(sideW);
    const auto slider = [&](Flex& into, ClockSlider which, float w) {
      const std::size_t at = std::to_underlying(which);
      if (clock.sliders[at].usable()) {
        into.addChild(labelledSlider(
            i18n::tr(kSliderNames[at]), clock.sliders[at],
            [this, which](float value) { m_host.listener.setClockSlider(which, value); }, m_sliders[at], w
        ));
      }
    };
    slider(*side, ClockSlider::Size, sideW);
    slider(*side, ClockSlider::Round, sideW);
    slider(*side, ClockSlider::Slant, sideW);
    slider(*side, ClockSlider::Spacing, sideW);
    slider(*side, ClockSlider::Tilt, sideW);
    if (shaped) {
      column->addChild(ui::row({.align = FlexAlign::Start, .gap = pad}, std::move(shape), std::move(side)));
    } else {
      m_pad = nullptr;
      column->addChild(std::move(side));
    }

    if (!clock.toggles.empty()) {
      auto toggles = ui::row({.align = FlexAlign::Center, .wrap = true, .gap = gap, .fillWidth = true});
      for (std::size_t i = 0; i < clock.toggles.size(); ++i) {
        auto toggle = chip(clock.toggles[i], [this, i] { m_host.listener.pressClockToggle(i); });
        toggle->setAccessible({
            .role = AccessibleRole::CheckBox, .name = clock.toggles[i].name, .checked = clock.toggles[i].on,
            .actionName = "press"
        });
        m_toggles.push_back(toggle.get());
        toggles->addChild(std::move(toggle));
      }
      column->addChild(std::move(toggles));
    }
    if (!clock.note.empty()) {
      column->addChild(ui::label({
          .out = &m_note,
          .text = clock.note,
          .fontSize = Tokens::typeFootnote.size * s,
          .color = colorSpecFromRole(ColorRole::Label2),
          .maxLines = 2,
      }));
    }

    if (!clock.materials.empty()) {
      std::vector<ui::SegmentedOption> options;
      for (const std::string& name : clock.materials) {
        options.push_back({.label = name});
      }
      auto materials = ui::segmented({
          .out = &m_materials,
          .options = std::move(options),
          .selectedIndex = static_cast<std::size_t>(std::max(0, clock.material)),
          .scale = s,
          .equalSegmentWidths = true,
          .onChange = [this](std::size_t index) {
            if (!m_syncing) {
              m_host.listener.pickMaterial(index);
            }
          },
      });
      materials->setThumbRoles(ColorRole::Label1, ColorRole::SolidRegular);
      materials->setFillWidth(true);
      column->addChild(std::move(materials));
    }
    slider(*column, ClockSlider::Frost, inner);

    if (!clock.colours.empty()) {
      column->addChild(heading("editor.clock.colours"));
      auto colours = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::SpaceBetween, .fillWidth = true});
      const float cell = kSwatchCell * s;
      const float dot = kSwatch * s;
      const auto swatch = [&](const std::string& name, std::function<void()> press) {
        Button* button = nullptr;
        auto each = ui::button({
            .out = &button,
            .customPalette = choicePalette(false, clearColorSpec()),
            .tooltip = name,
            .padding = 0.0F,
            .radius = cell * 0.5F,
            .onClick = std::move(press),
        });
        button->setMinWidth(cell);
        button->setMinHeight(cell);
        button->setAccessible({.role = AccessibleRole::RadioButton, .name = name, .actionName = "press"});
        colours->addChild(std::move(each));
        return button;
      };
      for (std::size_t i = 0; i < clock.colours.size(); ++i) {
        const Swatch& colour = clock.colours[i];
        Button* button = swatch(colour.name, [this, i] { m_host.listener.pickColour(i); });
        auto ink = std::make_unique<Flex>();
        ink->setRadius(dot * 0.5F);
        if (colour.from == colour.to) {
          ink->setFill(colour.from);
        } else {
          ink->setFillGradient(
              GradientDirection::Vertical,
              {GradientStop{0.0F, colour.from}, GradientStop{0.0F, colour.from}, GradientStop{1.0F, colour.to},
               GradientStop{1.0F, colour.to}}
          );
        }
        ink->setSize(dot, dot);
        over(*button, std::move(ink), (cell - dot) * 0.5F, (cell - dot) * 0.5F);
        m_colours.push_back(button);
      }
      if (clock.anyColour) {
        Button* button = swatch(i18n::tr("editor.clock.any-colour"), [this] { m_host.listener.chooseColour(); });
        auto ground = ui::box({.fill = quiet(), .radius = dot * 0.5F});
        ground->setSize(dot, dot);
        over(*button, std::move(ground), (cell - dot) * 0.5F, (cell - dot) * 0.5F);
        auto glyph = ui::glyph({
            .glyph = "color-picker", .glyphSize = Tokens::sizeSymbolInline * s,
            .color = colorSpecFromRole(ColorRole::Label1)
        });
        glyph->measure(renderer);
        const float x = std::round((cell - glyph->width()) * 0.5F);
        const float y = std::round((cell - glyph->height()) * 0.5F);
        over(*button, std::move(glyph), x, y);
      }
      column->addChild(std::move(colours));
    }

    LayoutConstraints exact;
    exact.setExactWidth(inner);
    m_cardHeight = std::ceil(column->measure(renderer, exact).height + 2.0F * pad);
    m_card->addChild(std::move(scroll));
    if (gone != nullptr) {
      gone.reset();
      m_host.dispatcher.forgetDetached();
    }
    m_cardScroll->requestScrollToOffset(offset);
    m_syncing = false;
    if (hadFocus) {
      m_host.dispatcher.restoreTabFocus(focus);
    }
  }

  void EditorChrome::syncCard() {
    const ClockTools& clock = m_tools.clock;
    m_syncing = true;
    // Another text, or a step back; not what was just typed here.
    if (m_words != nullptr && clock.words && *clock.words != m_wordsShown) {
      m_wordsShown = *clock.words;
      m_words->setValue(m_wordsShown);
    }
    for (std::size_t i = 0; i < m_fonts.size(); ++i) {
      const bool on = static_cast<int>(i) == clock.font;
      m_fonts[i]->setCustomPalette(choicePalette(on, quiet()));
      m_fonts[i]->accessibleState().checked = on;
      for (const std::unique_ptr<Node>& child : m_fonts[i]->children()) {
        for (const std::unique_ptr<Node>& text : child->children()) {
          const ColorSpec ink = colorSpecFromRole(on ? ColorRole::SolidRegular : ColorRole::Label1);
          if (auto* label = dynamic_cast<Label*>(text.get()); label != nullptr) {
            label->setColor(ink);
          } else if (auto* glyph = dynamic_cast<Glyph*>(text.get()); glyph != nullptr) {
            glyph->setColor(ink);
          }
        }
      }
    }
    for (std::size_t i = 0; i < m_toggles.size() && i < clock.toggles.size(); ++i) {
      m_toggles[i]->setCustomPalette(choicePalette(clock.toggles[i].on, quiet()));
      m_toggles[i]->accessibleState().checked = clock.toggles[i].on;
    }
    if (m_note != nullptr && !clock.note.empty()) {
      m_note->setText(clock.note);
    }
    if (m_materials != nullptr) {
      m_materials->setSelectedIndex(static_cast<std::size_t>(std::max(0, clock.material)));
    }
    for (std::size_t i = 0; i < m_colours.size(); ++i) {
      const bool on = static_cast<int>(i) == clock.colour;
      m_colours[i]->setCheckBadge(on, m_scale, kSwatchCell * 0.5F * m_scale, /*badge=*/false);
      m_colours[i]->accessibleState().checked = on;
    }
    if (m_pad != nullptr) {
      m_pad->setValue(
          share(clock.sliders[std::to_underlying(ClockSlider::Width)]),
          share(clock.sliders[std::to_underlying(ClockSlider::Weight)])
      );
    }
    for (std::size_t i = 0; i < m_sliders.size(); ++i) {
      if (m_sliders[i] != nullptr && !m_sliders[i]->dragging()) {
        m_sliders[i]->setValue(clock.sliders[i].value);
      }
    }
    m_syncing = false;
  }

  void EditorChrome::layoutTop(Renderer& renderer, const AuthRect& area) {
    if (m_top == nullptr || m_builtScale != m_scale) {
      buildTop();
    }
    m_syncing = true;
    m_sides->setSelectedIndex(std::to_underlying(m_tools.side));
    m_undo->setEnabled(m_tools.canUndo);
    m_redo->setEnabled(m_tools.canRedo);
    m_syncing = false;
    const LayoutSize size = m_top->measure(renderer, {});
    m_topRect = {
        std::round(area.x + (area.w - size.width) * 0.5F), std::round(area.y + kTopEdge * m_scale), std::ceil(size.width),
        kTopHeight * m_scale
    };
    m_top->setSize(m_topRect.w, m_topRect.h);
    m_top->layout(renderer);

    m_message->setVisible(!m_tools.message.empty());
    if (m_tools.message.empty()) {
      m_messageRect = {};
      return;
    }
    m_messageText->setText(m_tools.message);
    m_messageText->setMaxWidth(std::min(kTrayWidth * m_scale, area.w) - 2.0F * (kEdge + Tokens::spaceP16) * m_scale);
    const LayoutSize line = m_message->measure(renderer, {});
    m_messageRect = {
        std::round(area.x + (area.w - line.width) * 0.5F), m_topRect.bottom() + glass::kMergeReach * m_scale,
        std::ceil(line.width), std::ceil(line.height)
    };
    m_message->setSize(m_messageRect.w, m_messageRect.h);
    m_message->layout(renderer);
  }

  void EditorChrome::layoutTray(Renderer& renderer, const AuthRect& area) {
    const float s = m_scale;
    if (m_tabRow == nullptr || m_builtScale != m_scale) {
      buildTray();
    }
    const float openW = std::min(kTrayWidth * s, area.w - 2.0F * kEdge * s);
    const bool words = !open() || openW >= kWordyRow * s;
    for (std::size_t i = 0; i < kTabs.size(); ++i) {
      const bool on = m_tools.tab == kTabs[i];
      m_tabs[i]->setVisible(kTabs[i] != Tab::Text || m_tools.text);
      m_tabs[i]->setCustomPalette(choicePalette(on, clearColorSpec()));
      m_tabs[i]->accessibleState().selected = on;
      if (m_tabs[i]->label() != nullptr) {
        m_tabs[i]->label()->setVisible(words || on);
      }
    }
    // Each layout paints its names again.
    if (m_tabRow->layoutDirty() || m_tabMetrics != renderer.textMetricsGeneration()) {
      m_tabMetrics = renderer.textMetricsGeneration();
      const LayoutSize tabs = m_tabRow->measure(renderer, {});
      m_tabRow->setSize(std::ceil(tabs.width), kRowHeight * s);
      m_tabRow->layout(renderer);
    }
    const float closedW = m_tabRow->width() + 2.0F * kRowBottom * s;
    const float bottom = area.bottom() - kEdge * s;
    m_trayClosed = {
        std::round(area.x + (area.w - closedW) * 0.5F), bottom - kTrayClosed * s, closedW, kTrayClosed * s
    };
    if (open()) {
      const float rows = (kRowHeight + kRowBottom) * s;
      const float room = area.h - (kEdge * 3.0F + kTopHeight) * s;
      const float height = std::min(contentHeight() * s + rows, std::max(room, rows + kContentTop * s));
      m_trayOpen = {std::round(area.x + (area.w - openW) * 0.5F), bottom - height, openW, height};
      const float pad = Tokens::spaceP16 * s;
      m_body = {
          m_trayOpen.x + pad, m_trayOpen.y + kContentTop * s, openW - 2.0F * pad,
          height - rows - kContentTop * s
      };
      const float tabsEnd = pad + m_tabRow->width() + pad;
      m_row = {m_trayOpen.x + tabsEnd, bottom - rows, std::max(0.0F, openW - tabsEnd - pad), kRowHeight * s};
    }

    const bool captured = m_host.dispatcher.pointerCaptured();
    const bool rescaled = m_builtScale != m_scale || m_builtWidth != openW;
    if (open()) {
      const Tab tab = m_tools.tab.value_or(Tab::Clock);
      const bool other = m_contentTab != tab || m_contentFonts != m_tools.allFonts || rescaled;
      if (m_tools.allFonts) {
        if (other || (m_builtFonts != m_tools.clock.all && !captured)) {
          rebuildFonts(renderer);
        }
      } else if (tab == Tab::Pictures) {
        if (other || (m_builtPictures != builtFrom(m_tools.pictures) && !captured)) {
          rebuildPictures(renderer);
        }
      } else if (tab == Tab::Looks) {
        if (other || (m_builtLooks != builtFrom(m_tools.looks) && !captured)) {
          rebuildLooks(renderer);
        }
      } else if (m_tools.widgets.has_value()) {
        const WidgetTools& widgets = *m_tools.widgets;
        if (other || (builtFrom(m_builtWidgets) != builtFrom(widgets) && !captured)) {
          rebuildWidgets(renderer);
        } else if ((m_builtWidgets.tiles != widgets.tiles || m_builtWidgets.empty != widgets.empty) && !captured) {
          rebuildWidgetTiles(renderer);
        }
      } else if (other) {
        dropContent(m_content);
      }
      m_contentTab = tab;
      m_contentFonts = m_tools.allFonts;
      m_builtWidth = openW;
    } else if (m_trayOpenness <= 0.0F && m_trayAnim == 0) {
      dropContent(m_content);
      m_contentTab.reset();
      m_contentFonts = false;
    }
    if (m_content == nullptr) {
      return;
    }

    m_syncing = true;
    if (m_contentTab == Tab::Pictures && !m_contentFonts) {
      const PictureTools& tools = m_tools.pictures;
      for (std::size_t i = 0; i < m_pictures.size(); ++i) {
        const bool on = static_cast<int>(i) == tools.picked;
        m_pictures[i]->button->setCheckBadge(on, s, Style::scaledRadius(Tokens::radiusR16, s), /*badge=*/false);
        m_pictures[i]->button->accessibleState().checked = on;
      }
      if (m_blur != nullptr && tools.blur.has_value() && !m_blur->dragging()) {
        m_blur->setValue(*tools.blur);
      }
      if (m_dim != nullptr && tools.dim.has_value() && !m_dim->dragging()) {
        m_dim->setValue(*tools.dim);
      }
      if (!m_rowChips.empty() && !tools.scope.empty()) {
        m_rowChips.front()->setText(tools.scope);
      }
    } else if (m_contentTab == Tab::Widgets && !m_contentFonts && m_tools.widgets.has_value()) {
      const WidgetTools& tools = *m_tools.widgets;
      for (std::size_t i = 0; i < m_rowChips.size(); ++i) {
        const bool on = static_cast<int>(i) == tools.filter;
        m_rowChips[i]->setCustomPalette(choicePalette(on, clearColorSpec()));
        m_rowChips[i]->accessibleState().checked = on;
      }
      if (m_search != nullptr && m_search->value() != tools.query) {
        m_search->setValue(tools.query);
      }
    } else if (!m_choices.empty()) {
      const int picked = m_contentFonts ? m_tools.clock.allPicked : m_tools.looks.picked;
      for (std::size_t i = 0; i < m_choices.size(); ++i) {
        const bool on = static_cast<int>(i) == picked;
        if (on && m_scroll != nullptr && m_choiceShown != picked) {
          m_scroll->requestScrollIntoView(m_choices[i]);
        }
        m_choices[i]->accessibleState().checked = on;
        m_choices[i]->setCheckBadge(on, s, Style::scaledRadius(Tokens::radiusR16, s), /*badge=*/false);
        m_choiceNames[i]->setColor(colorSpecFromRole(on ? ColorRole::Label1 : ColorRole::Label2));
      }
      m_choiceShown = picked;
    }
    m_syncing = false;
    syncLookFronts(renderer);
    for (const std::unique_ptr<Node>& child : m_content->children()) {
      child->layout(renderer);
    }
    if (m_contentTab == Tab::Pictures && !m_contentFonts) {
      loadPictures(renderer);
    }
  }

  AuthRect EditorChrome::cardRoom(bool left) const noexcept {
    const float top = m_area.y + kCardTop * m_scale;
    const float side = Tokens::spaceP24 * m_scale;
    const float width = kCardWidth * m_scale;
    return {
        left ? m_area.x + side : m_area.right() - side - width, top, width,
        std::max(cardLeast() * m_scale, m_area.bottom() - (kEdge * 2.0F + kTrayClosed) * m_scale - top)
    };
  }

  void EditorChrome::layoutCard(Renderer& renderer) {
    const bool wanted = opensCard(m_tools.tab) && !m_tools.allFonts;
    if (!wanted && m_cardOpen <= 0.0F && m_cardAnim == 0) {
      m_card->setVisible(false);
      return;
    }
    if (m_cardOpen <= 0.0F && m_cardAnim == 0) {
      const auto hidden = [this](const AuthRect& room) {
        return std::max(0.0F, std::min(room.right(), m_clockAt.right()) - std::max(room.x, m_clockAt.x));
      };
      m_cardLeft = !m_clockAt.empty() && hidden(cardRoom(true)) < hidden(cardRoom(false));
    }
    const bool rescaled = m_builtScale != m_scale;
    if (m_cardScroll == nullptr
        || rescaled
        || (m_builtClock != builtFrom(m_tools.clock) && !m_host.dispatcher.pointerCaptured())) {
      rebuildCard(renderer);
    }
    syncCard();
    m_cardRect = cardRoom(m_cardLeft);
    m_cardMost = m_cardRect.h;
    m_cardRect.h = std::min(m_cardHeight, m_cardRect.h);
    m_cardScroll->setPosition(0.0F, 0.0F);
    m_cardScroll->setSize(m_cardRect.w, m_cardRect.h);
    m_cardScroll->layout(renderer);
    if (std::exchange(m_typeWanted, false) && m_words != nullptr) {
      m_host.dispatcher.setFocus(m_words->inputArea());
      m_words->selectAll();
    }
  }

  AuthRect roomBeside(const AuthRect& area, const std::optional<InputRect>& keyboard) noexcept {
    if (!keyboard.has_value()) {
      return area;
    }
    const AuthRect taken{
        static_cast<float>(keyboard->x), static_cast<float>(keyboard->y), static_cast<float>(keyboard->width),
        static_cast<float>(keyboard->height)
    };
    if (!taken.meets(area)) {
      return area;
    }
    const float above = taken.y - area.y;
    const float below = area.bottom() - taken.bottom();
    return above >= below ? AuthRect{area.x, area.y, area.w, std::max(0.0F, above)}
                          : AuthRect{area.x, taken.bottom(), area.w, below};
  }

  void EditorChrome::moveTo(const AuthRect& whole, const AuthRect& area) {
    if (whole == m_whole && area == m_area) {
      return;
    }
    const float left = 1.0F - m_arrived;
    const float top = m_area.y + m_topFrom * left;
    const float bottom = m_area.bottom() + m_bottomFrom * left;
    if (m_arrivedAnim != 0) {
      m_host.animations.cancel(m_arrivedAnim);
      m_arrivedAnim = 0;
    }
    // On another screen, or one of another size, they are there at once.
    const bool moves = whole == m_whole;
    m_topFrom = moves ? top - area.y : 0.0F;
    m_bottomFrom = moves ? bottom - area.bottom() : 0.0F;
    m_arrived = moves ? 0.0F : 1.0F;
    m_whole = whole;
    m_area = area;
  }

  void EditorChrome::layout(
      Renderer& renderer, const AuthRect& whole, const std::optional<InputRect>& keyboard, float scale
  ) {
    if (m_root == nullptr) {
      return;
    }
    m_scale = scale;
    m_room = roomBeside(whole, keyboard);
    AuthRect area = m_room;
    // Too low for the top bar and a field below it: everything stands higher, and the bar is out of sight.
    const float least = open() ? contentHeight() + kRowHeight + kRowBottom + 3.0F * kEdge + kTopHeight
        : opensCard(m_tools.tab) ? kCardTop + cardLeast() + 2.0F * kEdge + kTrayClosed
                                 : 0.0F;
    if (m_room != whole && m_room.h < least * scale) {
      const float higher = (kCardTop - kEdge) * scale;
      area.y -= higher;
      area.h += higher;
    }
    moveTo(whole, area);
    m_root->setSize(whole.right(), whole.bottom());
    layoutTop(renderer, area);
    layoutTray(renderer, area);
    layoutCard(renderer);
    m_builtScale = scale;
    drive(m_shownAnim, m_shown, m_away ? 0.0F : 1.0F);
    drive(m_trayAnim, m_trayOpenness, open() ? 1.0F : 0.0F);
    drive(m_cardAnim, m_cardOpen, opensCard(m_tools.tab) && !m_tools.allFonts ? 1.0F : 0.0F);
    drive(m_arrivedAnim, m_arrived, 1.0F);
    place();
  }

  AuthRect EditorChrome::trayNow() const noexcept {
    const float o = m_trayOpenness;
    AuthRect now{
        mix(m_trayClosed.x, m_trayOpen.x, o), mix(m_trayClosed.y, m_trayOpen.y, o),
        mix(m_trayClosed.w, m_trayOpen.w, o), mix(m_trayClosed.h, m_trayOpen.h, o)
    };
    if (m_trayOpen.empty()) {
      now = m_trayClosed;
    }
    now.y += m_bottomFrom * (1.0F - m_arrived);
    now.y += (1.0F - m_shown) * (m_whole.bottom() - now.y + kEdge * m_scale);
    return now;
  }

  float EditorChrome::contentOpacity() const noexcept { return std::clamp(m_trayOpenness * 2.0F - 1.0F, 0.0F, 1.0F); }

  // Where everything is now, by its springs.
  void EditorChrome::place() {
    if (m_root == nullptr || m_top == nullptr || m_tabRow == nullptr) {
      return;
    }
    const float s = m_scale;
    const float topFrom = m_topFrom * (1.0F - m_arrived);
    const float bottomFrom = m_bottomFrom * (1.0F - m_arrived);
    const float rise = (1.0F - m_shown) * (m_topRect.bottom() + topFrom - m_whole.y + kTopEdge * s) - topFrom;
    m_top->setPosition(m_topRect.x, m_topRect.y - rise);
    m_message->setPosition(m_messageRect.x, m_messageRect.y - rise);
    m_message->setOpacity(std::clamp(m_shown, 0.0F, 1.0F));
    const AuthRect tray = trayNow();
    m_tray->setPosition(tray.x, tray.y);
    m_tray->setSize(tray.w, tray.h);
    m_tray->setClipRadii(Radii{kTrayRadius * s});
    const float inset = mix(kRowBottom * s, Tokens::spaceP16 * s, m_trayOpenness);
    m_tabRow->setPosition(inset, tray.h - (kRowHeight + kRowBottom) * s);
    if (m_content != nullptr) {
      m_content->setPosition(m_body.x - tray.x, m_body.y - m_trayOpen.y);
      m_content->setOpacity(contentOpacity());
      m_content->setVisible(contentOpacity() > 0.0F);
    }
    m_card->setVisible(m_cardOpen > 0.0F);
    if (m_cardOpen > 0.0F) {
      const float slide = (1.0F - m_cardOpen * m_shown) * (m_cardLeft ? -Tokens::spaceP24 : Tokens::spaceP24) * s;
      m_card->setPosition(m_cardRect.x + slide, m_cardRect.y + topFrom);
      m_card->setSize(m_cardRect.w, std::clamp(m_cardMost + bottomFrom - topFrom, 0.0F, m_cardHeight));
      m_card->setOpacity(std::clamp(m_cardOpen * m_shown, 0.0F, 1.0F));
      m_card->setClipRadii(Radii{kTrayRadius * s});
    }
  }

  bool EditorChrome::covers(float x, float y) const {
    if (m_root == nullptr || m_shown < 0.5F) {
      return false;
    }
    return m_topRect.contains(x, y) || trayNow().contains(x, y) || (m_cardOpen > 0.5F && m_cardRect.contains(x, y));
  }

  void EditorChrome::addGlass(std::vector<GlassCard>& cards) const {
    if (m_root == nullptr || m_top == nullptr) {
      return;
    }
    const glass::Material material = Style::islandGlass();
    const auto card = [&](const AuthRect& rect, float radius, glass::Role role, Node* ink, float opacity) {
      cards.push_back(GlassCard{
          .rect = {rect.x, rect.y, rect.w, rect.h},
          .radius = radius,
          .material = material,
          .opacity = opacity,
          .node = ink,
          .role = role,
          .shadow = role != glass::Role::Module,
          .inkRoot = ink,
      });
    };
    const float s = m_scale;
    if (m_shown > 0.0F) {
      card(
          {m_top->x(), m_top->y(), m_topRect.w, m_topRect.h}, m_topRect.h * 0.5F, glass::Role::Notice, m_top, 1.0F
      );
      card(trayNow(), kTrayRadius * s, glass::Role::Panel, m_tray, 1.0F);
    }
    if (!m_messageRect.empty() && m_shown >= 1.0F) {
      card(
          {m_message->x(), m_message->y(), m_messageRect.w, m_messageRect.h}, Tokens::spaceP16 * s,
          glass::Role::Notice, m_message, 1.0F
      );
    }
    if (contentOpacity() >= 1.0F && m_shown > 0.0F) {
      for (const auto& [tile, still] : m_stills) {
        float x = 0.0F;
        float y = 0.0F;
        Node::absolutePosition(tile, x, y);
        const AuthRect ground{x + still.ground.x, y + still.ground.y, still.ground.w, still.ground.h};
        // Glass is not clipped by the tray.
        if (ground.x >= m_body.x && ground.right() <= m_body.right()) {
          card(ground, still.radius, glass::Role::Module, m_tray, 1.0F);
        }
      }
    }
    if (m_card->visible()) {
      card(
          {m_card->x(), m_card->y(), m_card->width(), m_card->height()}, kTrayRadius * s, glass::Role::Panel, m_card,
          std::clamp(m_cardOpen * m_shown, 0.0F, 1.0F)
      );
    }
  }

  bool EditorChrome::focused() const {
    for (const Node* node = m_host.dispatcher.focusedArea(); node != nullptr; node = node->parent()) {
      if (node == m_root) {
        return m_root != nullptr;
      }
    }
    return false;
  }

  bool EditorChrome::typing() const {
    return std::ranges::any_of(std::array{m_words, m_search}, [this](const Input* field) {
      return field != nullptr && m_host.dispatcher.focusedArea() == field->inputArea();
    });
  }

  bool EditorChrome::moveFocus(bool backwards) {
    if (m_root == nullptr) {
      return false;
    }
    const InputArea* end =
        backwards ? m_host.dispatcher.firstTabFocusUnder(m_root) : m_host.dispatcher.lastTabFocusUnder(m_root);
    if (end == nullptr || (focused() && m_host.dispatcher.focusedArea() == end)) {
      m_host.dispatcher.setFocus(nullptr);
      m_host.redraw();
      return false;
    }
    (void)m_host.dispatcher.cycleTabFocusInSubtree(m_root, backwards);
    if (const InputArea* area = m_host.dispatcher.focusedArea(); area != nullptr) {
      for (ScrollView* scroll : {m_scroll, m_cardScroll}) {
        if (scroll != nullptr) {
          scroll->requestScrollIntoView(area);
        }
      }
    }
    m_host.relayout();
    return true;
  }

} // namespace editor
