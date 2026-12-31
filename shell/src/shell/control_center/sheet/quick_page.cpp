#include "shell/control_center/sheet/quick_page.h"
#include "shell/control_center/sheet/quick_footer_layout.h"
#include "shell/control_center/battery_reading.h"
#include "shell/control_center/device_card.h"
#include "ui/controls/context_menu.h"
#include "session/session_action_meta.h"
#include "shell/control_center/sheet/power_menu_page.h"

#include "compositors/rotation_lock.h"
#include "core/files/resource_paths.h"
#include "dbus/bluetooth/bluetooth_service.h"
#include "dbus/link/link_service.h"
#include "dbus/network/network_display.h"
#include "dbus/network/inetwork_service.h"
#include "dbus/mpris/mpris_art.h"
#include "dbus/mpris/mpris_service.h"
#include "dbus/power/power_profiles_service.h"
#include "dbus/upower/upower_service.h"
#include "i18n/i18n.h"
#include "pipewire/pipewire_service.h"
#include "shell/panel/glass_piece.h"
#include "shell/panel/panel_manager.h"
#include "shell/tooltip/tooltip_manager.h"
#include "shell/control_center/bluetooth_glyph.h"
#include "phone/phone_state.h"
#include "system/brightness_service.h"
#include "system/rfkill_helper.h"
#include "notification/notification_manager.h"
#include "render/scene/accessible.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "render/animation/animation_manager.h"
#include "render/core/color.h"
#include "render/scene/input_area.h"
#include "ui/controls/scroll_view.h"
#include "config/config_service.h"
#include "control_center/control_center_settings.h"
#include "system/brightness_settings.h"
#include "ui/controls/slider.h"
#include "ui/controls/spinner.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "tokens/button.h"
#include "tokens/edit.h"
#include "tokens/media.h"
#include "tokens/menu.h"
#include "tokens/mixer.h"
#include "tokens/now.h"
#include "tokens/page_dots.h"
#include "tokens/round_icon.h"
#include "tokens/sheet.h"
#include "tokens/tile.h"

#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include "core/input/key_modifiers.h"

#include <algorithm>
#include <filesystem>
#include <limits>
#include <cmath>
#include <format>
#include <functional>
#include <memory>
#include <ranges>
#include <utility>

namespace {

  // Anatomy: docs/design-system.md "Control center"; values: protocol/design-tokens.toml [component.*].
  TOKENS_LIVE(kRoundIcon, Tokens::componentRoundIconSize);
  constexpr float kChevronGlyph = 12.0F;
  constexpr float kTileDragSlop = 8.0F;
  constexpr std::chrono::milliseconds kTileHold{500};
  constexpr float kChevronHit = 12.0F; // the glyph sits at inset 12; the hit area grows by 6 each side

  // A tile with its edit controls: a remove badge overhanging the top-left corner at -4 / -4 or an add badge at 0 / 0, and
  // the resize handle on the rim at the bottom right. The round tile leaves the corners of its box empty, so the badges
  // sit on the rim; the add badge stays inside the box because the gallery's tiles touch its clip.
  class BadgedCard : public Flex {
  public:
    Flex* badge = nullptr;
    Flex* handle = nullptr; // clips `ring` to the arc of the bottom-right corner
    Box* ring = nullptr;
    bool addMode = false;
    float scale = 1.0F;

  protected:
    void doArrange(Renderer& renderer, const LayoutRect& rect) override {
      Flex::doArrange(renderer, rect);
      if (badge != nullptr) {
        const float size = (addMode ? Tokens::componentEditBadgeAdd : Tokens::componentEditBadgeRemove) * scale;
        const float at = addMode ? 0.0F : -Tokens::componentEditBadgeInset * scale;
        badge->arrange(renderer, LayoutRect{.x = at, .y = at, .width = size, .height = size});
      }
      if (handle != nullptr && ring != nullptr) {
        // Both sizes end in a half circle, so the arc is a third of a ring as high as the tile.
        const float d = rect.height;
        const float arc = std::round(d / 3.0F);
        handle->arrange(renderer, LayoutRect{.x = rect.width - arc, .y = d - arc, .width = arc, .height = arc});
        ring->setPosition(arc - d, arc - d);
        ring->setFrameSize(d, d);
        ring->setRadius(d * 0.5F);
      }
    }
  };

  // A place of the edit grid or the gallery: the tile and, under a round one, its name. The name may be a gap wider than
  // the tile, so it is no part of the column's own layout.
  class EditCell : public Flex {
  public:
    BadgedCard* card = nullptr;
    Label* name = nullptr;
    float nameWidth = 0.0F;
    float nameGap = 0.0F;

  protected:
    LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override {
      LayoutSize size = Flex::doMeasure(renderer, constraints);
      if (name != nullptr) {
        size.height += nameGap + measureName(renderer).height;
      }
      return size;
    }
    void doArrange(Renderer& renderer, const LayoutRect& rect) override {
      Flex::doArrange(renderer, rect);
      if (name != nullptr && card != nullptr) {
        const LayoutSize size = measureName(renderer);
        name->arrange(renderer, LayoutRect{.x = (rect.width - nameWidth) * 0.5F, .y = card->height() + nameGap,
                                           .width = nameWidth, .height = size.height});
      }
    }

  private:
    // A word wider than the place gets smaller type, down to kLeastName; the label would break it anywhere.
    void fitName(Renderer& renderer) {
      constexpr float kLeastName = 0.8F;
      const float size = Tokens::typeCaption.size * card->scale;
      const TextFont font{static_cast<FontWeight>(Style::tileWeight(Tokens::typeCaption.weight))};
      float widest = 0.0F;
      for (const auto word : std::views::split(std::string_view(name->text()), ' ')) {
        widest = std::max(widest, renderer.measureText(std::string_view(word), size, font).width);
      }
      const float room = nameWidth - 1.0F; // text widths round up to whole pixels
      name->setFontSize(size * (widest > room ? std::max(kLeastName, room / widest) : 1.0F));
    }
    LayoutSize measureName(Renderer& renderer) {
      fitName(renderer);
      name->setMaxWidth(nameWidth);
      LayoutConstraints constraints;
      constraints.setExactWidth(nameWidth);
      return static_cast<Node&>(*name).measure(renderer, constraints); // Label::measure(Renderer&) hides it
    }
  };

  // The page behind a control; empty = none. A wide tile opens it from its body, a round one from the secondary action.
  std::string_view detailFor(std::string_view type) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 12> kDetails{{
        {"wifi", "detail-wifi"},
        {"bluetooth", "detail-bluetooth"},
        {"notification", "detail-focus"},
        {"nightlight", "detail-night-light"},
        {"caffeine", "detail-caffeine"},
        {"hotspot", "detail-hotspot"},
        {"vpn", "detail-vpn"},
        {"mic_mute", "detail-sound"},
        {"audio", "detail-sound"},
        {"power_profile", "detail-power"},
        {"system", "detail-system"},
        {"screen_time", "detail-screen-time"},
    }};
    const auto it = std::ranges::find(kDetails, type, &std::pair<std::string_view, std::string_view>::first);
    return it != kDetails.end() ? it->second : std::string_view{};
  }

  // A Button's own hit area has z-index 1 and covers its children; nested buttons must sit above it.
  constexpr std::int32_t kAboveCardArea = 2;
  // The ids of the title and the hint below the tiles in a flip; no control has them.
  constexpr std::string_view kFlipTitle = "#title";
  constexpr std::string_view kFlipHint = "#hint";

  bool isHeadphones(const AudioNode& sink) {
    return sink.name.starts_with("bluez_output.") || sink.portType == "headphones";
  }

  std::string percent(float value) { return std::to_string(static_cast<int>(std::lround(value * 100.0F))); }

  std::unique_ptr<Label> makeLabel(Label*& out, const Tokens::Type& type, float scale, ColorRole role) {
    auto label = std::make_unique<Label>();
    label->setFontSize(type.size * scale);
    label->setLineHeight(type.line * scale);
    label->setFontWeight(static_cast<FontWeight>(Style::tileWeight(type.weight)));
    label->setColor(colorSpecFromRole(role));
    label->setMaxLines(1);
    out = label.get();
    return label;
  }

  std::unique_ptr<Button> makeGlyphButton(
      Button*& out, std::string_view glyph, float scale, std::function<void()> click, float size = kRoundIcon,
      ButtonVariant variant = ButtonVariant::Tonal
  ) {
    auto button = std::make_unique<Button>();
    button->setVariant(variant);
    button->setJustify(FlexJustify::Center);
    if (!glyph.empty()) {
      button->setGlyph(glyph);
    }
    button->setGlyphSize(Tokens::componentRoundIconGlyph * scale);
    button->setControlHeight(size * scale);
    button->setMinWidth(size * scale);
    button->setPadding(0.0F);
    button->setRadius(size * 0.5F * scale);
    button->setOnClick(std::move(click));
    out = button.get();
    return button;
  }

  desk::motion::SpringConfig springOf(const Tokens::Spring& token) {
    return Style::spring(token);
  }

  struct CardPress {
    float value = 0.0F;
    AnimationManager::Id id = 0;
  };

  // Card hover and press (docs: DESIGN.md "Quick-sheet row hover"): the card goes fill-1 -> fill-2 and scales.
  // Returns the card's press motion, for a child control that takes the press itself (the tile icon).
  std::function<void(bool)> attachCardMotion(
      Button& row, float opacity, float scale, Button* icon, std::function<void(float, float, bool)> onPressExtra = {}
  ) {
    row.setStateFillless(true);
    Button* rowPtr = &row;
    row.setOnHoverFade([rowPtr, opacity, icon](float t) {
      auto* card = dynamic_cast<Flex*>(rowPtr->parent());
      if (card == nullptr) {
        return;
      }
      icon->setHoverMix(t);
      // A compositor glass piece has no fill of its own at rest, so every piece shows the same glass tint.
      const bool glass = Style::compositorDrawsTint();
      // At rest the card keeps the role spec, so a theme change after a hover repaints it.
      if (t <= 0.0F) {
        if (glass) {
          card->setFill(Color{0.0F, 0.0F, 0.0F, 0.0F});
        } else {
          card->setFill(colorSpecFromRole(ColorRole::GlassCard, opacity));
        }
        return;
      }
      // One ladder step (rulebook P3): a glass tile rests clear, so its hover is fill_1.
      const Color hover = resolveColorSpec(colorSpecFromRole(glass ? ColorRole::Fill1 : ColorRole::Fill2, opacity));
      const Color rest = glass ? Color{hover.r, hover.g, hover.b, 0.0F}
                               : resolveColorSpec(colorSpecFromRole(ColorRole::GlassCard, opacity));
      card->setFill(lerpColor(rest, hover, t));
    });
    auto pressCard = [rowPtr, press = std::make_shared<CardPress>(), scale](bool pressed) {
      auto* card = dynamic_cast<Flex*>(rowPtr->parent());
      AnimationManager* manager = rowPtr->animationManager();
      if (card == nullptr || manager == nullptr) {
        return;
      }
      // The spring advances on frame ticks; a panel at rest ticks only after a paint request.
      rowPtr->markPaintDirty();
      press->id = manager->drive(
          press->id, press->value, pressed ? 1.0F : 0.0F,
          springOf(pressed ? Tokens::springPress : Tokens::springRelease),
          [card, press, scale](float t) {
            press->value = t;
            // P2: 0.96 up to 96 px, 0.98 up to 240 px; wider cards press by the fill step only.
            const float size = std::max(card->width(), card->height()) / scale;
            const float depth = size <= 96.0F ? Tokens::motionPressScaleSmall
                : size <= 240.0F             ? Tokens::motionPressScaleMedium
                                             : 1.0F;
            card->setTransformOrigin(card->width() * 0.5F, card->height() * 0.5F);
            card->setScale(1.0F - (1.0F - depth) * t);
          },
          {}, rowPtr, 0.0F, Unit::Scale
      );
    };
    row.setOnPress([pressCard, onPressExtra = std::move(onPressExtra)](float x, float y, bool pressed) {
      if (onPressExtra) {
        onPressExtra(x, y, pressed);
      }
      pressCard(pressed);
    });
    // A press lost to a leave or a capture change sends no release.
    row.inputArea()->setOnCancel([pressCard] { pressCard(false); });
    return pressCard;
  }

} // namespace

QuickPage::QuickPage(const ControlCenterServices& services, OpenTabCallback openTab)
    : m_services(services), m_openTab(std::move(openTab)) {
  m_phoneRing = ShortcutRegistry::create("phone", services.shortcutServices());
}

std::unique_ptr<Flex> QuickPage::makeCard(bool badged) {
  const float s = contentScale();
  std::unique_ptr<Flex> card = badged ? std::make_unique<BadgedCard>() : std::make_unique<Flex>();
  card->setCardStyle(s, panelCardOpacity(), false);
  card->setDirection(FlexDirection::Vertical);
  card->setAlign(FlexAlign::Stretch);
  card->setGap(Style::spaceSm * s);
  styleGlassPiece(*card, Style::scaledRadius(Tokens::componentTileRadius, s), s, panelCardOpacity());
  card->setPadding(Tokens::componentTilePadding * s);
  card->setGap(Tokens::componentTileGap * s);
  card->setJustify(FlexJustify::Center);
  return card;
}

void QuickPage::addSingleRow(Flex& card, std::unique_ptr<Button> row) {
  // The row is the whole card, so its press fill covers the card instead of an inset rectangle.
  const float s = contentScale();
  card.setPadding(0.0F);
  row->setPadding(Tokens::componentTilePadding * s);
  row->setRadius(Style::scaledRadius(Tokens::componentTileRadius, s));
  row->setFlexGrow(1.0F);
  card.addChild(std::move(row));
}

std::unique_ptr<Button> QuickPage::makeToggleRow(
    ToggleRow& row, std::string_view detailTab, float iconTextGap, bool spinner
) {
  const float s = contentScale();
  auto container = std::make_unique<Button>();
  container->setVariant(ButtonVariant::Ghost);
  container->setDirection(FlexDirection::Horizontal);
  container->setAlign(FlexAlign::Center);
  container->setPadding(0.0F);
  container->setMinHeight(kRoundIcon * s);
  container->setGap(iconTextGap * s);
  container->setContentAlign(ButtonContentAlign::Start);
  Shortcut* shortcut = row.shortcut.get();
  // The round icon toggles; the rest of a row with a detail page opens it (macOS / iOS Control Center), so a tap on
  // the name never turns Wi-Fi off. An empty detail tab means the card itself is the toggle.
  container->setOnClick([this, shortcut, tab = std::string(detailTab)] {
    if (m_swallowClick) {
      return;
    }
    if (!tab.empty()) {
      m_openTab(tab);
    } else if (shortcut != nullptr) {
      shortcut->onClick();
    }
  });
  const std::string glyph = !row.imagePath.empty()
      ? std::string()
      : (!row.glyph.empty() ? row.glyph : std::string(shortcut != nullptr ? shortcut->currentIcon() : ""));
  auto icon = makeGlyphButton(row.icon, glyph, s, [this, shortcut, tab = std::string(detailTab)] {
    if (m_swallowClick) {
      return;
    }
    if (shortcut != nullptr) {
      shortcut->onClick();
    } else if (!tab.empty()) {
      m_openTab(tab);
    }
  });
  if (!row.imagePath.empty()) {
    const float px = Tokens::componentRoundIconGlyph * s;
    auto img = std::make_unique<Image>();
    img->setFit(ImageFit::Contain);
    img->setHitTestVisible(false);
    img->setSize(px, px);
    img->setAsyncReadyCallback([] { PanelManager::instance().requestRedraw(); });
    row.image = img.get();
    icon->addChild(std::move(img));
  }
  icon->setZIndex(kAboveCardArea);
  icon->setStateFillless(true);
  // The tile is one focus stop (rulebook 11): Space toggles through the icon, Enter opens the detail.
  icon->inputArea()->setFocusable(false);
  Button* body = container.get();
  // The pager clips at the tile edge, so an outset ring would lose its outer edges.
  body->setFocusRingInset(true);
  auto pressCard = attachCardMotion(
      *container, panelCardOpacity(), s, icon.get(),
      [this, body](float x, float y, bool pressed) { tilePress(body, x, y, pressed); }
  );
  attachTileDrag(*icon, std::move(pressCard));
  container->setOnPointerMotion([this, body](float x, float y) { tileMotion(body, x, y); });
  container->addChild(std::move(icon));

  auto text = std::make_unique<Flex>();
  text->setDirection(FlexDirection::Vertical);
  text->setAlign(FlexAlign::Start);
  text->setFlexGrow(1.0F);
  text->setFlexShrink(1.0F);
  text->addChild(makeLabel(row.title, Tokens::typeHeadline, s, ColorRole::Label1));
  text->addChild(makeLabel(row.subtitle, Tokens::typeFootnote, s, ColorRole::Label2));
  row.title->setEllipsize(TextEllipsize::End);
  row.subtitle->setEllipsize(TextEllipsize::End);
  container->addChild(std::move(text));
  if (!detailTab.empty()) {
    auto more = std::make_unique<Glyph>();
    more->setGlyph(Style::rtl() ? "chevron-left" : "chevron-right");
    more->setGlyphSize(kChevronGlyph * s);
    more->setColor(colorSpecFromRole(ColorRole::Label2));
    container->addChild(std::move(more));
  }
  if (spinner) {
    auto spinner = std::make_unique<Spinner>();
    spinner->setSpinnerSize(kChevronGlyph * 1.5F * s);
    spinner->setVisible(false);
    row.spinner = spinner.get();
    container->addChild(std::move(spinner));
  }
  row.body = container.get();
  if (!detailTab.empty()) {
    container->setOnRightClick([this, tab = std::string(detailTab)] { m_openTab(tab); });
  }
  return container;
}

void QuickPage::attachTileDrag(Button& button, std::function<void(bool)> pressCard) {
  Button* source = &button;
  button.setOnPress([this, source, pressCard](float x, float y, bool pressed) {
    tilePress(source, x, y, pressed);
    pressCard(pressed);
  });
  button.inputArea()->setOnCancel([this, source, pressCard] {
    tilePress(source, 0.0F, 0.0F, false);
    pressCard(false);
  });
  button.setOnPointerMotion([this, source](float x, float y) { tileMotion(source, x, y); });
}

// A press that moves sideways past the slop hands the gesture to the pager; the tile then does not toggle.
void QuickPage::tilePress(Button* button, float x, float y, bool pressed) {
  if (m_pager == nullptr) {
    return;
  }
  m_holdTimer.stop();
  if (!pressed && m_tileDragging) {
    m_pager->dragEnd(); // also when edit mode started mid-drag
  }
  if (m_editing) {
    m_tileDragging = false;
    m_tileSource = nullptr;
    return;
  }
  if (pressed) {
    m_tileSource = button;
    m_tileDragging = false;
    m_swallowClick = false;
    m_tilePressX = offsetIn(button, m_pager, false) + x;
    m_tilePressY = offsetIn(button, m_pager, true) + y;
    // A round tile toggles anywhere, so its page opens from a hold (and from right-click and the Menu key).
    const auto row = std::ranges::find_if(m_extras, [button](const ToggleRow& tile) {
      return tile.body == button || tile.icon == button;
    });
    if (row != m_extras.end() && row->drop && !row->detail.empty()) {
      m_holdTimer.start(kTileHold, [this, detail = row->detail] {
        if (m_tileSource != nullptr && !m_tileDragging) {
          m_swallowClick = true;
          m_openTab(detail);
        }
      });
    }
    return;
  }
  m_tileDragging = false;
  m_tileSource = nullptr;
}

void QuickPage::tileMotion(Button* button, float x, float y) {
  if (m_tileSource != button || m_editing || m_pager == nullptr) {
    return;
  }
  const float position = offsetIn(button, m_pager, false) + x;
  if (!m_tileDragging) {
    const float dx = position - m_tilePressX;
    const float dy = offsetIn(button, m_pager, true) + y - m_tilePressY;
    if (std::hypot(dx, dy) >= kTileDragSlop * contentScale()) {
      m_holdTimer.stop();
    }
    if (std::abs(dx) < kTileDragSlop * contentScale() || std::abs(dx) < std::abs(dy)) {
      return;
    }
    m_tileDragging = true;
    m_swallowClick = true;
    m_pager->dragBegin(position);
  }
  m_pager->dragMove(position);
}

std::unique_ptr<Button> QuickPage::makeTileRow(std::string_view type, bool wide) {
  ToggleRow row;
  row.id = std::string(type);
  row.shortcut = ShortcutRegistry::create(type, m_services.shortcutServices());
  if (row.shortcut == nullptr) {
    return nullptr;
  }
  if (type == "notification") {
    row.glyph = "moon";
  } else if (type == "lid_keep_awake") {
    const std::filesystem::path svg = paths::assetPath("icons/laptop-lid.svg");
    std::error_code ec;
    if (std::filesystem::exists(svg, ec)) {
      row.imagePath = svg.string();
    }
  }
  const std::string_view detail = detailFor(type);
  auto button = makeToggleRow(row, wide ? detail : std::string_view{}, Tokens::componentTileGap, wide && type == "wifi");
  row.title->setText(type == "notification" ? i18n::tr("control-center.quick.focus")
                     : type == "dark_mode"  ? i18n::tr("control-center.quick.dark-mode")
                                            : row.shortcut->defaultLabel());
  row.detail = std::string(detail);
  if (!wide && !detail.empty()) {
    button->setOnRightClick([this, tab = row.detail] { m_openTab(tab); });
  }
  m_extras.push_back(std::move(row));
  return button;
}

std::unique_ptr<Flex> QuickPage::makeTile(const quick_tiles::Tile& tile) {
  return tile.wide ? makeWideTile(tile.id) : makeDropTile(tile.id);
}

std::unique_ptr<Flex> QuickPage::makeWideTile(std::string_view type) {
  auto row = makeTileRow(type, true);
  if (row == nullptr) {
    return nullptr;
  }
  const float s = contentScale();
  const float radius = Style::pillRadius(Tokens::componentTileHeight * s, Tokens::componentTileHeight * s);
  Button* body = row.get();
  auto card = makeCard(true);
  card->setFlexGrow(1.0F);
  addSingleRow(*card, std::move(row));
  card->setRadius(radius);
  card->setGlassPiece(radius);
  body->setRadius(radius);
  body->setPadding((Tokens::componentTileHeight - kRoundIcon) * s * 0.5F);
  body->setGap(Tokens::spaceP8 * s);
  m_extras.back().card = card.get();
  return card;
}

std::unique_ptr<Flex> QuickPage::makeDropTile(std::string_view type) {
  auto row = makeTileRow(type, false);
  if (row == nullptr) {
    return nullptr;
  }
  const float s = contentScale();
  Button* body = row.get();
  ToggleRow& tile = m_extras.back();
  tile.drop = true;
  if (Node* text = tile.title->parent(); text != nullptr) {
    text->setVisible(false);
    text->setParticipatesInLayout(false);
  }
  auto card = makeCard(true);
  addSingleRow(*card, std::move(row));
  // The toggle fills the whole drop, so its on state colours the drop (concept C), not a disc inside it.
  body->setPadding(0.0F);
  tile.icon->setGlyphSize(Tokens::componentTileDropGlyph * s);
  if (tile.image != nullptr) {
    const float px = Tokens::componentTileDropGlyph * s;
    tile.image->setSize(px, px);
  }
  tile.card = card.get();
  sizeDrop(tile, Tokens::componentTileHeight * s);
  return card;
}

void QuickPage::sizeDrop(ToggleRow& tile, float size) {
  if (tile.card == nullptr || tile.dropSize == size) {
    return;
  }
  tile.dropSize = size;
  tile.card->setMinWidth(size);
  tile.card->setMaxWidth(size);
  tile.card->setMinHeight(size);
  tile.card->setMaxHeight(size);
  const float radius = Style::pillRadius(size, size);
  tile.card->setRadius(radius);
  tile.card->setGlassPiece(radius);
  tile.body->setMinHeight(size);
  tile.body->setRadius(radius);
  tile.icon->setControlHeight(size);
  tile.icon->setMinWidth(size);
  tile.icon->setRadius(radius);
}

std::unique_ptr<Flex> QuickPage::makeMixerRow(
    Slider*& slider, std::unique_ptr<Node> icon, std::unique_ptr<Node> trailer
) {
  const float s = contentScale();
  auto row = std::make_unique<Flex>();
  row->setDirection(FlexDirection::Horizontal);
  row->setAlign(FlexAlign::Center);
  row->setGap(Tokens::componentMixerIconGap * s);
  row->setMinHeight(Tokens::componentMixerRow * s);
  row->addChild(std::move(icon));

  auto bar = std::make_unique<Slider>();
  bar->setRange(0.0, 1.0);
  bar->setStep(0.01);
  bar->setControlHeight(Tokens::componentMixerRow * s);
  bar->setTrackHeight(Tokens::componentMixerTrack * s);
  bar->setThumbSize(Tokens::componentMixerKnob * s);
  bar->setThumbPressScale(Tokens::componentMixerKnobDrag / Tokens::componentMixerKnob);
  bar->setColors(ColorRole::Accent, ColorRole::SliderTrack);
  bar->setFlexGrow(1.0F);
  slider = bar.get();
  row->addChild(std::move(bar));
  row->addChild(std::move(trailer));
  return row;
}

std::unique_ptr<Flex> QuickPage::makeMediaTile() {
  const float s = contentScale();
  const float radius = control_center::deviceCardRadius(s);
  auto media = makeCard();
  media->setDirection(FlexDirection::Horizontal);
  media->setAlign(FlexAlign::Center);
  media->setGap(Tokens::componentTileGap * s);
  m_mediaCard = media.get();
  media->setRadius(radius);
  media->setGlassPiece(radius);
  media->setClipRadii(radius);
  media->setMinHeight(Tokens::componentMediaHeight * s);
  media->setMaxHeight(Tokens::componentMediaHeight * s);

  // fill_3 shows while there is no artwork; at half width the play button sits over the art.
  const float art = Tokens::componentNowArt * s;
  const float artRadius = Style::scaledRadius(Tokens::componentNowArtRadius, s);
  auto artBox = std::make_unique<Flex>();
  artBox->setFill(colorSpecFromRole(ColorRole::Fill3));
  artBox->setRadius(artRadius);
  artBox->setMinWidth(art);
  artBox->setMaxWidth(art);
  artBox->setMinHeight(art);
  artBox->setMaxHeight(art);
  artBox->setAlign(FlexAlign::Center);
  artBox->setJustify(FlexJustify::Center);
  auto artImage = std::make_unique<Image>();
  artImage->setFit(ImageFit::Cover);
  artImage->setRadius(artRadius);
  artImage->setSize(art, art);
  artImage->setParticipatesInLayout(false);
  m_mediaArt = artImage.get();
  artBox->addChild(std::move(artImage));
  auto artPlay = makeGlyphButton(m_artPlayButton, "player-play", s, [this] {
    if (m_services.mpris != nullptr) {
      m_services.mpris->playPauseActive();
    }
  }, Tokens::componentNowPlay, ButtonVariant::Default);
  Button::ButtonPalette disc;
  disc.normal = {.bg = colorSpecFromRole(ColorRole::Label1), .border = clearColorSpec(),
                 .label = colorSpecFromRole(ColorRole::View)};
  disc.hover = disc.normal;
  disc.pressed = disc.normal;
  disc.pressed.bg = colorSpecFromRole(ColorRole::Label2);
  disc.disabled = disc.normal;
  disc.disabled.bg = colorSpecFromRole(ColorRole::Label3);
  m_artPlayButton->setCustomPalette(disc);
  m_artPlayButton->setVisible(false);
  artBox->addChild(std::move(artPlay));
  media->addChild(std::move(artBox));

  // The song opens the media page: seeking, shuffle, the other players.
  auto mediaText = std::make_unique<Button>();
  mediaText->setVariant(ButtonVariant::Ghost);
  mediaText->setStateFillless(true);
  mediaText->setPadding(0.0F);
  mediaText->setGap(0.0F);
  mediaText->setMinHeight(art);
  mediaText->setJustify(FlexJustify::Center);
  mediaText->setOnClick([this] { m_openTab("detail-media"); });
  mediaText->setDirection(FlexDirection::Vertical);
  mediaText->setAlign(FlexAlign::Start);
  mediaText->setFlexGrow(1.0F);
  mediaText->setFlexShrink(1.0F);
  mediaText->addChild(makeLabel(m_mediaTitle, Tokens::typeHeadline, s, ColorRole::Label1));
  mediaText->addChild(makeLabel(m_mediaArtist, Tokens::typeFootnote, s, ColorRole::Label2));
  m_mediaTitle->setEllipsize(TextEllipsize::End);
  m_mediaArtist->setEllipsize(TextEllipsize::End);
  media->addChild(std::move(mediaText));

  // Bare glyphs; each button is glyph + gap wide, so glyph centers sit glyph + controls_gap apart as in the reference.
  TOKENS_LIVE(kMediaControl, Tokens::componentRoundIconGlyph + Tokens::componentMediaControlsGap);
  auto controls = std::make_unique<Flex>();
  controls->setDirection(FlexDirection::Horizontal);
  controls->setAlign(FlexAlign::Center);
  controls->addChild(makeGlyphButton(m_mediaKeys[0], "player-skip-back", s, [this] {
    if (m_services.mpris != nullptr) {
      m_services.mpris->previousActive();
    }
  }, kMediaControl, ButtonVariant::Ghost));
  controls->addChild(makeGlyphButton(m_mediaKeys[1], "player-play", s, [this] {
    if (m_services.mpris != nullptr) {
      m_services.mpris->playPauseActive();
    }
  }, kMediaControl, ButtonVariant::Ghost));
  controls->addChild(makeGlyphButton(m_mediaKeys[2], "player-skip-forward", s, [this] {
    if (m_services.mpris != nullptr) {
      m_services.mpris->nextActive();
    }
  }, kMediaControl, ButtonVariant::Ghost));
  m_playButton = m_mediaKeys[1];
  m_mediaKeys[0]->accessibleState().name = i18n::tr("desktop-widgets.cards.music.previous");
  m_mediaKeys[2]->accessibleState().name = i18n::tr("desktop-widgets.cards.music.next");
  m_mediaControls = controls.get();
  media->addChild(std::move(controls));

  auto progress = std::make_unique<Box>();
  progress->setFill(colorSpecFromRole(ColorRole::Label1));
  progress->setParticipatesInLayout(false);
  progress->setHitTestVisible(false);
  progress->setVisible(false);
  m_mediaProgress = progress.get();
  media->addChild(std::move(progress));
  return media;
}

std::unique_ptr<Flex> QuickPage::makePhoneTile() {
  const float s = contentScale();
  const float radius = control_center::deviceCardRadius(s);
  auto phone = makeCard();
  m_phoneCard = phone.get();
  phone->setRadius(radius);
  phone->setGlassPiece(radius);
  phone->setPadding(0.0F);
  phone->setMinHeight(Tokens::componentMediaHeight * s);
  phone->setMaxHeight(Tokens::componentMediaHeight * s);

  auto body = std::make_unique<Button>();
  body->setVariant(ButtonVariant::Ghost);
  body->setDirection(FlexDirection::Horizontal);
  body->setAlign(FlexAlign::Center);
  body->setContentAlign(ButtonContentAlign::Start);
  body->setPadding(Tokens::componentTilePadding * s);
  body->setGap(Tokens::componentTileGap * s);
  body->setRadius(radius);
  body->setFlexGrow(1.0F);
  body->setFocusRingInset(true);
  body->setOnClick([this] { m_openTab("detail-phone"); });
  body->setOnRightClick([this] { m_openTab("detail-phone"); });
  m_phoneBody = body.get();

  Button* phoneIcon = nullptr;
  auto icon = makeGlyphButton(phoneIcon, "device-mobile", s, {}, kRoundIcon, ButtonVariant::Primary);
  phoneIcon->inputArea()->setFocusable(false);
  attachCardMotion(*body, panelCardOpacity(), s, phoneIcon);
  // Half width the body is the one focus stop; at full width the buttons on it are.
  body->inputArea()->setFocusable(false);
  body->addChild(std::move(icon));

  auto phoneText = std::make_unique<Flex>();
  phoneText->setDirection(FlexDirection::Vertical);
  phoneText->setAlign(FlexAlign::Start);
  phoneText->setFlexGrow(1.0F);
  phoneText->setFlexShrink(1.0F);
  phoneText->addChild(makeLabel(m_phoneName, Tokens::typeHeadline, s, ColorRole::Label1));
  phoneText->addChild(makeLabel(m_phoneStatus, Tokens::typeFootnote, s, ColorRole::Label2));
  m_phoneName->setEllipsize(TextEllipsize::End);
  m_phoneStatus->setEllipsize(TextEllipsize::End);
  body->addChild(std::move(phoneText));

  auto actions = std::make_unique<Flex>();
  actions->setDirection(FlexDirection::Horizontal);
  actions->setAlign(FlexAlign::Center);
  actions->setGap(Tokens::componentRoundIconActionGap * s);
  actions->setZIndex(kAboveCardArea);
  actions->addChild(makeGlyphButton(m_phoneKeys[0], "bell-ringing", s, [this] {
    if (m_phoneRing != nullptr) {
      m_phoneRing->onClick();
    }
  }, Tokens::componentRoundIconAction));
  actions->addChild(makeGlyphButton(m_phoneKeys[1], "screen-share", s, [this] {
    if (m_services.link != nullptr && !m_phoneId.empty()) {
      m_services.link->mirror(m_phoneId);
    }
  }, Tokens::componentRoundIconAction));
  m_phoneActions = actions.get();
  body->addChild(std::move(actions));

  Button* unused = nullptr;
  auto phoneOpen = makeGlyphButton(unused, "chevron-right", s, [this] { m_openTab("detail-phone"); }, kChevronHit,
                                   ButtonVariant::Ghost);
  phoneOpen->setGlyphSize(kChevronGlyph * s);
  phoneOpen->setZIndex(kAboveCardArea);
  if (phoneOpen->inputArea() != nullptr) {
    constexpr float kOutset = 6.0F;
    phoneOpen->inputArea()->setHitTestOutset({.left = kOutset * s, .top = kOutset * s, .right = kOutset * s, .bottom = kOutset * s});
  }
  if (phoneOpen->glyph() != nullptr) {
    phoneOpen->glyph()->setColor(colorSpecFromRole(ColorRole::Label3));
  }
  m_phoneKeys[2] = phoneOpen.get();
  body->addChild(std::move(phoneOpen));
  phone->addChild(std::move(body));
  return phone;
}

std::unique_ptr<Flex> QuickPage::create() {
  const float s = contentScale();
  m_extras.clear();
  m_editing = false;
  m_dragIndex = -1;
  m_pressedIndex = -1;
  m_pressedBadge = false;
  m_tileSource = nullptr;
  m_tileDragging = false;
  m_swallowClick = false;
  m_flipFrom.clear();
  m_galleryTitle = nullptr;
  m_editHint = nullptr;
  m_staggerPending = true;
  m_editMotion.clear();
  m_editReflowPending = false;
  m_editRebuildPending = false;
  m_editArea = nullptr;
  m_galleryArea = nullptr;
  m_editCards.clear();
  m_liftShadow = nullptr;
  m_editGridCells = {};
  m_galleryGridCells = {};
  m_pageGridCells = {};
  m_editScroll = nullptr;
  m_galleryIds.clear();
  m_galleryCards.clear();
  m_editOrder.clear();
  m_page = 0;
  m_pageStep = 0.0F;
  auto root = std::make_unique<Flex>();
  m_root = root.get();
  root->setDirection(FlexDirection::Vertical);
  root->setAlign(FlexAlign::Stretch);
  root->setGap(Tokens::componentSheetGap * s);

  m_pages.clear();
  m_dots.clear();
  m_pager = nullptr;
  auto pager = std::make_unique<ScrollView>();
  pager->setOrientation(ScrollOrientation::Horizontal);
  pager->setScrollbarVisible(false);
  pager->setViewportPaddingH(0.0F);
  pager->setViewportPaddingV(0.0F);
  pager->setContentScale(s);
  pager->setOnScrollChanged([this](float offset) { refreshDots(offset); });
  m_pager = pager.get();
  Flex* strip = pager->content();
  strip->setDirection(FlexDirection::Horizontal);
  strip->setAlign(FlexAlign::Stretch);
  strip->setGap(2.0F * Tokens::componentSheetPadding * s);
  root->addChild(std::move(pager));
  root->addChild(makeDots());
  buildPages(tileOrder());

  m_profile = ShortcutRegistry::create("power_profile", m_services.shortcutServices());

  const float cardRadius = control_center::deviceCardRadius(s);
  auto mixer = makeCard();
  m_mixerCard = mixer.get();
  mixer->setRadius(cardRadius);
  mixer->setGlassPiece(cardRadius);
  mixer->setPadding(
      Tokens::componentMixerPaddingV * s, Tokens::componentMixerPaddingH * s, Tokens::componentMixerPaddingV * s,
      Tokens::componentMixerPaddingH * s
  );
  mixer->setGap(Tokens::componentMixerRowGap * s);

  // The icon toggles automatic brightness; it shows the auto symbol while that runs.
  const float iconGlyph = Tokens::componentTileDropGlyph * s;
  auto brightnessIcon = std::make_unique<Button>();
  brightnessIcon->setVariant(ButtonVariant::Ghost);
  brightnessIcon->setStateFillless(true);
  brightnessIcon->setJustify(FlexJustify::Center);
  brightnessIcon->setGlyph("sun");
  brightnessIcon->accessibleState().name = i18n::tr("settings.schema.services.automatic-brightness.label");
  brightnessIcon->setGlyphSize(iconGlyph);
  // Glyph-high, so the icon-only button squares to the glyph and the track starts where the volume row's does.
  brightnessIcon->setControlHeight(iconGlyph);
  brightnessIcon->setMinWidth(iconGlyph);
  brightnessIcon->setPadding(0.0F);
  brightnessIcon->setOnClick([this] {
    if (m_services.config != nullptr) {
      m_services.config->setOverride(
          {"brightness", "automatic"}, !brightnessSettings(m_services.config->config()).automatic
      );
    }
  });
  const float iconOutset = Tokens::componentMixerIconGap * 0.5F * s;
  const float rowOutset = (Tokens::componentMixerRow - Tokens::componentTileDropGlyph) * 0.5F * s;
  brightnessIcon->inputArea()->setHitTestOutset(
      {.left = iconOutset, .top = rowOutset, .right = iconOutset, .bottom = rowOutset}
  );
  brightnessIcon->inputArea()->setFocusable(false);
  m_brightnessIcon = brightnessIcon.get();
  auto brightnessValue = std::make_unique<Button>();
  brightnessValue->setVariant(ButtonVariant::Tonal);
  brightnessValue->setControlHeight(Tokens::componentMixerChip * s);
  brightnessValue->setRadius(Tokens::componentMixerChip * 0.5F * s);
  brightnessValue->setPadding(0.0F, Tokens::componentButtonInsetS * s, 0.0F, Tokens::componentButtonInsetS * s);
  brightnessValue->setGap(Tokens::spaceP4 * s);
  brightnessValue->setGlyph("device-desktop");
  brightnessValue->setGlyphSize(Tokens::componentRoundIconGlyph * s);
  brightnessValue->setFontSize(Tokens::typeFootnote.size * s);
  brightnessValue->setText(percent(1.0F));
  brightnessValue->label()->setFontFeatures("tnum");
  brightnessValue->label()->setMinWidth(Tokens::componentMixerValue * s); // the slider keeps its length
  brightnessValue->label()->setTextAlign(TextAlign::End);
  brightnessValue->setTooltip(i18n::tr("control-center.detail.display.title"));
  brightnessValue->setOnClick([this] { m_openTab("detail-display"); });
  m_brightnessValue = brightnessValue.get();
  auto brightness = makeMixerRow(m_brightnessSlider, std::move(brightnessIcon), std::move(brightnessValue));
  m_brightnessRow = brightness.get();
  m_brightnessSlider->accessibleState().name = i18n::tr("control-center.detail.display.brightness");
  m_brightnessSlider->setOnValueChanged([this](double value) {
    if (m_syncingSliders) {
      return;
    }
    if (m_services.brightness == nullptr) {
      return;
    }
    for (const BrightnessDisplay& display : m_services.brightness->displays()) {
      if (display.controllable) {
        m_services.brightness->setBrightness(display.id, static_cast<float>(value));
      }
    }
    m_brightnessValue->setText(percent(static_cast<float>(value)));
  });
  mixer->addChild(std::move(brightness));

  auto volumeIcon = std::make_unique<Glyph>();
  volumeIcon->setGlyph("volume");
  volumeIcon->setGlyphSize(iconGlyph);
  volumeIcon->setColor(colorSpecFromRole(ColorRole::Label1));
  m_volumeIcon = volumeIcon.get();
  auto chip = std::make_unique<Button>();
  chip->setVariant(ButtonVariant::Tonal);
  chip->setControlHeight(Tokens::componentMixerChip * s);
  chip->setRadius(Tokens::componentMixerChip * 0.5F * s);
  chip->setPadding(0.0F, Tokens::componentButtonInsetS * s, 0.0F, Tokens::componentButtonInsetS * s);
  chip->setGap(Tokens::spaceP4 * s);
  chip->setMaxWidth(Tokens::componentMixerChipMax * s);
  chip->setFlexShrink(1.0F);
  chip->setGlyph("device-speaker");
  chip->setGlyphSize(Tokens::componentRoundIconGlyph * s);
  chip->setFontSize(Tokens::typeFootnote.size * s);
  chip->setOnClick([this] { m_openTab("detail-sound"); });
  m_volumeChip = chip.get();
  auto volume = makeMixerRow(m_volumeSlider, std::move(volumeIcon), std::move(chip));
  m_volumeRow = volume.get();
  m_volumeSlider->accessibleState().name = i18n::tr("settings.widgets.types.volume");
  m_volumeSlider->setOnValueChanged([this](double value) {
    if (m_syncingSliders) {
      return;
    }
    if (m_services.audio != nullptr) {
      if (const AudioNode* sink = m_services.audio->defaultSink(); sink != nullptr) {
        showVolumeIcon(*sink, static_cast<float>(value));
        m_services.audio->setSinkVolume(sink->id, static_cast<float>(value));
      }
    }
  });
  mixer->addChild(std::move(volume));
  root->addChild(std::move(mixer));

  m_volumeChipText.clear();
  m_nowHalf = false;
  auto now = std::make_unique<Flex>();
  now->setDirection(FlexDirection::Horizontal);
  now->setAlign(FlexAlign::Stretch);
  now->setGap(Tokens::componentSheetGap * s);
  m_nowRow = now.get();
  now->addChild(makeMediaTile());
  now->addChild(makePhoneTile());
  m_halfKeys = {m_artPlayButton, m_phoneBody, nullptr};
  root->addChild(std::move(now));

  root->addChild(makeFooter());
  m_normalParts.clear();
  for (const auto& child : root->children()) {
    m_normalParts.push_back(child.get());
  }
  buildEditParts(*root);

  return root;
}

std::unique_ptr<Flex> QuickPage::makeDots() {
  const float s = contentScale();
  auto row = std::make_unique<Flex>();
  row->setDirection(FlexDirection::Horizontal);
  row->setAlign(FlexAlign::Center);
  row->setJustify(FlexJustify::Center);
  row->setGap(Tokens::componentPageDotsGap * s);
  row->setMinHeight(Tokens::componentPageDotsRow * s);
  m_dotsRow = row.get();
  return row;
}

void QuickPage::fillDots(std::size_t pages) {
  const float s = contentScale();
  const float kDot = Tokens::componentPageDotsDot;
  const float kDotGap = Tokens::componentPageDotsGap;
  while (!m_dotsRow->children().empty()) {
    m_dotsRow->removeChild(m_dotsRow->children().back().get());
  }
  m_dots.clear();
  m_dotsRow->setVisible(pages > 1);
  for (std::size_t i = 0; i < pages; ++i) {
    auto dot = std::make_unique<Flex>();
    dot->setMinWidth(kDot * s);
    dot->setMinHeight(kDot * s);
    // The dots lie on the bare desktop, where white alone does not show on white.
    const float ring = Style::borderWidth * s;
    dot->addChild(ui::box({
        .fill = colorSpecFromRole(ColorRole::Shadow, 0.5F),
        .radius = kDot * 0.5F * s + ring,
        .width = kDot * s + ring + ring,
        .height = kDot * s + ring + ring,
        .participatesInLayout = false,
        .configure = [ring](Box& box) { box.setPosition(-ring, -ring); },
    }));
    dot->addChild(ui::box({
        .out = &m_dots.emplace_back(),
        .radius = kDot * 0.5F * s,
        .width = kDot * s,
        .height = kDot * s,
        .participatesInLayout = false,
    }));
    auto area = std::make_unique<InputArea>();
    area->setParticipatesInLayout(false);
    area->setFrameSize(kDot * s, kDot * s);
    area->setHitTestOutset({.left = kDotGap * 0.5F * s, .top = 6.0F * s, .right = kDotGap * 0.5F * s, .bottom = 6.0F * s});
    area->setOnClick([this, i](const InputArea::PointerData&) { goToPage(i); });
    dot->addChild(std::move(area));
    m_dotsRow->addChild(std::move(dot));
  }
  colorDots();
}

void QuickPage::colorDots() {
  for (std::size_t i = 0; i < m_dots.size(); ++i) {
    m_dots[i]->setFill(colorSpecFromRole(i == m_page ? ColorRole::Label1 : ColorRole::Label3));
  }
}

void QuickPage::goToPage(std::size_t page) {
  if (m_pager != nullptr && m_pageStep > 0.0F && page < m_pages.size()) {
    m_pager->scrollToPage(page);
  }
}

const std::vector<std::string>& QuickPage::tileOrderDefault() {
  // Page 1: the controls with a page behind them as pills (concept-c.html:165-175 opens with Wi-Fi and Bluetooth), then
  // the plain toggles and actions as drops. Page 2 follows the same way.
  static const std::vector<std::string> kDefault = {
      "wifi",     "bluetooth", "notification",  "nightlight", "rotation_lock",   "dark_mode",       "airplane",
      "lid_keep_awake", "screen-record",
      "clipboard", "audio",    "caffeine",      "vpn",        "hotspot",    "power_profile",   "mic_mute",    "keyboard_layout", "screen_time",
      "wallpaper", "system"};
  return kDefault;
}

const std::vector<std::string>& QuickPage::tileIdsAll() {
  static const std::vector<std::string> kAll = [] {
    std::vector<std::string> ids = tileOrderDefault();
    ids.insert(ids.end(), {"room_light", "weather", "session"});
    return ids;
  }();
  return kAll;
}

std::vector<quick_tiles::Tile> QuickPage::savedTileOrder() const {
  const auto* config = m_services.config;
  const auto& stored =
      config != nullptr ? controlCenterSettings(config->config()).quickTiles : std::vector<std::string>{};
  std::vector<quick_tiles::Tile> order;
  for (const std::string& entry : stored.empty() ? tileOrderDefault() : stored) {
    if (quick_tiles::Tile tile = quick_tiles::parse(entry); !std::ranges::contains(order, tile.id, &quick_tiles::Tile::id)) {
      order.push_back(std::move(tile));
    }
  }
  return order;
}

std::vector<quick_tiles::Tile> QuickPage::tileOrder() const {
  std::vector<quick_tiles::Tile> order = savedTileOrder();
  std::erase_if(order, [this](const quick_tiles::Tile& tile) { return !tileAvailable(tile.id); });
  if (order.empty()) {
    for (const std::string& id : tileOrderDefault()) {
      if (tileAvailable(id)) {
        order.push_back(quick_tiles::parse(id));
      }
    }
  }
  return order;
}

bool QuickPage::tileAvailable(std::string_view id) const {
  if (id == "airplane") {
    return hasRfkillRadios();
  }
  if (id == "hotspot") {
    return m_services.hotspot != nullptr;
  }
  if (id == "vpn") {
    // Only once a VPN is set up: an empty control would lead nowhere.
    return m_services.network != nullptr && !m_services.network->vpnConnections().empty();
  }
  if (id == "nightlight") {
    return m_services.nightLight != nullptr;
  }
  if (id == "caffeine" || id == "lid_keep_awake") {
    return m_services.idleInhibitor != nullptr;
  }
  if (id == "rotation_lock") {
    // Only on a computer that can tell which way it is held.
    return m_services.rotationLock != nullptr && m_services.rotationLock->available();
  }
  if (id == "screen-record") {
    return m_services.screenRecorder != nullptr;
  }
  if (id == "mic_mute") {
    return m_services.audio != nullptr && m_services.audio->defaultSource() != nullptr;
  }
  if (id == "audio") {
    return m_services.audio != nullptr && m_services.audio->defaultSink() != nullptr;
  }
  if (id == "power_profile") {
    return m_services.powerProfiles != nullptr && !m_services.powerProfiles->activeProfile().empty();
  }
  if (id == "weather" && m_services.weather == nullptr) {
    return false;
  }
  if (id == "keyboard_layout" || id == "room_light") {
    return m_services.platform != nullptr && m_services.config != nullptr;
  }
  return std::ranges::contains(tileIdsAll(), id)
      && (m_services.config == nullptr || ShortcutRegistry::isAvailable(id, m_services.config->config()));
}

std::vector<std::unique_ptr<Flex>> QuickPage::layCells(
    const std::vector<quick_tiles::Tile>& tiles, std::vector<std::unique_ptr<Flex>> cells, FlexAlign rowAlign,
    GridCells& grid
) {
  const float s = contentScale();
  std::vector<std::unique_ptr<Flex>> pages;
  std::vector<std::array<Flex*, quick_tiles::kHalves>> rows; // of the page in progress
  std::vector<Flex*> rounds;                                 // halves that hold round tiles
  const std::vector<quick_tiles::Place> places = quick_tiles::place(tiles);
  for (std::size_t i = 0; i < cells.size() && i < places.size(); ++i) {
    const quick_tiles::Place& at = places[i];
    if (at.page >= pages.size()) {
      auto page = std::make_unique<Flex>();
      page->setDirection(FlexDirection::Vertical);
      page->setAlign(FlexAlign::Stretch);
      page->setGap(Tokens::componentSheetGap * s);
      pages.push_back(std::move(page));
      rows.clear();
    }
    while (rows.size() <= at.row) {
      auto row = std::make_unique<Flex>();
      row->setDirection(FlexDirection::Horizontal);
      row->setAlign(rowAlign);
      row->setGap(Tokens::componentSheetGap * s);
      std::array<Flex*, quick_tiles::kHalves> halves{};
      for (Flex*& half : halves) {
        auto cell = std::make_unique<Flex>();
        cell->setDirection(FlexDirection::Horizontal);
        cell->setAlign(rowAlign);
        cell->setJustify(FlexJustify::SpaceBetween);
        half = cell.get();
        grid.halves.push_back(cell.get());
        row->addChild(std::move(cell));
      }
      rows.push_back(halves);
      pages.back()->addChild(std::move(row));
    }
    Flex* half = rows[at.row][at.half];
    if (tiles[i].wide) {
      cells[i]->setFlexGrow(1.0F);
    } else if (half->children().empty()) {
      rounds.push_back(half);
    }
    half->addChild(std::move(cells[i]));
  }
  // Empty slots keep a half that is not full on the columns of the others.
  for (Flex* half : rounds) {
    while (half->children().size() < quick_tiles::kRoundPerHalf) {
      auto slot = std::make_unique<Flex>();
      grid.slots.push_back(slot.get());
      half->addChild(std::move(slot));
    }
  }
  return pages;
}

void QuickPage::buildPages(const std::vector<quick_tiles::Tile>& order) {
  Flex* strip = m_pager->content();
  while (!strip->children().empty()) {
    strip->removeChild(strip->children().back().get());
  }
  m_pages.clear();
  m_pageGridCells = {};
  m_extras.clear();
  std::vector<quick_tiles::Tile> built;
  std::vector<std::unique_ptr<Flex>> cards;
  for (const quick_tiles::Tile& tile : order) {
    if (auto card = tileAvailable(tile.id) ? makeTile(tile) : nullptr; card != nullptr) {
      built.push_back(tile);
      cards.push_back(std::move(card));
    }
  }
  const std::vector<quick_tiles::Place> places = quick_tiles::place(built);
  for (std::size_t i = 0; i < m_extras.size() && i < places.size(); ++i) {
    m_extras[i].page = places[i].page;
  }
  auto pages = layCells(built, std::move(cards), FlexAlign::Center, m_pageGridCells);
  // A row of drops is as high as a row with a pill, so the sheet keeps its height whatever the pages hold.
  for (Flex* half : m_pageGridCells.halves) {
    half->setMinHeight(Tokens::componentTileHeight * contentScale());
  }
  for (auto& page : pages) {
    m_pages.push_back(page.get());
    strip->addChild(std::move(page));
  }
  fillDots(m_pages.size());
}

std::unique_ptr<Flex> QuickPage::makeFooter() {
  const float s = contentScale();
  const float kFooterHeight = Tokens::componentRoundIconSize;
  auto footer = std::make_unique<Flex>();
  footer->setDirection(FlexDirection::Horizontal);
  footer->setAlign(FlexAlign::Center);
  footer->setMinHeight(kFooterHeight * s);
  footer->setGap(Tokens::componentSheetGap * s);
  const float footPill = kFooterHeight * s * 0.5F;
  // Battery and power profile share one glass pill at the start; the round buttons end the row.
  auto status = std::make_unique<Flex>();
  status->setDirection(FlexDirection::Horizontal);
  status->setAlign(FlexAlign::Center);
  status->setGap(Tokens::spaceP8 * s);
  status->setMinHeight(kFooterHeight * s);
  status->setFlexShrink(1.0F);
  status->setClipChildren(true);
  status->setPadding(0.0F, Tokens::componentTilePadding * s, 0.0F, Tokens::componentTilePadding * s);
  styleGlassPiece(*status, footPill, s, panelCardOpacity());
  m_footer = footer.get();
  m_footerStatus = status.get();

  auto battery = std::make_unique<Flex>();
  battery->setDirection(FlexDirection::Horizontal);
  battery->setAlign(FlexAlign::Center);
  battery->setGap(Tokens::spaceP8 * s);
  battery->setFlexShrink(1.0F);
  battery->setMinWidth((Tokens::componentRoundIconGlyph + Tokens::spaceP8) * s);
  m_batteryBox = battery.get();
  auto batteryGlyph = std::make_unique<Glyph>();
  batteryGlyph->setGlyphSize(Tokens::componentRoundIconGlyph * s);
  batteryGlyph->setColor(colorSpecFromRole(ColorRole::Label2));
  m_batteryGlyph = batteryGlyph.get();
  battery->addChild(std::move(batteryGlyph));
  battery->addChild(makeLabel(m_batteryText, Tokens::typeFootnote, s, ColorRole::Label2));
  m_batteryText->setEllipsize(TextEllipsize::End);
  m_batteryText->setFlexShrink(1.0F);
  status->addChild(std::move(battery));

  auto profile = std::make_unique<Button>();
  // Plain footer text like the battery status, not a filled chip.
  profile->setVariant(ButtonVariant::Ghost);
  profile->setStateFillless(true);
  profile->setDirection(FlexDirection::Horizontal);
  profile->setAlign(FlexAlign::Center);
  profile->setPadding(0.0F);
  profile->setGap(Tokens::spaceP8 * s);
  profile->setOnClick([this] { m_openTab("detail-power"); });
  profile->setOnRightClick([this] {
    if (m_profile != nullptr) {
      m_profile->onClick();
    }
  });
  profile->setFlexShrink(1.0F);
  m_profileBox = profile.get();
  profile->addChild(makeLabel(m_profileText, Tokens::typeFootnote, s, ColorRole::Label2));
  m_profileText->setEllipsize(TextEllipsize::End);
  m_profileText->setFlexShrink(1.0F);
  status->addChild(std::move(profile));
  footer->addChild(std::move(status));
  auto actions = std::make_unique<Flex>();
  actions->setDirection(FlexDirection::Horizontal);
  actions->setAlign(FlexAlign::Center);
  actions->setJustify(FlexJustify::End);
  actions->setGap(Tokens::componentSheetGap * s);
  m_footerActions = actions.get();

  const auto iconButton = [&](Button*& out, std::string_view glyph, std::function<void()> click) {
    auto b = makeGlyphButton(out, glyph, s, std::move(click), kFooterHeight, ButtonVariant::Ghost);
    if (Style::compositorDrawsTint()) {
      b->setGlassPiece(footPill);
      actions->addChild(std::move(b));
    } else {
      auto piece = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center});
      styleGlassPiece(*piece, footPill, s, panelCardOpacity());
      b->setMinWidth(0.0F);
      b->setFlexGrow(1.0F);
      piece->addChild(std::move(b));
      actions->addChild(std::move(piece));
    }
  };
  iconButton(m_notificationsButton, "bell", [] { PanelManager::instance().togglePanel("notification-center"); });
  m_notificationsButton->setTooltip(i18n::tr("control-center.tabs.notifications"));
  {
    auto badge = ui::box({
        .out = &m_unreadBadge,
        .fill = colorSpecFromRole(ColorRole::Accent),
        .visible = false,
        .participatesInLayout = false,
    });
    badge->setHitTestVisible(false);
    badge->setZIndex(2);
    m_notificationsButton->addChild(std::move(badge));
  }
  iconButton(m_editButton, "pencil", [this] { setEditing(true); });
  m_editButton->setTooltip(i18n::tr("control-center.quick.edit-tooltip"));
  Button* settings = nullptr;
  iconButton(settings, "settings", [] { PanelManager::instance().openSettingsWindow({}, true); });
  settings->setTooltip(i18n::tr("control-center.quick.settings-tooltip"));
  Button* power = nullptr;
  iconButton(power, "shutdown", [this] {
    TooltipManager::instance().forceDestroy();
    // The power popover (proto overlays.js): Lock, Sleep, Log Out | Restart…, Shut Down….
    static constexpr std::array<std::string_view, 5> kActions{"lock", "suspend", "logout", "reboot", "shutdown"};
    const std::array<std::string, 5> labels{
        i18n::tr("control-center.power-menu.lock"), i18n::tr("control-center.power-menu.sleep"),
        i18n::tr("control-center.power-menu.log-out"), i18n::tr("control-center.power-menu.restart-menu"),
        i18n::tr("control-center.power-menu.shut-down-menu")};
    std::vector<ContextMenuControlEntry> entries;
    for (std::size_t i = 0; i < kActions.size(); ++i) {
      if (i == 3) {
        entries.push_back({.id = -1, .separator = true});
      }
      entries.push_back({.id = static_cast<std::int32_t>(i), .label = labels[i],
                         .glyph = std::string(i == 1 ? std::string_view("moon") : session_action::defaultGlyph(kActions[i]))});
    }
    PanelManager::instance().openPanelMenu(std::move(entries), *m_powerButton, Tokens::componentMenuFixedWidth * contentScale(),
                                           [services = m_services](std::int32_t id) {
                                             runSessionAction(std::string(kActions[static_cast<std::size_t>(id)]), services);
                                           });
  });
  m_powerButton = power;
  power->setTooltip(i18n::tr("control-center.power-menu.title"));
  footer->addChild(std::move(actions));
  return footer;
}

// Badge overhang and lift growth (about 7 px), rounded up to the 4 grid.
float QuickPage::editGridMargin() const { return Tokens::spaceP8 * contentScale(); }

void QuickPage::sizeFooter(float width) {
  const float s = contentScale();
  const float gap = Tokens::componentSheetGap * s;
  const float minStatus = (2.0F * Tokens::componentTilePadding + Tokens::componentRoundIconGlyph
                           + Tokens::spaceP8) * s;
  const QuickFooterLayout layout = quickFooterLayout(width, Tokens::componentRoundIconSize * s, gap,
      m_footerActions->children().size(), minStatus, m_batteryBox->visible() || m_profileBox->visible());
  m_footerStatus->setVisible(layout.showStatus);
  m_footer->setJustify(layout.showStatus ? FlexJustify::SpaceBetween : FlexJustify::End);
  m_footerActions->setWrap(layout.wrapActions);
  m_footerActions->setFlexGrow(layout.wrapActions ? 1.0F : 0.0F);
  for (const auto& action : m_footerActions->children()) {
    auto* piece = static_cast<Flex*>(action.get());
    piece->setMinWidth(layout.actionWidth);
    piece->setMaxWidth(layout.actionWidth);
  }
}

void QuickPage::sizePages(Renderer& renderer, float width) {
  if (m_pager == nullptr || m_pages.empty()) {
    return;
  }
  m_footerWidth = width;
  sizeFooter(width);
  const float pageGap = 2.0F * Tokens::componentSheetPadding * contentScale();
  m_pageStep = width + pageGap;
  m_pager->setPaging(m_pageStep, pageGap);
  for (Flex* page : m_pages) {
    page->setMinWidth(width);
    page->setMaxWidth(width);
    page->setMinHeight(0.0F);
  }
  const float gap = Tokens::componentSheetGap * contentScale();
  const float half = std::floor((width - gap) * 0.5F);
  // The edit grid keeps a margin for the remove badges (they overhang the tile) and the 1.04 lift; the gallery takes the
  // same margin, so its columns stand under the grid's.
  const float editHalf = std::floor((width - 2.0F * editGridMargin() - gap) * 0.5F);
  // Three drops and their gaps fill a half exactly, so the drops share the pills' edges.
  const auto dropSize = [&](float halfWidth) {
    return std::min(Tokens::componentTileHeight * contentScale(), std::floor((halfWidth - 2.0F * gap) / 3.0F));
  };
  const auto sizeCells = [&](const GridCells& cells, float halfWidth) {
    for (Flex* cell : cells.halves) {
      cell->setMinWidth(halfWidth);
      cell->setMaxWidth(halfWidth);
    }
    for (Flex* slot : cells.slots) {
      slot->setMinWidth(dropSize(halfWidth));
    }
  };
  sizeCells(m_pageGridCells, half);
  sizeCells(m_editGridCells, editHalf);
  sizeCells(m_galleryGridCells, editHalf);
  const float drop = dropSize(m_editing ? editHalf : half);
  for (ToggleRow& tile : m_extras) {
    if (tile.drop) {
      sizeDrop(tile, drop);
    }
  }
  for (const std::vector<Flex*>* cells : {&m_editCards, &m_galleryCards}) {
    for (Flex* node : *cells) {
      if (auto* cell = static_cast<EditCell*>(node); cell->name != nullptr) {
        cell->setMinWidth(drop);
        cell->setMaxWidth(drop);
        cell->nameWidth = drop + gap - Tokens::spaceP4 * contentScale();
      }
    }
  }
  LayoutConstraints constraints;
  constraints.setExactWidth(width);
  const float height = m_pages.front()->measure(renderer, constraints).height;
  for (Flex* page : m_pages) {
    page->setMinHeight(height);
  }
  m_pager->setMinHeight(height);
  m_pager->setMaxHeight(height);
  // A horizontal ScrollView keeps its first height; page 1 grows when a Wi-Fi/Bluetooth list opens.
  if (std::abs(m_pager->height() - height) >= 0.5F) {
    m_pager->setSize(m_pager->width(), height);
  }
  sizeNow(width);
}

void QuickPage::sizeNow(float width) {
  if (m_nowRow == nullptr || width <= 0.0F) {
    return;
  }
  const float s = contentScale();
  const float gap = Tokens::componentSheetGap * s;
  const bool half = m_mediaCard->visible() && m_phoneCard->visible();
  if (half != m_nowHalf) {
    m_nowHalf = half;
    m_artPlayButton->setVisible(half);
    m_mediaControls->setVisible(!half);
    m_phoneActions->setVisible(!half);
    m_phoneKeys[2]->setVisible(!half);
    m_phoneBody->inputArea()->setFocusable(half);
    m_mediaTitle->setMaxLines(half ? 2 : 1);
  }
  const float tile = half ? std::floor((width - gap) * 0.5F) : width;
  for (Flex* card : {m_mediaCard, m_phoneCard}) {
    card->setMinWidth(tile);
    card->setMaxWidth(tile);
  }
  // Reserve the controls of the current width before measuring long titles; a label never pushes a control out.
  const float pad = 2.0F * Tokens::componentTilePadding;
  const float mediaFixed = half
      ? pad + Tokens::componentNowArt + Tokens::componentTileGap
      : pad + Tokens::componentNowArt + 2.0F * Tokens::componentTileGap
          + 3.0F * (Tokens::componentRoundIconGlyph + Tokens::componentMediaControlsGap);
  const float phoneFixed = half
      ? pad + kRoundIcon + Tokens::componentTileGap
      : pad + kRoundIcon + 3.0F * Tokens::componentTileGap + 2.0F * Tokens::componentRoundIconAction
          + Tokens::componentRoundIconActionGap + kChevronHit;
  for (auto* label : {m_mediaTitle, m_mediaArtist}) {
    label->setMaxWidth(std::max(1.0F, tile - mediaFixed * s));
  }
  for (auto* label : {m_phoneName, m_phoneStatus}) {
    label->setMaxWidth(std::max(1.0F, tile - phoneFixed * s));
  }
}

void QuickPage::placeProgress() {
  if (m_mediaProgress == nullptr || m_mediaCard == nullptr || !m_mediaProgress->visible()) {
    return;
  }
  const float s = contentScale();
  const float w = std::round(m_mediaProgressFraction * m_mediaCard->width());
  const float h = Tokens::componentNowProgress * s;
  m_mediaProgress->setSize(w, h);
  m_mediaProgress->setPosition(Style::rtl() ? m_mediaCard->width() - w : 0.0F, m_mediaCard->height() - h);
}

void QuickPage::syncProgress(const MprisPlayerInfo& player) {
  const bool timed = player.lengthUs > 0;
  m_mediaProgress->setVisible(timed);
  m_mediaProgressFraction = timed
      ? std::clamp(static_cast<float>(static_cast<double>(player.positionUs) / static_cast<double>(player.lengthUs)),
                   0.0F, 1.0F)
      : 0.0F;
  placeProgress();
  if (!timed || player.playbackStatus != PlaybackStatus::Playing || !m_active) {
    m_progressTimer.stop();
    return;
  }
  // MPRIS sends no Position change during playback: one wakeup per pixel of travel re-reads the projected position.
  const float width = std::max(1.0F, m_mediaCard->width());
  const auto intervalMs =
      static_cast<std::int64_t>(std::clamp(static_cast<float>(player.lengthUs / 1000) / width, 250.0F, 1000.0F));
  m_progressTimer.start(std::chrono::milliseconds(intervalMs), [this] {
    const auto active = m_services.mpris != nullptr ? m_services.mpris->activePlayer() : std::nullopt;
    if (!active.has_value() || m_mediaProgress == nullptr) {
      return;
    }
    syncProgress(*active);
    PanelManager::instance().requestRedraw();
  });
}

void QuickPage::refreshDots(float offset) {
  if (m_pageStep <= 0.0F || m_pages.empty()) {
    return;
  }
  m_page = std::min(static_cast<std::size_t>(std::lround(std::max(offset, 0.0F) / m_pageStep)), m_pages.size() - 1);
  colorDots();
}

void QuickPage::syncPager() {
  if (m_pager == nullptr || m_pageStep <= 0.0F) {
    return;
  }
  refreshDots(m_pager->scrollOffset());
}

float QuickPage::measureHeight(Renderer& renderer, float width) {
  if (m_root == nullptr) {
    return 0.0F;
  }
  sizePages(renderer, width);
  sizeEdit(renderer, width, std::numeric_limits<float>::max());
  m_root->setSize(width, 0.0F);
  LayoutConstraints constraints;
  constraints.setExactWidth(width);
  return m_root->measure(renderer, constraints).height;
}

void QuickPage::doLayout(Renderer& renderer, float contentWidth, float bodyHeight) {
  if (m_root == nullptr) {
    return;
  }
  m_renderer = &renderer;
  sizePages(renderer, contentWidth);
  sizeEdit(renderer, contentWidth, bodyHeight);
  m_root->setSize(contentWidth, bodyHeight);
  m_root->layout(renderer);
  placeProgress();
  if (m_editArea != nullptr) {
    m_editArea->setFrameSize(m_editGrid->width(), m_editGrid->height());
  }
  if (m_galleryArea != nullptr) {
    m_galleryArea->setFrameSize(m_editGallery->width(), m_editGallery->height());
  }
  const bool reflowed = std::exchange(m_editReflowPending, false);
  m_slotPos.clear();
  for (const Flex* card : m_editCards) {
    m_slotPos.emplace_back(offsetIn(card, m_editGrid, false), offsetIn(card, m_editGrid, true));
  }
  if (m_dragIndex >= 0 && static_cast<std::size_t>(m_dragIndex) < m_editCards.size()) {
    std::erase_if(m_flipFrom, [this](const FlipFrom& from) {
      return from.id == m_editOrder[static_cast<std::size_t>(m_dragIndex)].id;
    });
    // The tile that came under the pointer with this layout must not swap back until the pointer left it.
    if (reflowed) {
      m_dragOver = editSlotAt(m_dragX, m_dragY);
    }
  }
  animateFlip();
  placeDraggedTile();
}

// The controls scroll in edit mode when the output is too low for both pages and the gallery.
void QuickPage::sizeEdit(Renderer& renderer, float width, float bodyHeight) {
  if (!m_editing || m_editScroll == nullptr) {
    return;
  }
  LayoutConstraints constraints;
  constraints.setExactWidth(width);
  const float natural = m_editScroll->content()->measure(renderer, constraints).height;
  const float above = m_editHeader->minHeight() + m_root->gap();
  const float height = std::ceil(std::clamp(natural, 0.0F, std::max(1.0F, bodyHeight - above)));
  m_editScroll->setMinHeight(height);
  m_editScroll->setMaxHeight(height);
  if (std::abs(m_editScroll->height() - height) >= 0.5F) {
    m_editScroll->setSize(width, height);
  }
}

// The dragged tile sits under the pointer, above the other rows; layout and FLIP never move it.
void QuickPage::placeDraggedTile() {
  if (m_dragIndex < 0 || static_cast<std::size_t>(m_dragIndex) >= m_editCards.size() || m_editGrid == nullptr) {
    return;
  }
  Flex* card = m_editCards[static_cast<std::size_t>(m_dragIndex)];
  Node* row = card->parent();
  if (row == nullptr) {
    return;
  }
  row->setZIndex(5);
  card->setPosition(
      m_dragX - m_grabX - offsetIn(row, m_editGrid, false), m_dragY - m_grabY - offsetIn(row, m_editGrid, true)
  );
}

void QuickPage::animateScale(Flex& card, float to) {
  AnimationManager* manager = card.animationManager();
  if (manager == nullptr) {
    card.setScale(to);
    return;
  }
  Flex* target = &card;
  AnimationManager::Id& id = m_editMotion[target].scale;
  id = manager->drive(
      id, card.scaleX(), to, springOf(Tokens::springSnap), [target](float v) { target->setScale(v); }, {}, target, 0.0F,
      Unit::Scale
  );
}

QuickPage::FlipFrom QuickPage::flipFrom(std::string id, const Node& node) const {
  FlipFrom from{.id = std::move(id), .x = offsetIn(&node, m_root, false) + node.translationX(),
                .y = offsetIn(&node, m_root, true) + node.translationY()};
  const AnimationManager* manager = node.animationManager();
  if (const auto motion = m_editMotion.find(&node); motion != m_editMotion.end() && manager != nullptr) {
    from.speedX = manager->velocity(motion->second.x);
    from.speedY = manager->velocity(motion->second.y);
  }
  return from;
}

void QuickPage::captureFlip() {
  if (m_editRebuildPending) {
    return; // the cells are still those of the first change
  }
  m_flipFrom.clear();
  const auto capture = [this](const std::string& id, const Flex* node) {
    const BadgedCard* card = static_cast<const EditCell*>(node)->card;
    FlipFrom from = flipFrom(id, *node);
    from.width = card->width();
    from.height = card->height();
    from.opacity = card->opacity();
    from.addMode = card->addMode;
    m_flipFrom.push_back(std::move(from));
  };
  for (std::size_t i = 0; i < m_editCards.size(); ++i) {
    capture(m_editOrder[i].id, m_editCards[i]);
  }
  for (std::size_t i = 0; i < m_galleryCards.size(); ++i) {
    capture(m_galleryIds[i], m_galleryCards[i]);
  }
  for (const auto& [id, label] : {std::pair{kFlipTitle, m_galleryTitle}, std::pair{kFlipHint, m_editHint}}) {
    if (label != nullptr) {
      m_flipFrom.push_back(flipFrom(std::string(id), *label));
    }
  }
}

// Slides `node` from where it was to where layout put it; one still on its way keeps its speed.
void QuickPage::slideFrom(Node& node, const FlipFrom& from) {
  AnimationManager* manager = node.animationManager();
  const float dx = from.x - offsetIn(&node, m_root, false);
  const float dy = from.y - offsetIn(&node, m_root, true);
  if (manager == nullptr || (std::abs(dx) < 0.5F && std::abs(dy) < 0.5F)) {
    return;
  }
  EditMotion& motion = m_editMotion[&node];
  const auto slide = [manager, target = &node](
                         AnimationManager::Id& id, float offset, float speed, std::function<void(float)> apply
                     ) {
    manager->cancel(id);
    apply(offset);
    id = manager->animateSpring(offset, 0.0F, springOf(Tokens::springMove), std::move(apply), {}, target, speed, Unit::Px);
  };
  slide(motion.x, dx, from.speedX, [target = &node](float v) { target->setTranslation(v, target->translationY()); });
  slide(motion.y, dy, from.speedY, [target = &node](float v) { target->setTranslation(target->translationX(), v); });
}

// The tiles that changed place or size move from where they were to where layout put them; a tile that was added or
// removed comes from the other list and takes its new look on the way. The title and hint below slide along.
void QuickPage::animateFlip() {
  const auto cellOf = [this](const std::string& id) -> Flex* {
    if (const auto it = std::ranges::find(m_editOrder, id, &quick_tiles::Tile::id); it != m_editOrder.end()) {
      const auto index = static_cast<std::size_t>(it - m_editOrder.begin());
      return index < m_editCards.size() ? m_editCards[index] : nullptr;
    }
    const auto it = std::ranges::find(m_galleryIds, id);
    return it != m_galleryIds.end() ? m_galleryCards[static_cast<std::size_t>(it - m_galleryIds.begin())] : nullptr;
  };
  for (const FlipFrom& from : m_flipFrom) {
    if (Label* label = from.id == kFlipTitle ? m_galleryTitle : from.id == kFlipHint ? m_editHint : nullptr;
        label != nullptr) {
      slideFrom(*label, from);
      continue;
    }
    auto* cell = static_cast<EditCell*>(cellOf(from.id));
    if (cell == nullptr) {
      continue;
    }
    AnimationManager* manager = cell->animationManager();
    const bool held = m_dragIndex >= 0 && static_cast<std::size_t>(m_dragIndex) < m_editCards.size()
        && m_editCards[static_cast<std::size_t>(m_dragIndex)] == cell;
    if (manager == nullptr || held) {
      cell->setTranslation(0.0F, 0.0F);
      continue;
    }
    slideFrom(*cell, from);
    BadgedCard* card = cell->card;
    if (from.addMode != card->addMode) {
      fadeIn(*card, from.opacity, card->opacity());
      fadeIn(*card->badge);
    }
    const float toW = card->width();
    const float toH = card->height();
    if (std::abs(from.width - toW) < 1.0F || from.width <= 0.0F) {
      continue;
    }
    const auto apply = [this, card, from, toW, toH](float t) {
      if (m_renderer == nullptr) {
        return;
      }
      const float h = from.height + (toH - from.height) * t;
      const float w = std::max(h, from.width + (toW - from.width) * t);
      card->arrange(*m_renderer, LayoutRect{.x = card->x(), .y = card->y(), .width = w, .height = h});
      card->setFrameSize(w, h); // a round tile's own limits hold its layout, not the pill it shrinks from
    };
    cell->setZIndex(1);
    if (cell->name != nullptr) {
      fadeIn(*cell->name);
    }
    apply(0.0F);
    manager->animateSpring(
        0.0F, 1.0F, springOf(Tokens::springMove), apply, [cell] { cell->setZIndex(0); }, cell, 0.0F, Unit::Progress
    );
  }
  // The title comes with the first control that is left to add.
  if (m_galleryTitle != nullptr && !m_flipFrom.empty()
      && std::ranges::find(m_flipFrom, kFlipTitle, &FlipFrom::id) == m_flipFrom.end()) {
    fadeIn(*m_galleryTitle);
  }
  m_flipFrom.clear();
}

void QuickPage::fadeIn(Node& node, float from, float to) {
  AnimationManager* manager = node.animationManager();
  if (manager == nullptr) {
    return;
  }
  Node* target = &node;
  target->setOpacity(from);
  manager->animateSpring(from, to, springOf(Tokens::springFade), [target](float v) { target->setOpacity(v); }, {}, target, 0.0F, Unit::Progress);
}

void QuickPage::startStagger() {
  AnimationManager* manager = m_root != nullptr ? m_root->animationManager() : nullptr;
  // A hop back from a detail page fades the sheet in as one.
  if (manager == nullptr || PanelManager::instance().sheetHopping()) {
    return;
  }
  // Rulebook P5: the first tiles stagger in once the open spring has passed the content gate.
  const std::size_t count = std::min<std::size_t>(m_extras.size(), Tokens::motionStaggerMax);
  for (std::size_t i = 0; i < count; ++i) {
    if (m_extras[i].card != nullptr) {
      m_extras[i].card->setOpacity(0.0F);
    }
  }
  // The dots are no glass piece: nothing else brings them in.
  m_dotsRow->setOpacity(0.0F);
  manager->animateGated(
      0.0F, 1.0F, springOf(Tokens::springOpen), [](float) {}, Tokens::motionPanelContentGate,
      [this, manager, count] {
        fadeIn(*m_dotsRow);
        for (std::size_t i = 0; i < std::min(count, m_extras.size()); ++i) {
          Flex* card = m_extras[i].card;
          if (card == nullptr || PanelManager::instance().pieceInMotion(*card)) {
            continue;
          }
          manager->animateStaggered(
              static_cast<int>(i), 0.0F, 1.0F, springOf(Tokens::springFade),
              [card](float v) { card->setOpacity(v); }, {}, card, Unit::Progress
          );
        }
        PanelManager::instance().requestRedraw();
      },
      {}, m_root
  );
}

void QuickPage::syncToggleRow(ToggleRow& row, const std::string& subtitle) {
  if (row.shortcut == nullptr || row.icon == nullptr) {
    return;
  }
  const bool active = row.shortcut->active();
  if (row.image != nullptr) {
    row.image->setForegroundTint(colorSpecFromRole(active ? ColorRole::OnAccent : ColorRole::Label1));
    row.image->setOpacity(Style::enabledOpacity(row.shortcut->enabled()));
  } else {
    row.icon->setGlyph(!row.glyph.empty() ? row.glyph : row.shortcut->displayIcon());
  }
  row.icon->setVariant(active ? ButtonVariant::Primary : (row.drop ? ButtonVariant::Ghost : ButtonVariant::Tonal));
  row.icon->setEnabled(row.shortcut->enabled());
  row.subtitle->setText(subtitle);
  row.subtitle->setVisible(!subtitle.empty());
  // A wide tile shows its title and state; only an icon-only round tile names itself in a tooltip.
  if (row.body != nullptr && row.drop) {
    row.body->setTooltip(subtitle.empty() ? row.title->text() : row.title->text() + "\n" + subtitle);
  }
}

void QuickPage::syncExtras() {
  for (ToggleRow& row : m_extras) {
    Shortcut* shortcut = row.shortcut.get();
    if (shortcut == nullptr) {
      continue;
    }
    std::string subtitle;
    if (shortcut->id() == "notification") {
      // Which focus runs, by its own symbol and name.
      const auto* focus = m_services.notifications != nullptr ? &m_services.notifications->focus() : nullptr;
      const auto* mode = focus != nullptr && focus->active().has_value() ? focus->find(focus->active()->focusId) : nullptr;
      row.glyph = shortcut->displayIcon();
      subtitle = mode == nullptr      ? i18n::tr(shortcut->active() ? "control-center.quick.on" : "control-center.quick.off")
          : mode->id == "dnd" ? i18n::tr("control-center.detail.focus.dnd")
                              : mode->name;
    } else if (shortcut->id() == "session") {
      subtitle = i18n::tr("control-center.quick.power-hint");
    } else if (shortcut->id() == "mic_mute" || shortcut->id() == "audio") {
      subtitle = i18n::tr(shortcut->active() ? "control-center.quick.muted" : "control-center.quick.on");
    } else if (!shortcut->isToggle() || shortcut->id() == "power_profile") {
      // An action or a choice has no on and off: its current value, or the name alone.
      if (const std::string label = shortcut->displayLabel(); label != shortcut->defaultLabel()) {
        subtitle = label;
      }
    } else {
      const std::string label = shortcut->displayLabel();
      // Night Light on its schedule says when it comes on, also while the screen is not warm yet.
      const bool named = (shortcut->active() && shortcut->id() != "dark_mode") || shortcut->id() == "nightlight";
      subtitle = named && label != shortcut->defaultLabel()
          ? label
          : i18n::tr(shortcut->active() ? "control-center.quick.on" : "control-center.quick.off");
    }
    const bool connecting = shortcut->id() == "wifi" && m_services.network != nullptr && m_services.network->state().resolving;
    if (connecting) {
      subtitle = i18n::tr("control-center.quick.connecting");
    }
    syncToggleRow(row, subtitle);
    if (row.spinner != nullptr) {
      row.spinner->setVisible(connecting);
      connecting ? row.spinner->start() : row.spinner->stop();
    }
  }
}

void QuickPage::syncFooter() {
  const UPowerState* state = m_services.upower != nullptr ? &m_services.upower->state() : nullptr;
  const auto reading = state != nullptr
      ? control_center::batteryReading(*state, control_center::chargeCapped(m_services.upower->defaultSystemBattery()))
      : control_center::BatteryReading{};
  const bool battery = reading.percent.has_value();
  const bool profile = m_services.powerProfiles != nullptr && !m_services.powerProfiles->activeProfile().empty();
  m_batteryBox->setVisible(battery);
  m_profileBox->setVisible(profile);
  sizeFooter(m_footerWidth);
  if (battery) {
    m_batteryGlyph->setGlyph(batteryGlyphName(*reading.percent, state->state));
    // The glyph already shows the charge state (plugged in, charging), so the text is the level only.
    m_batteryText->setText(std::format("{} %", *reading.percent));
  }
  if (profile && m_profile != nullptr) {
    const auto label = m_profile->displayLabel();
    if (m_profileText->text() != label) {
      m_profileText->setText(label);
      m_profileBox->setTooltip(label);
    }
  }
  const std::size_t unread = m_services.notifications != nullptr ? m_services.notifications->unreadNotificationCount() : 0;
  m_unreadBadge->setVisible(unread > 0);
  if (unread > 0) {
    // A dot at the bell's top right, as on the bar bell; no count.
    const float s = contentScale();
    const float d = 7.0F * s;
    const float b = Tokens::componentButtonHeightM * s;
    m_unreadBadge->setSize(d, d);
    m_unreadBadge->setRadius(d * 0.5F);
    m_unreadBadge->setPosition(std::round(b * 0.5F + 3.0F * s), std::round(b * 0.5F - 9.0F * s));
  }
}

// Headphones keep their own symbol while they sound; silence shows on every output.
void QuickPage::showVolumeIcon(const AudioNode& sink, float volume) {
  const std::string_view level = audioVolumeGlyph(volume, sink.muted, false);
  m_volumeIcon->setGlyph(isHeadphones(sink) && level != "volume-mute" ? "headphones" : level);
}

void QuickPage::syncSliders() {
  if (m_services.config != nullptr) {
    m_brightnessIcon->setGlyph(brightnessSettings(m_services.config->config()).automatic ? "brightness-auto" : "sun");
  }
  if (m_brightnessSlider->dragging() || m_volumeSlider->dragging()) {
    return;
  }
  m_syncingSliders = true;
  const BrightnessDisplay* display = nullptr;
  if (m_services.brightness != nullptr) {
    for (const BrightnessDisplay& candidate : m_services.brightness->displays()) {
      if (candidate.controllable) {
        display = &candidate;
        break;
      }
    }
  }
  m_brightnessRow->setVisible(display != nullptr);
  if (display != nullptr) {
    m_brightnessSlider->setValue(display->brightness);
    m_brightnessValue->setText(percent(display->brightness));
  }

  const AudioNode* sink = m_services.audio != nullptr ? m_services.audio->defaultSink() : nullptr;
  m_volumeRow->setVisible(sink != nullptr);
  m_volumeSlider->setValue(sink != nullptr ? sink->volume : 0.0);
  if (sink != nullptr) {
    showVolumeIcon(*sink, sink->volume);
    m_volumeChip->setGlyph(isHeadphones(*sink) ? "headphones" : "device-speaker");
    const std::string device =
        sink->available ? audioDeviceLabel(*sink) : i18n::tr("control-center.audio.no-output-selected");
    if (m_volumeChipText != device) {
      m_volumeChipText = device;
      m_volumeChip->setText(device);
      m_volumeChip->setTooltip(device);
    }
  }
  m_mixerCard->setVisible(display != nullptr || sink != nullptr);

  m_syncingSliders = false;
}

void QuickPage::syncMedia(Renderer& renderer) {
  const auto player = m_services.mpris != nullptr ? m_services.mpris->activePlayer() : std::nullopt;
  m_mediaCard->setVisible(player.has_value());
  if (!player.has_value()) {
    return;
  }
  m_mediaTitle->setText(player->title);
  std::string artist = joinedArtists(player->artists);
  if (const auto id = phone::playerDeviceId(player->busName); m_services.link != nullptr && id.has_value()) {
    for (const LinkDevice& device : m_services.link->devices()) {
      if (device.id == *id) {
        const std::string on = i18n::tr("control-center.detail.phone.on-phone", "phone", device.name);
        artist = artist.empty() ? on : artist + " · " + on;
        break;
      }
    }
  }
  m_mediaArtist->setText(artist);
  const char* playGlyph = player->playbackStatus == PlaybackStatus::Playing ? "player-pause" : "player-play";
  const std::string playName = i18n::tr(
      player->playbackStatus == PlaybackStatus::Playing ? "desktop-widgets.cards.music.pause" : "desktop-widgets.cards.music.play"
  );
  for (Button* play : {m_playButton, m_artPlayButton}) {
    play->setGlyph(playGlyph);
    play->accessibleState().name = playName;
  }
  syncProgress(*player);

  const std::string url = mpris::effectiveArtUrl(*player);
  if (url == m_mediaArtUrl && (url.empty() || m_mediaArt->hasImage())) {
    return;
  }
  const std::string path = mpris::resolveArtworkSource(
      m_services.httpClient, m_pendingArt, url, [this] {
        m_mediaArtUrl.clear();
        PanelManager::instance().refresh();
      }, m_aliveGuard
  );
  const auto decode = static_cast<int>(std::ceil(Tokens::componentNowArt * contentScale() * 2.0F));
  if (path.empty()
      || m_mediaArt->load(renderer, path, {.targetSize = decode, .mipmap = true, .decode = {.centerSquareCrop = true}})
          == ImageLoad::Failed) {
    m_mediaArt->clear(renderer);
    m_mediaArtUrl = path.empty() && !url.empty() ? std::string{} : url;
    return;
  }
  m_mediaArtUrl = url;
}

void QuickPage::syncPhone() {
  const LinkDevice* phone = m_services.link != nullptr ? phone::primary(*m_services.link) : nullptr;
  m_phoneCard->setVisible(phone != nullptr);
  m_phoneId = phone != nullptr && phone->connected ? phone->id : std::string{};
  if (phone == nullptr) {
    return;
  }
  m_phoneName->setText(phone->name);
  // The card's own opacity belongs to the sheet's piece fade; the disconnected dim goes on its content.
  m_phoneBody->setOpacity(phone->connected ? 1.0F : 0.6F);
  m_phoneKeys[0]->setEnabled(phone->connected);
  m_phoneKeys[1]->setEnabled(phone->connected);
  std::string line;
  const auto append = [&line](const std::string& part) { line += line.empty() ? part : " · " + part; };
  if (!phone->connected) {
    append(i18n::tr(m_services.link->paused(phone->id)       ? "control-center.detail.phone.paused"
                    : m_services.link->connecting(phone->id) ? "control-center.detail.phone.connecting"
                                                             : "bar.widgets.phone.not-connected"));
  } else if (const LinkStatus* status = m_services.link->status(phone->id); status != nullptr) {
    append(std::format("{}%", status->battery));
  }
  if (const std::uint32_t unread = m_services.link->notificationCount(phone->id); phone->connected && unread > 0) {
    append(i18n::trp("control-center.quick.notifications", unread));
  }
  m_phoneStatus->setText(line);
}

float QuickPage::offsetIn(const Node* node, const Node* ancestor, bool y) {
  float total = 0.0F;
  for (; node != nullptr && node != ancestor; node = node->parent()) {
    total += y ? node->y() : node->x();
  }
  return total;
}

namespace {
  // Removes every child except `keep`: the persistent input area outlives the rebuilds its callbacks trigger.
  void clearChildren(Node& node, const Node* keep = nullptr) {
    std::vector<Node*> doomed;
    for (const auto& child : node.children()) {
      if (child.get() != keep) {
        doomed.push_back(child.get());
      }
    }
    for (Node* child : doomed) {
      node.removeChild(child);
    }
  }

  std::unique_ptr<Flex> makeBadge(bool add, float s) {
    const float size = (add ? Tokens::componentEditBadgeAdd : Tokens::componentEditBadgeRemove) * s;
    auto badge = std::make_unique<Flex>();
    badge->setDirection(FlexDirection::Horizontal);
    badge->setAlign(FlexAlign::Center);
    badge->setJustify(FlexJustify::Center);
    badge->setFill(colorSpecFromRole(add ? ColorRole::Accent : ColorRole::Label2));
    badge->setRadius(size * 0.5F);
    badge->setParticipatesInLayout(false);
    badge->setZIndex(3);
    auto glyph = std::make_unique<Glyph>();
    glyph->setGlyph(add ? "plus" : "minus");
    glyph->setGlyphSize((add ? 16.0F : 12.0F) * s);
    glyph->setColor(colorSpecFromRole(add ? ColorRole::OnAccent : ColorRole::View));
    badge->addChild(std::move(glyph));
    return badge;
  }

  // The arc on the rim at the tile's bottom right that makes it wide or round.
  void addResizeHandle(BadgedCard& card, float s) {
    auto clip = std::make_unique<Flex>();
    clip->setParticipatesInLayout(false);
    clip->setHitTestVisible(false);
    clip->setClipChildren(true);
    clip->setZIndex(3);
    auto ring = ui::box({.participatesInLayout = false});
    ring->setFill(clearColorSpec());
    ring->setBorder(colorSpecFromRole(ColorRole::Label1), Tokens::componentEditHandle * s);
    card.ring = ring.get();
    clip->addChild(std::move(ring));
    card.handle = clip.get();
    card.addChild(std::move(clip));
  }

  // Puts a tile in its cell of the edit grid or gallery; a round tile takes its name along.
  std::unique_ptr<EditCell> makeEditCell(std::unique_ptr<Flex> tile, const std::string& name, bool wide, float s) {
    auto cell = std::make_unique<EditCell>();
    cell->setDirection(FlexDirection::Vertical);
    cell->setAlign(FlexAlign::Stretch);
    cell->card = static_cast<BadgedCard*>(tile.get());
    cell->card->scale = s;
    cell->card->setFlexGrow(0.0F);
    cell->addChild(std::move(tile));
    if (!wide) {
      auto label = makeLabel(cell->name, Tokens::typeCaption, s, ColorRole::Label2);
      label->setText(name);
      label->setMaxLines(2);
      label->setEllipsize(TextEllipsize::End);
      label->setTextAlign(TextAlign::Center);
      label->setParticipatesInLayout(false);
      label->setHitTestVisible(false);
      cell->nameGap = Tokens::spaceP4 * s;
      cell->addChild(std::move(label));
    }
    return cell;
  }
} // namespace

void QuickPage::buildEditParts(Flex& root) {
  const float s = contentScale();
  auto header = std::make_unique<Flex>();
  header->setDirection(FlexDirection::Horizontal);
  header->setAlign(FlexAlign::Center);
  header->setMinHeight(Tokens::componentButtonHeightM * s);
  header->setPadding(0.0F, Tokens::componentTilePadding * s, 0.0F, Tokens::componentTilePadding * s);
  header->setVisible(false);
  Label* title = nullptr;
  auto titleLabel = makeLabel(title, Tokens::typeTitle3, s, ColorRole::Label1);
  titleLabel->setFlexGrow(1.0F);
  title->setText(i18n::tr("control-center.quick.edit-controls"));
  header->addChild(std::move(titleLabel));
  auto done = std::make_unique<Button>();
  done->setVariant(ButtonVariant::Primary);
  done->setText(i18n::tr("control-center.quick.done"));
  done->setControlHeight(Tokens::componentButtonHeightS * s);
  done->setRadius(Tokens::componentButtonHeightS * 0.5F * s);
  done->setPadding(0.0F, Tokens::componentButtonInsetS * s, 0.0F, Tokens::componentButtonInsetS * s);
  done->setOnClick([this] { setEditing(false); });
  header->addChild(std::move(done));
  m_editHeader = header.get();
  root.addChild(std::move(header));

  auto scroll = std::make_unique<ScrollView>();
  scroll->setScrollbarVisible(false);
  scroll->setViewportPaddingH(0.0F);
  scroll->setViewportPaddingV(0.0F);
  scroll->setContentScale(s);
  scroll->setVisible(false);
  m_editScroll = scroll.get();
  Flex* content = scroll->content();
  content->setDirection(FlexDirection::Vertical);
  content->setAlign(FlexAlign::Stretch);
  content->setGap(Tokens::componentSheetGap * s);
  root.addChild(std::move(scroll));

  auto grid = std::make_unique<Flex>();
  grid->setDirection(FlexDirection::Vertical);
  grid->setAlign(FlexAlign::Stretch);
  grid->setGap(Tokens::componentSheetGap * s);
  grid->setPadding(editGridMargin(), editGridMargin(), 0.0F, editGridMargin());
  m_editGrid = grid.get();
  auto area = std::make_unique<InputArea>();
  area->setParticipatesInLayout(false);
  area->setZIndex(10);
  m_editArea = area.get();
  // Drops the dragged card back into its slot; a release and a cancelled press both end the gesture here.
  const auto settleEditDrag = [this] {
    if (m_dragIndex >= 0 && static_cast<std::size_t>(m_dragIndex) < m_editCards.size()) {
      Flex* card = m_editCards[static_cast<std::size_t>(m_dragIndex)];
      animateScale(*card, 1.0F);
      if (card->parent() != nullptr) {
        card->parent()->setZIndex(0);
      }
      captureFlip();
      PanelManager::instance().requestLayout();
    }
    m_dragIndex = -1;
    m_dragOver = -1;
    m_pressedIndex = -1;
    m_pressedHandle = false;
  };
  area->setOnPress([this, s, settleEditDrag](const InputArea::PointerData& d) {
    if (d.button != BTN_LEFT) {
      return;
    }
    if (d.pressed) {
      // Until the rebuild a change asked for, the cells and the order may differ.
      m_pressedIndex = m_editRebuildPending ? -1 : editSlotAt(d.localX, d.localY);
      m_pressedBadge = false;
      m_pressedHandle = false;
      m_dragMoved = false;
      m_pressX = d.localX;
      m_pressY = d.localY;
      if (m_pressedIndex >= 0) {
        const Flex* card = m_editCards[static_cast<std::size_t>(m_pressedIndex)];
        const float reach = (Tokens::componentEditBadgeRemove - Tokens::componentEditBadgeInset) * s;
        const float cx = offsetIn(card, m_editGrid, false);
        const float cy = offsetIn(card, m_editGrid, true);
        m_pressedBadge = d.localX < cx + reach + 4.0F * s && d.localY < cy + reach + 4.0F * s;
        const Flex* tile = static_cast<const EditCell*>(card)->card;
        const float corner = Tokens::componentEditHandleHit * s;
        m_pressedHandle = !m_pressedBadge && d.localX >= cx + tile->width() - corner
            && d.localY >= cy + tile->height() - corner && d.localY < cy + tile->height() + 4.0F * s;
      }
      return;
    }
    const int index = m_pressedIndex;
    const bool badge = m_pressedBadge;
    const bool handle = m_pressedHandle;
    settleEditDrag();
    if (index >= 0 && handle && !m_dragMoved) {
      const auto at = static_cast<std::size_t>(index);
      resizeTile(at, !m_editOrder[at].wide);
    } else if (index >= 0 && badge && !m_dragMoved && m_editOrder.size() > 1) {
      captureFlip();
      m_editOrder.erase(m_editOrder.begin() + index);
      m_editRebuildPending = true;
      PanelManager::instance().refresh();
    }
  });
  area->setOnMotion([this, s](const InputArea::PointerData& d) {
    if (m_pressedIndex < 0 || m_pressedBadge || m_editArea == nullptr || !m_editArea->pressed() || m_editReflowPending) {
      return;
    }
    if (m_pressedHandle) {
      // A pull resizes as soon as it is clear which way it goes, and back when it turns.
      const float pull = d.localX - m_pressX;
      if (const bool wide = pull > 0.0F; std::abs(pull) >= Tokens::componentEditHandleHit * s) {
        m_dragMoved = true;
        m_pressX = d.localX;
        resizeTile(static_cast<std::size_t>(m_pressedIndex), wide);
      }
      return;
    }
    if (m_dragIndex < 0) {
      if (std::hypot(d.localX - m_pressX, d.localY - m_pressY) < 4.0F * s) {
        return;
      }
      m_dragIndex = m_pressedIndex;
      m_dragMoved = true;
      Flex* card = m_editCards[static_cast<std::size_t>(m_dragIndex)];
      m_grabX = m_pressX - offsetIn(card, m_editGrid, false) - card->translationX();
      m_grabY = m_pressY - offsetIn(card, m_editGrid, true) - card->translationY();
      // The pointer has it now: a slide that still runs would move it off the pointer.
      if (AnimationManager* manager = card->animationManager(); manager != nullptr) {
        manager->cancel(std::exchange(m_editMotion[card].x, 0));
        manager->cancel(std::exchange(m_editMotion[card].y, 0));
      }
      card->setTranslation(0.0F, 0.0F);
      card->setTransformOrigin(card->width() * 0.5F, card->height() * 0.5F);
      animateScale(*card, Tokens::componentEditDragScale);
      card->setZIndex(5);
    }
    m_dragX = d.localX;
    m_dragY = d.localY;
    placeDraggedTile();
    syncLiftShadow();
    PanelManager::instance().requestRedraw();
    int slot = editSlotAt(d.localX, d.localY);
    if (slot < 0 && pastLastSlot(d.localX, d.localY)) {
      slot = static_cast<int>(m_editCards.size()) - 1;
    }
    if (slot != m_dragOver) {
      m_dragOver = -1;
    }
    if (slot < 0 || slot == m_dragIndex || slot == m_dragOver) {
      return;
    }
    const auto from = static_cast<std::ptrdiff_t>(m_dragIndex);
    const auto to = static_cast<std::ptrdiff_t>(slot);
    if (from < to) {
      std::rotate(m_editOrder.begin() + from, m_editOrder.begin() + from + 1, m_editOrder.begin() + to + 1);
      std::rotate(m_editCards.begin() + from, m_editCards.begin() + from + 1, m_editCards.begin() + to + 1);
    } else {
      std::rotate(m_editOrder.begin() + to, m_editOrder.begin() + from, m_editOrder.begin() + from + 1);
      std::rotate(m_editCards.begin() + to, m_editCards.begin() + from, m_editCards.begin() + from + 1);
    }
    m_dragIndex = slot;
    m_editReflowPending = true;
    captureFlip();
    reflowEditGrid();
    m_editCards[static_cast<std::size_t>(slot)]->setScale(Tokens::componentEditDragScale);
    PanelManager::instance().requestLayout();
  });
  // Pointer capture lost (leave or compositor grab): no release follows, so a lifted card would stay up and the next
  // press would drag it instead of the card under the pointer.
  area->setOnCancel(settleEditDrag);
  grid->addChild(std::move(area));
  content->addChild(std::move(grid));

  auto gallery = std::make_unique<Flex>();
  gallery->setDirection(FlexDirection::Vertical);
  gallery->setAlign(FlexAlign::Stretch);
  gallery->setGap(Tokens::componentSheetGap * s);
  gallery->setPadding(0.0F, editGridMargin(), 0.0F, editGridMargin());
  m_editGallery = gallery.get();
  auto galleryArea = std::make_unique<InputArea>();
  galleryArea->setParticipatesInLayout(false);
  galleryArea->setZIndex(10);
  m_galleryArea = galleryArea.get();
  galleryArea->setOnClick([this](const InputArea::PointerData& d) {
    if (m_editRebuildPending) {
      return;
    }
    for (std::size_t i = 0; i < m_galleryCards.size(); ++i) {
      const Flex* card = m_galleryCards[i];
      const float cx = offsetIn(card, m_editGallery, false);
      const float cy = offsetIn(card, m_editGallery, true);
      if (d.localX >= cx && d.localX < cx + card->width() && d.localY >= cy && d.localY < cy + card->height()) {
        captureFlip();
        m_editOrder.push_back(quick_tiles::parse(m_galleryIds[i]));
        m_editRebuildPending = true;
        PanelManager::instance().refresh();
        return;
      }
    }
  });
  gallery->addChild(std::move(galleryArea));
  content->addChild(std::move(gallery));
}

void QuickPage::resizeTile(std::size_t index, bool wide) {
  if (index >= m_editOrder.size() || m_editOrder[index].wide == wide) {
    return;
  }
  captureFlip();
  m_editOrder[index].wide = wide;
  m_editRebuildPending = true;
  m_editReflowPending = true; // no motion acts on the old layout
  PanelManager::instance().refresh();
}

// The dragged tile lifts to E3 (rulebook 9.16): a soft shadow under it, behind the rows of the grid.
void QuickPage::syncLiftShadow() {
  const bool lifted = m_editing && m_editGrid != nullptr && m_dragIndex >= 0
      && static_cast<std::size_t>(m_dragIndex) < m_editCards.size();
  if (!lifted) {
    if (m_liftShadow != nullptr && m_liftShadow->parent() != nullptr) {
      m_liftShadow->setVisible(false);
    }
    return;
  }
  const float s = contentScale();
  if (m_liftShadow == nullptr || m_liftShadow->parent() != m_editGrid) {
    auto shadow = ui::box({.visible = false, .participatesInLayout = false});
    shadow->setShadow(Tokens::elevationE3.keyBlur * s, Tokens::elevationE3.keyY * s);
    shadow->setFill(colorSpecFromRole(
        ColorRole::Shadow, isResolvedLightTheme() ? Tokens::elevationE3.keyLight : Tokens::elevationE3.keyDark
    ));
    shadow->setZIndex(-1);
    m_liftShadow = static_cast<Box*>(m_editGrid->addChild(std::move(shadow)));
  }
  const Flex* cell = m_editCards[static_cast<std::size_t>(m_dragIndex)];
  const Flex* card = static_cast<const EditCell*>(cell)->card;
  const float scale = cell->scaleX();
  const float w = card->width() * scale;
  const float h = card->height() * scale;
  m_liftShadow->setVisible(true);
  m_liftShadow->setRadius(Style::pillRadius(w, h));
  m_liftShadow->setPosition(
      offsetIn(card, m_editGrid, false) + (card->width() - w) * 0.5F,
      offsetIn(card, m_editGrid, true) + (card->height() - h) * 0.5F + Tokens::elevationE3.keyY * s
  );
  m_liftShadow->setFrameSize(w, h);
}

void QuickPage::reflowEditGrid() {
  const float s = contentScale();
  std::vector<std::unique_ptr<Flex>> held;
  for (Flex* card : m_editCards) {
    auto node = card->parent()->removeChild(card);
    held.emplace_back(static_cast<Flex*>(node.release()));
  }
  clearChildren(*m_editGrid, m_editArea);
  m_liftShadow = nullptr;
  m_editGridCells = {};
  // Every page under the one before it, each laid out as the sheet shows it.
  auto pages = layCells(m_editOrder, std::move(held), FlexAlign::Start, m_editGridCells);
  for (std::size_t i = 0; i < pages.size(); ++i) {
    if (i > 0) {
      Label* title = nullptr;
      auto label = makeLabel(title, Tokens::typeFootnote, s, ColorRole::Label2);
      title->setText(i18n::tr("control-center.quick.page", "page", std::to_string(i + 1)));
      m_editGrid->addChild(std::move(label));
    }
    m_editGrid->addChild(std::move(pages[i]));
  }
}

int QuickPage::editSlotAt(float x, float y) const {
  const float pad = Tokens::componentSheetGap * contentScale() * 0.5F;
  const bool laidOut = m_slotPos.size() == m_editCards.size();
  for (std::size_t i = 0; i < m_editCards.size(); ++i) {
    const Flex* card = m_editCards[i];
    // Slots come from layout, not from tiles that are sliding or under the pointer, so a swap cannot undo itself.
    const float cx = laidOut ? m_slotPos[i].first : offsetIn(card, m_editGrid, false);
    const float cy = laidOut ? m_slotPos[i].second : offsetIn(card, m_editGrid, true);
    if (x >= cx - pad && x < cx + card->width() + pad && y >= cy - pad && y < cy + card->height() + pad) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

// The free places behind the last tile: a tile dropped there goes to the end.
bool QuickPage::pastLastSlot(float x, float y) const {
  if (m_slotPos.empty() || m_slotPos.size() != m_editCards.size()) {
    return false;
  }
  const auto [lastX, lastY] = m_slotPos.back();
  const Flex* last = m_editCards.back();
  return y >= lastY + last->height() ? y < m_editGrid->height() : y >= lastY && x >= lastX + last->width();
}

void QuickPage::rebuildEdit() {
  const float s = contentScale();
  m_galleryTitle = nullptr;
  m_editHint = nullptr;
  m_extras.clear();
  m_editMotion.clear(); // the cells it moves are built again
  m_galleryCards.clear();
  m_galleryIds.clear();
  m_editCards.clear();
  clearChildren(*m_editGrid, m_editArea);
  m_liftShadow = nullptr;
  clearChildren(*m_editGallery, m_galleryArea);
  m_editGridCells = {};
  m_galleryGridCells = {};

  // Park the cards in a temporary row so reflowEditGrid() can take them over.
  auto parking = std::make_unique<Flex>();
  std::vector<quick_tiles::Tile> built; // tiles that have a card: card index == order index
  for (const quick_tiles::Tile& tile : m_editOrder) {
    auto card = makeTile(tile);
    if (card == nullptr) {
      continue;
    }
    built.push_back(tile);
    auto cell = makeEditCell(std::move(card), m_extras.back().title->text(), tile.wide, s);
    auto badge = makeBadge(false, s);
    cell->card->badge = badge.get();
    cell->card->addChild(std::move(badge));
    addResizeHandle(*cell->card, s);
    m_editCards.push_back(cell.get());
    parking->addChild(std::move(cell));
  }
  m_editOrder = std::move(built);
  m_editGrid->addChild(std::move(parking));
  reflowEditGrid();

  std::vector<quick_tiles::Tile> offered; // all round: the gallery shows what there is, the grid its size
  std::vector<std::unique_ptr<Flex>> gallery;
  for (const std::string& id : tileIdsAll()) {
    if (!tileAvailable(id) || std::ranges::contains(m_editOrder, id, &quick_tiles::Tile::id)) {
      continue;
    }
    auto card = makeDropTile(id);
    if (card == nullptr) {
      continue;
    }
    card->setFill(colorSpecFromRole(ColorRole::Fill1, 0.0F));
    card->setBorder(colorSpecFromRole(ColorRole::Separator), 1.0F);
    card->setOpacity(0.72F);
    auto cell = makeEditCell(std::move(card), m_extras.back().title->text(), false, s);
    cell->card->addMode = true;
    auto badge = makeBadge(true, s);
    cell->card->badge = badge.get();
    cell->card->addChild(std::move(badge));
    offered.push_back({.id = id, .wide = false});
    m_galleryIds.push_back(id);
    m_galleryCards.push_back(cell.get());
    gallery.push_back(std::move(cell));
  }
  if (!gallery.empty()) {
    auto titleLabel = makeLabel(m_galleryTitle, Tokens::typeFootnote, s, ColorRole::Label1);
    m_galleryTitle->setText(i18n::tr("control-center.quick.add-controls"));
    m_editGallery->addChild(std::move(titleLabel));
    for (auto& page : layCells(offered, std::move(gallery), FlexAlign::Start, m_galleryGridCells)) {
      m_editGallery->addChild(std::move(page));
    }
  }
  auto hintLabel = makeLabel(m_editHint, Tokens::typeFootnote, s, ColorRole::Label2);
  m_editHint->setText(i18n::tr("control-center.quick.edit-hint"));
  m_editHint->setMaxLines(2);
  m_editGallery->addChild(std::move(hintLabel));
  syncExtras();
  m_editReflowPending = true;
  PanelManager::instance().requestLayout();
}

void QuickPage::saveEdit() {
  if (m_services.config == nullptr) {
    return;
  }
  const std::vector<quick_tiles::Tile> saved = savedTileOrder();
  std::vector<quick_tiles::Tile> next = m_editOrder;
  for (std::size_t i = 0; i < saved.size(); ++i) {
    const quick_tiles::Tile& tile = saved[i];
    if (!tileAvailable(tile.id) && std::ranges::contains(tileIdsAll(), tile.id)
        && !std::ranges::contains(next, tile.id, &quick_tiles::Tile::id)) {
      next.insert(next.begin() + static_cast<std::ptrdiff_t>(std::min(i, next.size())), tile);
    }
  }
  if (next != saved) {
    std::vector<std::string> stored;
    stored.reserve(next.size());
    std::ranges::transform(next, std::back_inserter(stored), quick_tiles::store);
    m_services.config->setOverride({"control_center", "quick_tiles"}, stored);
  }
}

void QuickPage::onClose() {
  m_holdTimer.stop();
  if (m_editing) {
    saveEdit();
    m_editing = false;
  }
  m_mediaKeys = {};
  m_phoneKeys = {};
  m_halfKeys = {};
  m_liftShadow = nullptr;
}

void QuickPage::setEditing(bool editing) {
  if (m_editing == editing || m_root == nullptr || m_editGrid == nullptr) {
    return;
  }
  m_editing = editing;
  m_editRebuildPending = false;
  if (editing) {
    m_editOrder = tileOrder();
    m_flipFrom.clear();
    m_editScroll->setScrollOffset(0.0F);
    rebuildEdit();
    for (const std::vector<Flex*>* cards : {&m_editCards, &m_galleryCards}) {
      for (Flex* card : *cards) {
        for (Flex* part : {static_cast<EditCell*>(card)->card->badge, static_cast<EditCell*>(card)->card->handle}) {
          if (part != nullptr) {
            fadeIn(*part);
          }
        }
      }
    }
    PanelManager::instance().refresh();
  } else {
    saveEdit();
    m_extras.clear();
    clearChildren(*m_editGrid, m_editArea);
    clearChildren(*m_editGallery, m_galleryArea);
    m_flipFrom.clear();
    m_editMotion.clear();
    m_galleryTitle = nullptr;
    m_editHint = nullptr;
    m_editCards.clear();
    m_editGridCells = {};
    m_galleryGridCells = {};
    m_galleryCards.clear();
    m_galleryIds.clear();
    buildPages(m_editOrder);
    syncExtras();
    m_pager->setScrollOffset(0.0F);
    m_page = 0;
    refreshDots(0.0F);
    syncSliders();
    syncPhone();
    if (m_mediaCard != nullptr) {
      m_mediaCard->setVisible(m_services.mpris != nullptr && m_services.mpris->activePlayer().has_value());
    }
    syncNow();
    PanelManager::instance().refresh();
  }
  for (Node* part : m_normalParts) {
    // The dots row, the mixer card and the Now row own their visibility (fillDots and the sync functions).
    if (!editing && (part == m_dotsRow || part == m_mixerCard || part == m_nowRow)) {
      continue;
    }
    part->setVisible(!editing);
  }
  m_editHeader->setVisible(editing);
  m_editScroll->setVisible(editing);
  PanelManager::instance().requestLayout();
}

Label* QuickPage::sharedTitleFor(std::string_view detailKey) {
  if (detailKey == "detail-phone") {
    return m_phoneCard != nullptr && m_phoneCard->visible() ? m_phoneName : nullptr;
  }
  if (detailKey == "detail-media") {
    return m_mediaCard != nullptr && m_mediaCard->visible() ? m_mediaTitle : nullptr;
  }
  if (detailKey == "detail-sound") {
    return nullptr;
  }
  for (const ToggleRow& row : m_extras) {
    if (!row.drop && row.detail == detailKey && row.title != nullptr && row.body != nullptr && row.body->visible()) {
      return row.title;
    }
  }
  return nullptr;
}

Node* QuickPage::pieceFor(std::string_view detailKey) {
  Node* piece = detailKey == "detail-sound" ? static_cast<Node*>(m_mixerCard)
      : detailKey == "detail-power"         ? static_cast<Node*>(m_profileBox)
                                            : sharedTitleFor(detailKey);
  while (piece != nullptr && !piece->glassPiece().has_value()) {
    piece = piece->parent();
  }
  if (piece == nullptr || m_root == nullptr) {
    return nullptr;
  }
  float x = 0.0F;
  float y = 0.0F;
  Node::absolutePosition(piece, x, y);
  x += piece->width() * 0.5F;
  y += piece->height() * 0.5F;
  // A tile on another page of the pager is not on show.
  for (const Node* node = piece; node != m_root; node = node->parent()) {
    if (node == nullptr || !node->visible()) {
      return nullptr;
    }
    if (float nx = 0.0F, ny = 0.0F; node->clipChildren()) {
      Node::absolutePosition(node, nx, ny);
      if (x < nx || y < ny || x > nx + node->width() || y > ny + node->height()) {
        return nullptr;
      }
    }
  }
  return piece;
}

void QuickPage::setActive(bool active) {
  m_active = active;
  if (!active) {
    m_holdTimer.stop();
    m_progressTimer.stop();
  } else if (m_mediaProgress != nullptr && m_services.mpris != nullptr) {
    if (const auto player = m_services.mpris->activePlayer()) {
      syncProgress(*player);
    }
  }
  if (active && m_staggerPending) {
    m_staggerPending = false;
    startStagger();
  }
  // Focus moves now, not in the next update: a key that arrives first would reach the hidden page's text field.
  m_focusFirstTile = active && !m_editing;
  if (m_focusFirstTile && m_root != nullptr && !m_extras.empty()) {
    m_focusFirstTile = false;
    moveFocus(0);
  }
}

bool QuickPage::focusSlider(Slider* slider) {
  if (slider != nullptr && slider->inputArea() != nullptr) {
    PanelManager::instance().inputDispatcher().setKeyboardFocus(slider->inputArea());
  }
  return true;
}

bool QuickPage::handleSliderKey(std::uint32_t sym, std::uint32_t modifiers, const InputArea* focused) {
  Slider* slider = nullptr;
  if (m_brightnessSlider != nullptr && focused == m_brightnessSlider->inputArea()) {
    slider = m_brightnessSlider;
  } else if (m_volumeSlider != nullptr && focused == m_volumeSlider->inputArea()) {
    slider = m_volumeSlider;
  }
  if (slider == nullptr) {
    return false;
  }
  const double step = (modifiers & KeyMod::Shift) != 0 ? 0.01 : 0.05;
  switch (sym) {
  case XKB_KEY_Left:
    slider->setValue(slider->value() - step);
    return true;
  case XKB_KEY_Right:
    slider->setValue(slider->value() + step);
    return true;
  case XKB_KEY_Down:
    return focusColumn(slider == m_brightnessSlider ? ColumnStep::Brightness : ColumnStep::Volume, 1);
  case XKB_KEY_Up:
    return focusColumn(slider == m_brightnessSlider ? ColumnStep::Brightness : ColumnStep::Volume, -1);
  default:
    return false;
  }
}

bool QuickPage::moveFocus(int index, bool keyboard) {
  if (index < 0 || static_cast<std::size_t>(index) >= m_extras.size() || m_extras[static_cast<std::size_t>(index)].body == nullptr) {
    return true;
  }
  const Node* card = m_extras[static_cast<std::size_t>(index)].card;
  for (std::size_t page = 0; page < m_pages.size(); ++page) {
    for (const Node* n = card; n != nullptr; n = n->parent()) {
      if (n == m_pages[page]) {
        goToPage(page);
      }
    }
  }
  InputArea* area = m_extras[static_cast<std::size_t>(index)].body->inputArea();
  auto& dispatcher = PanelManager::instance().inputDispatcher();
  if (keyboard) {
    dispatcher.setKeyboardFocus(area);
  } else {
    dispatcher.setFocus(area);
  }
  return true;
}

// The tile nearest to tile `from` in direction (dx, dy) by card centres: the nearest row first, then the nearest
// column; -1 when none. Up and Down stay on the page, Left and Right reach the next one. from -1 with dy -1 starts below the grid (Up from the sliders reaches the last row).
int QuickPage::tileToward(int from, int dx, int dy) const {
  const std::size_t page = from >= 0 ? m_extras[static_cast<std::size_t>(from)].page : m_page;
  const auto centre = [](const Node* n) {
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(n, x, y);
    return std::pair{x + n->width() * 0.5F, y + n->height() * 0.5F};
  };
  const auto shown = [this](std::size_t i) {
    const Node* card = m_extras[i].card;
    return card != nullptr && m_extras[i].body != nullptr && card->visible() && card->width() > 0.0F;
  };
  float fx = 0.0F;
  float fy = 1.0e6F;
  float rowHalf = 0.0F;
  if (from >= 0) {
    const Node* card = m_extras[static_cast<std::size_t>(from)].card;
    std::tie(fx, fy) = centre(card);
    rowHalf = card->height() * 0.5F;
  }
  int best = -1;
  float bestMain = std::numeric_limits<float>::max();
  float bestCross = std::numeric_limits<float>::max();
  for (std::size_t i = 0; i < m_extras.size(); ++i) {
    if (static_cast<int>(i) == from || !shown(i) || (dy != 0 && m_extras[i].page != page)) {
      continue;
    }
    const auto [cx, cy] = centre(m_extras[i].card);
    const float ddx = cx - fx;
    const float ddy = cy - fy;
    const bool sameRow = std::abs(ddy) < std::max(rowHalf, m_extras[i].card->height() * 0.5F);
    float main = 0.0F;
    float cross = 0.0F;
    if (dx != 0) {
      if (!sameRow || ddx * static_cast<float>(dx) <= 0.0F) {
        continue;
      }
      main = std::abs(ddx);
    } else {
      if (sameRow || ddy * static_cast<float>(dy) <= 0.0F) {
        continue;
      }
      main = std::round(std::abs(ddy));
      cross = from >= 0 ? std::abs(ddx) : cx;
    }
    if (main < bestMain || (main == bestMain && cross < bestCross)) {
      best = static_cast<int>(i);
      bestMain = main;
      bestCross = cross;
    }
  }
  return best;
}

bool QuickPage::focusColumn(ColumnStep from, int direction) {
  const auto focusStep = [this](ColumnStep step) {
    switch (step) {
    case ColumnStep::Tiles:
      return moveFocus(tileToward(-1, 0, -1), true);
    case ColumnStep::Brightness:
      return m_brightnessRow->visible() && focusSlider(m_brightnessSlider);
    case ColumnStep::Volume:
      return m_volumeRow->visible() && focusSlider(m_volumeSlider);
    case ColumnStep::Cards:
      for (std::size_t row = 0; row < kCardRows; ++row) {
        if (focusCardButton(row, 0)) {
          return true;
        }
      }
      return false;
    }
    return false;
  };
  for (int step = static_cast<int>(from) + direction;
       step >= 0 && step <= static_cast<int>(ColumnStep::Cards); step += direction) {
    if (focusStep(static_cast<ColumnStep>(step))) {
      return true;
    }
  }
  return true;
}

std::array<Button*, 3>& QuickPage::cardRow(std::size_t row) {
  if (m_nowHalf) {
    return row == 0 ? m_halfKeys : m_noKeys;
  }
  return row == 0 ? m_mediaKeys : m_phoneKeys;
}

bool QuickPage::focusCardButton(std::size_t row, std::size_t column) {
  const Node* card = row == 0 ? m_mediaCard : m_phoneCard;
  if (card == nullptr || !card->visible() || !m_nowRow->visible()) {
    return false;
  }
  Button* best = nullptr;
  std::size_t bestDistance = cardRow(row).size();
  for (std::size_t i = 0; i < cardRow(row).size(); ++i) {
    Button* candidate = cardRow(row)[i];
    const std::size_t distance = i > column ? i - column : column - i;
    if (candidate != nullptr && candidate->enabled() && candidate->inputArea() != nullptr && distance < bestDistance) {
      best = candidate;
      bestDistance = distance;
    }
  }
  if (best == nullptr) {
    return false;
  }
  PanelManager::instance().inputDispatcher().setKeyboardFocus(best->inputArea());
  return true;
}

bool QuickPage::handleCardKey(std::uint32_t sym, const InputArea* focused) {
  const std::array<std::array<Button*, 3>*, kCardRows> rows{&cardRow(0), &cardRow(1)};
  const auto focusRow = [this](std::size_t row, std::size_t column) { return focusCardButton(row, column); };
  for (std::size_t row = 0; row < rows.size(); ++row) {
    for (std::size_t column = 0; column < rows[row]->size(); ++column) {
      Button* button = (*rows[row])[column];
      if (button == nullptr || button->inputArea() != focused) {
        continue;
      }
      switch (sym) {
      case XKB_KEY_Left:
        for (std::size_t next = column; next-- > 0;) {
          Button* candidate = (*rows[row])[next];
          if (candidate != nullptr && candidate->enabled()) {
            return focusRow(row, next);
          }
        }
        return true;
      case XKB_KEY_Right:
        for (std::size_t next = column + 1; next < rows[row]->size(); ++next) {
          Button* candidate = (*rows[row])[next];
          if (candidate != nullptr && candidate->enabled()) {
            return focusRow(row, next);
          }
        }
        return true;
      case XKB_KEY_Down:
        for (std::size_t next = row + 1; next < rows.size(); ++next) {
          if (focusRow(next, column)) {
            return true;
          }
        }
        return true;
      case XKB_KEY_Up:
        for (std::size_t previous = row; previous-- > 0;) {
          if (focusRow(previous, column)) {
            return true;
          }
        }
        return focusColumn(ColumnStep::Cards, -1);
      default:
        return false;
      }
    }
  }
  return false;
}

bool QuickPage::handleKey(std::uint32_t sym, std::uint32_t modifiers, bool pressed, bool preedit) {
  if (!pressed || preedit) {
    return false;
  }
  if (m_editing) {
    if (sym == XKB_KEY_Escape) {
      setEditing(false);
      return true;
    }
    return false;
  }
  const InputArea* focused = PanelManager::instance().inputDispatcher().focusedArea();
  if (focused != nullptr && handleSliderKey(sym, modifiers, focused)) {
    return true;
  }
  if (focused != nullptr && handleCardKey(sym, focused)) {
    return true;
  }
  int at = -1;
  for (std::size_t i = 0; i < m_extras.size(); ++i) {
    if (m_extras[i].body != nullptr && focused != nullptr && m_extras[i].body->inputArea() == focused) {
      at = static_cast<int>(i);
    }
  }
  if (at >= 0) {
    const auto index = static_cast<std::size_t>(at);
    switch (sym) {
    case XKB_KEY_Left:
      return moveFocus(tileToward(at, -1, 0), true);
    case XKB_KEY_Right:
      return moveFocus(tileToward(at, 1, 0), true);
    case XKB_KEY_Up:
      return moveFocus(tileToward(at, 0, -1), true);
    case XKB_KEY_Down:
      if (const int below = tileToward(at, 0, 1); below >= 0) {
        return moveFocus(below, true);
      }
      return focusColumn(ColumnStep::Tiles, 1);
    case XKB_KEY_space:
      if (m_extras[index].shortcut != nullptr) {
        m_extras[index].shortcut->onClick();
      } else if (!m_extras[index].detail.empty()) {
        m_openTab(m_extras[index].detail);
      }
      return true;
    case XKB_KEY_Menu:
      if (!m_extras[index].detail.empty()) {
        m_openTab(m_extras[index].detail);
      }
      return true;
    default:
      break;
    }
  }
  if (sym == XKB_KEY_slash && (modifiers & (KeyMod::Ctrl | KeyMod::Alt | KeyMod::Super)) == 0) {
    m_openTab("detail-search");
    return true;
  }
  if (sym == XKB_KEY_Page_Down) {
    goToPage(m_page + 1);
    return true;
  }
  if (sym == XKB_KEY_Page_Up && m_page > 0) {
    goToPage(m_page - 1);
    return true;
  }
  return false;
}


void QuickPage::doUpdate(Renderer& renderer) {
  // A drag swallows only the click of its own release; keyboard activation later must work.
  if (m_swallowClick && !m_tileDragging && m_tileSource == nullptr) {
    m_swallowClick = false;
  }
  if (m_focusFirstTile && !m_editing && !m_extras.empty()) {
    m_focusFirstTile = false;
    moveFocus(0);
  }
  if (m_editRebuildPending) {
    m_editRebuildPending = false;
    rebuildEdit();
  }
  for (ToggleRow& row : m_extras) {
    if (row.image != nullptr && !row.imagePath.empty() && !row.image->hasImage()) {
      const float targetPx =
          (row.drop ? Tokens::componentTileDropGlyph : Tokens::componentRoundIconGlyph) * contentScale() * 2.0F;
      row.image->load(renderer, row.imagePath, {.targetSize = static_cast<int>(std::ceil(targetPx)), .mipmap = true});
    }
  }
  syncLiftShadow();
  if (m_editing) {
    syncExtras();
    return;
  }
  syncExtras();
  syncSliders();
  syncFooter();
  syncPager();
  syncMedia(renderer);
  syncPhone();
  syncNow();
}

void QuickPage::syncNow() {
  const bool show = m_mediaCard->visible() || m_phoneCard->visible();
  m_nowRow->setVisible(show);
  if (show && m_footerWidth > 0.0F) {
    sizeNow(m_footerWidth);
  }
}

