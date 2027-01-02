#include "store_parts.h"

#include "core/input/keybind_matcher.h"
#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "store_words.h"
#include "system/icon_resolver.h"
#include "tokens/button.h"
#include "ui/builders.h"
#include "ui/controls/focus_ring.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <format>

namespace {

  using Kind = StoreData::State::Kind;

  constexpr float kTileIcon = 64.0F;

  std::string tr(std::string_view key) { return i18n::tr("store." + std::string(key)); }

  std::string percent(const StoreData::State& state) {
    return std::format("{}%", static_cast<int>(std::floor(state.progress() * 100.0F)));
  }

  // What a control of an app says in this state, and what a click on it does.
  std::string actionText(const StoreData::State& state) {
    switch (state.kind) {
    case Kind::Available:
      return tr("install");
    case Kind::Waiting:
      return tr("waiting");
    case Kind::Installing:
      return percent(state);
    case Kind::Removing:
      return tr("removing");
    case Kind::Installed:
      return tr("open");
    case Kind::Failed:
      return tr("again");
    }
    return {};
  }

  std::string actionHint(const StoreData::State& state) {
    return state.fixed ? std::string() : state.busy() ? tr("cancel") : state.kind == Kind::Failed ? store_words::failure(state.reason, state.source) : std::string();
  }

  // An image on a plate, both of the node's size: the plate shows until the picture is decoded.
  class Picture final : public Node {
  public:
    Picture(float width, float height, float radius, bool plate, ImageFit fit) {
      if (plate) {
        m_plate = addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Fill1), .radius = radius}));
      }
      m_image = static_cast<Image*>(addChild(ui::image({.fit = fit, .radius = radius})));
      setSize(width, height);
    }

    void load(Renderer& renderer, const std::string& file) {
      (void)m_image->load(renderer, file, {.targetSize = static_cast<int>(std::max(width(), height())), .mipmap = true});
    }

  protected:
    void doLayout(Renderer& renderer) override {
      if (m_plate != nullptr) {
        m_plate->setSize(width(), height());
      }
      m_image->setSize(width(), height());
      Node::doLayout(renderer);
    }

  private:
    Node* m_plate = nullptr;
    Image* m_image = nullptr;
  };

  void fillPicture(StoreParts& parts, Picture& picture, const std::string& address) {
    const auto* file = parts.data().picture(address);
    if (file == nullptr) {
      parts.await(StoreData::pictureKey(address), [&parts, &picture, address] { fillPicture(parts, picture, address); });
    } else if (file->has_value() && !(*file)->empty()) {
      picture.load(parts.renderer(), **file);
    }
  }

  void fillCover(StoreParts& parts, Picture& picture, const std::string& id) {
    const auto* page = parts.data().page(id);
    if (page == nullptr) {
      parts.await(StoreData::pageKey(id), [&parts, &picture, id] { fillCover(parts, picture, id); });
    } else if (page->has_value() && !(*page)->screenshots.empty()) {
      fillPicture(parts, picture, (*page)->screenshots.front());
    }
  }

  // The room of an icon that is on its way. A row may show another app before it arrives: `here` is gone then.
  class IconPlace final : public Flex {
  public:
    std::shared_ptr<int> here = std::make_shared<int>(0);
  };

  // Lies over a part that is one button as a whole, with the focus ring around it.
  class PressArea final : public InputArea {
  public:
    PressArea(float radius, std::function<void()> press) : m_radius(radius) {
      setFocusable(true);
      setTabStop(true);
      setOnClick([press](const PointerData&) { press(); });
      setOnKeyDown([press](const KeyData& key) {
        if (key.pressed && KeybindMatcher::matches(KeybindAction::Validate, key.sym, key.modifiers)) {
          press();
        }
      });
      setOnFocusGain([this] { sync(); });
      setOnFocusLoss([this] { sync(); });
      setOnFocusVisibleChange([this] { sync(); });
    }

  protected:
    void doLayout(Renderer& renderer) override {
      InputArea::doLayout(renderer);
      sync();
    }

  private:
    void sync() { m_ring.sync(*this, FocusRing::wanted(this), {.width = width(), .height = height(), .radius = m_radius}); }

    float m_radius;
    FocusRing m_ring;
  };

} // namespace

StoreRow::StoreRow(StoreParts& parts) : m_parts(parts) {
  const float s = parts.scale();
  setDirection(FlexDirection::Vertical);
  setAlign(FlexAlign::Stretch);
  auto body = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s,
                       .radius = Style::scaledRadius(Tokens::radiusR8, s), .minHeight = Tokens::spaceP64 * s});
  m_press = StoreParts::pressable(*body, {}, ColorRole::Fill1, [this] { m_parts.actions().show(m_id); });
  body->setRowOutset(Tokens::spaceP8 * s);
  const float side = Tokens::sizeControlL * s;
  m_art = body->addChild(ui::node({.width = side, .height = side}));
  auto words = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP2 * s, .flexGrow = 1.0F});
  m_name = static_cast<Label*>(words->addChild(parts.strong({}, Tokens::typeHeadline.size)));
  auto under = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s});
  m_android = static_cast<Flex*>(under->addChild(parts.androidTag()));
  auto summary = parts.text({}, Tokens::typeFootnote.size, ColorRole::Label2);
  summary->setFlexGrow(1.0F);
  m_summary = static_cast<Label*>(under->addChild(std::move(summary)));
  words->addChild(std::move(under));
  body->addChild(std::move(words));
  m_button = static_cast<Button*>(body->addChild(parts.plainButton(false)));
  m_button->setOnClick([this] { m_parts.act(m_id); });
  m_body = static_cast<Flex*>(addChild(std::move(body)));
  // The same height with and without the line, so rows in columns stay level.
  m_line = static_cast<Box*>(addChild(ui::box({.height = s})));
}

void StoreRow::show(const StoreApp& app, bool line) {
  const bool other = app.id != m_id;
  m_id = app.id;
  m_name->setText(app.name);
  m_summary->setText(app.summary);
  const bool android = StoreData::android(app.id);
  m_android->setVisible(android);
  m_press->setAccessible({.role = AccessibleRole::Button,
                          .name = android ? app.name + ", " + tr("android-tag") : app.name,
                          .actionName = "press"});
  const std::string& icon = app.icon.empty() ? app.iconAddress : app.icon;
  if (m_icon != icon) {
    m_icon = icon;
    while (!m_art->children().empty()) {
      (void)m_art->removeChild(m_art->children().front().get());
    }
    m_art->addChild(m_parts.icon(app, Tokens::sizeControlL));
  }
  // The pointer may rest where this row now shows another app.
  if (other) {
    m_body->setFill(m_press->hovered() ? colorSpecFromRole(ColorRole::Fill1) : clearColorSpec());
  }
  m_line->setFill(line ? colorSpecFromRole(ColorRole::Separator) : clearColorSpec());
  showState();
}

void StoreRow::showState() { m_parts.showInstall(*m_button, m_id); }

InputArea* StoreParts::pressable(Flex& flex, const std::string& name, ColorRole hover, std::function<void()> onClick) {
  auto area = std::make_unique<PressArea>(flex.radius(), std::move(onClick));
  area->setAccessible({.role = AccessibleRole::Button, .name = name, .actionName = "press"});
  area->setOnEnter([&flex, hover](const InputArea::PointerData&) { flex.setFill(colorSpecFromRole(hover)); });
  area->setOnLeave([&flex, rest = flex.fill()] { flex.setFill(rest); });
  InputArea* made = area.get();
  flex.setCover(std::move(area));
  return made;
}

std::string StoreParts::taskName(const std::string& id) { return tr("task." + id); }

void StoreParts::begin(Renderer& renderer, float scale) {
  m_renderer = &renderer;
  m_scale = scale;
  drop();
}

void StoreParts::await(const std::string& answer, std::function<void()> show) { m_awaited[answer].push_back(std::move(show)); }

void StoreParts::answered(const std::string& answer) {
  // Taken out first: what shows may wait for the next answer.
  if (const auto waiting = m_awaited.extract(answer)) {
    for (const auto& show : waiting.mapped()) {
      show();
    }
  }
}

void StoreParts::refresh() {
  for (const auto& show : m_watches) {
    show();
  }
}

void StoreParts::watch(const std::string& id, std::function<void(const StoreData::State&)> show) {
  watch([this, id, show = std::move(show)] { show(m_data.state(id)); });
}

void StoreParts::watch(std::function<void()> show) {
  show();
  m_watches.push_back(std::move(show));
}

std::unique_ptr<Label> StoreParts::text(std::string value, float size, ColorRole role, int lines) const {
  return ui::label({.text = std::move(value), .fontSize = size * m_scale, .color = colorSpecFromRole(role),
                    .maxLines = lines, .ellipsize = TextEllipsize::End});
}

std::unique_ptr<Label> StoreParts::strong(std::string value, float size) const {
  auto label = text(std::move(value), size, ColorRole::Label1);
  label->setFontWeight(FontWeight::SemiBold);
  return label;
}

std::unique_ptr<Flex> StoreParts::plate(const std::string& title) const {
  auto box = ui::column({.align = FlexAlign::Stretch, .padding = Tokens::spaceP16 * m_scale,
                         .fill = colorSpecFromRole(ColorRole::Fill1), .radius = Style::scaledRadius(Tokens::radiusR12, m_scale)});
  if (!title.empty()) {
    auto words = strong(title, Tokens::typeHeadline.size);
    auto held = ui::column({.align = FlexAlign::Stretch});
    held->setPadding(0.0F, 0.0F, Tokens::spaceP4 * m_scale, 0.0F);
    held->addChild(std::move(words));
    box->addChild(std::move(held));
    // Rows are taller than their text; with them the plate has the same room below as above.
    box->setPadding(Tokens::spaceP16 * m_scale, Tokens::spaceP16 * m_scale, Tokens::spaceP4 * m_scale, Tokens::spaceP16 * m_scale);
  }
  return box;
}

std::unique_ptr<Button> StoreParts::installButton(const std::string& id, bool primary, const std::string& size) {
  auto button = plainButton(primary);
  Button* b = button.get();
  b->setOnClick([this, id] { act(id); });
  watch([this, b, id, primary, size] { showInstall(*b, id, primary, size); });
  return button;
}

std::unique_ptr<Button> StoreParts::plainButton(bool primary) const {
  const float s = m_scale;
  // As wide as the longest word it takes on, so nothing beside it moves.
  constexpr float kRowWidth = 84.0F;
  constexpr float kPageWidth = 168.0F;
  const float height = primary ? Tokens::sizeControlL : Tokens::sizeControlM;
  auto button = ui::button({.fontSize = Tokens::typeBody.size * s, .controlHeight = height * s,
                            .variant = primary ? ButtonVariant::Primary : ButtonVariant::Default,
                            .minWidth = (primary ? kPageWidth : kRowWidth) * s,
                            .radius = primary ? height * s / 2.0F : Style::scaledRadius(Tokens::componentButtonRadius, s)});
  // Above the row that opens the app's page.
  button->setZIndex(2);
  button->setTabStop(true);
  return button;
}

void StoreParts::showInstall(Button& button, const std::string& id, bool primary, const std::string& size) const {
  const StoreData::State state = m_data.state(id);
  button.setText(state.kind == Kind::Available && primary && !size.empty() ? i18n::tr("store.install-size", "size", size)
                 : state.busy() && !state.fixed && primary                 ? tr("cancel")
                 : state.fixed && state.total == 0 && state.kind == Kind::Installing ? tr("waiting")
                                                                           : actionText(state));
  button.setTooltip(actionHint(state));
  button.setEnabled(!state.fixed);
  if (primary) {
    button.setVariant(state.busy() ? ButtonVariant::Default : ButtonVariant::Primary);
    button.setControlHeight(Tokens::sizeControlL * m_scale); // a variant brings its own
  }
}

void StoreParts::act(const std::string& id) {
  const StoreData::State now = m_data.state(id);
  if (now.busy()) {
    m_data.cancel(id);
  } else if (now.kind == Kind::Installed) {
    m_actions.launch(id);
  } else {
    m_data.install(id);
  }
}

std::unique_ptr<Node> StoreParts::icon(const StoreApp& app, float size) {
  const float side = size * m_scale;
  if (!app.icon.empty() || app.iconAddress.empty()) {
    return picture(*m_renderer, app.icon, side, "package");
  }
  const auto* file = m_data.picture(app.iconAddress);
  if (file != nullptr) {
    return picture(*m_renderer, file->value_or(std::string()), side, "package");
  }
  auto place = std::make_unique<IconPlace>();
  place->addChild(picture(*m_renderer, {}, side, "package"));
  await(StoreData::pictureKey(app.iconAddress),
        [this, side, address = app.iconAddress, node = place.get(), here = std::weak_ptr(place->here)] {
          const auto* found = m_data.picture(address);
          if (here.expired() || found == nullptr || found->value_or(std::string()).empty()) {
            return;
          }
          (void)node->removeChild(node->children().front().get());
          node->addChild(picture(*m_renderer, **found, side, "package"));
        });
  return place;
}

std::unique_ptr<Node> StoreParts::picture(Renderer& renderer, const std::string& file, float side, const std::string& stand) {
  if (file.empty()) {
    auto none = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center,
                         .fill = colorSpecFromRole(ColorRole::Fill2), .radius = side / 4.0F, .width = side, .height = side});
    none->addChild(ui::glyph({.glyph = stand, .glyphSize = side / 2.0F, .color = colorSpecFromRole(ColorRole::Label2)}));
    return none;
  }
  auto picture = std::make_unique<Picture>(side, side, 0.0F, false, ImageFit::Contain);
  picture->load(renderer, file);
  return picture;
}

std::unique_ptr<Node> StoreParts::ownIcon(Renderer& renderer, float side) {
  static IconResolver icons;
  return picture(renderer, icons.resolve("dev.andromeda.AppStore", static_cast<int>(std::ceil(side))), side, "apps");
}

std::unique_ptr<Node> StoreParts::screenshot(const std::string& address, float width, float height, bool whole) {
  auto picture = std::make_unique<Picture>(width, height, Style::scaledRadius(Tokens::radiusR12, m_scale), true,
                                           whole ? ImageFit::Contain : ImageFit::Cover);
  if (!address.empty()) {
    fillPicture(*this, *picture, address);
  }
  return picture;
}

std::unique_ptr<Node> StoreParts::cover(const std::string& id, float width, float height) {
  auto picture = std::make_unique<Picture>(width, height, Style::scaledRadius(Tokens::radiusR12, m_scale), true, ImageFit::Cover);
  fillCover(*this, *picture, id);
  return picture;
}

std::unique_ptr<Flex> StoreParts::androidTag() const {
  const float s = m_scale;
  auto tag = ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP4 * s,
                      .fill = colorSpecFromRole(ColorRole::Success, 0.13F),
                      .radius = Style::scaledRadius(Tokens::radiusR4, s)});
  auto word = text(tr("android-tag"), Tokens::typeCaption.size, ColorRole::Success);
  word->setFontWeight(FontWeight::SemiBold);
  tag->addChild(std::move(word));
  return tag;
}

std::unique_ptr<Flex> StoreParts::heading(
    const std::string& title, const std::string& note, const std::string& more, std::function<void()> onMore
) {
  const float s = m_scale;
  auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .minHeight = Tokens::sizeControlM * s});
  row->addChild(strong(title, Tokens::typeTitle3.size));
  auto words = text(note, Tokens::typeBody.size, ColorRole::Label2);
  words->setFlexGrow(1.0F);
  row->addChild(std::move(words));
  if (!more.empty()) {
    // Ends on the page's edge, over the last column: the colour alone answers the pointer.
    auto look = Button::defaultPalette(ButtonVariant::Ghost);
    look.normal.label = colorSpecFromRole(ColorRole::Label2);
    look.hover.bg = look.pressed.bg = clearColorSpec();
    row->addChild(ui::button({.text = more, .glyph = std::string("chevron-right"), .fontSize = Tokens::typeBody.size * s,
                              .glyphSize = Tokens::sizeSymbolInline * s, .controlHeight = Tokens::sizeControlM * s,
                              .customPalette = look, .paddingH = 0.0F, .onClick = std::move(onMore),
                              .configure = [](Button& b) {
                                b.setGlyphTrailing(true);
                                b.setTabStop(true);
                              }}));
  }
  return row;
}

std::unique_ptr<Flex> StoreParts::maker(const StoreApp& app, float fontSize) {
  const float s = m_scale;
  auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s});
  row->addChild(text(app.developer.empty() ? tr("maker-unknown") : app.developer, fontSize, ColorRole::Label2));
  if (app.verified) {
    row->addChild(ui::glyph({.glyph = std::string("rosette-discount-check-filled"), .glyphSize = Tokens::sizeSymbol * s,
                             .color = colorSpecFromRole(ColorRole::AccentText)}));
  }
  return row;
}

std::unique_ptr<Flex> StoreParts::row(const StoreApp& app, bool line) {
  auto row = std::make_unique<StoreRow>(*this);
  row->show(app, line);
  watch(app.id, [r = row.get()](const StoreData::State&) { r->showState(); });
  return row;
}

StoreParts::TileFrame StoreParts::tileFrame(const std::string& name, float width) const {
  const float s = m_scale;
  const float corner = Tokens::sizeControlS * s;
  TileFrame frame;
  frame.tile = ui::column({.align = FlexAlign::Center, .gap = Tokens::spaceP2 * s, .paddingV = Tokens::spaceP8 * s,
                           .radius = Style::scaledRadius(Tokens::radiusR12, s)});
  frame.art = frame.tile->addChild(ui::node({.width = kTileIcon * s + corner, .height = (kTileIcon + Tokens::spaceP8) * s}));
  auto title = strong(name, Tokens::typeHeadline.size);
  title->setMaxWidth(width - Tokens::spaceP8 * s);
  frame.tile->addChild(std::move(title));
  auto words = text(" ", Tokens::typeFootnote.size, ColorRole::Label2);
  words->setMaxWidth(width - Tokens::spaceP8 * s);
  frame.below = static_cast<Label*>(frame.tile->addChild(std::move(words)));
  return frame;
}

std::unique_ptr<Flex> StoreParts::blankTile(float width) { return tileFrame(" ", width).tile; }

std::unique_ptr<Flex> StoreParts::tile(const StoreApp& app, float width) {
  const float s = m_scale;
  const float corner = Tokens::sizeControlS * s;
  TileFrame frame = tileFrame(app.name, width);
  pressable(*frame.tile, app.name, ColorRole::Fill1, [this, id = app.id] { m_actions.show(id); });
  // The + hangs over the icon's corner without moving the icon off the centre.
  Node* art = frame.art;
  art->addChild(icon(app, kTileIcon))->setPosition(corner / 2.0F, Tokens::spaceP4 * s);
  auto add = ui::button({.glyph = std::string("plus"), .glyphSize = Tokens::sizeSymbolInline * s,
                         .controlHeight = corner, .minHeight = corner, .padding = 0.0F,
                         .radius = corner / 2.0F, .width = corner, .height = corner});
  const ColorSpec ink = colorSpecFromRole(ColorRole::Label1);
  const ColorSpec paper = colorSpecFromRole(ColorRole::SolidRegular);
  Button::ButtonPalette colors;
  colors.normal = {.bg = ink, .border = clearColorSpec(), .label = paper};
  colors.hover = colors.pressed = {.bg = colorSpecFromRole(ColorRole::Accent), .border = clearColorSpec(),
                                     .label = colorSpecFromRole(ColorRole::OnAccent)};
  colors.disabled = colors.normal;
  add->setCustomPalette(colors);
  add->setPosition(kTileIcon * s, (kTileIcon + Tokens::spaceP8) * s - corner);
  // The tile's own click lies at 1, over the whole of it.
  art->setZIndex(2);
  Button* b = add.get();
  b->setTabStop(true);
  b->setOnClick([this, id = app.id] {
    const StoreData::State now = m_data.state(id);
    if (now.busy()) {
      m_data.cancel(id);
    } else {
      m_data.install(id);
    }
  });
  art->addChild(std::move(add));
  watch(app.id, [b, below = frame.below, summary = app.summary, name = app.name](const StoreData::State& state) {
    b->setVisible(state.kind != Kind::Installed && !state.fixed);
    b->setGlyph(state.busy() ? "x" : state.kind == Kind::Failed ? "refresh" : "plus");
    b->setTooltip(state.busy()                 ? tr("cancel")
                  : state.kind == Kind::Failed ? store_words::failure(state.reason, state.source)
                                               : i18n::tr("store.install-app", "name", name));
    below->setText(state.busy() ? actionText(state) : state.kind == Kind::Failed ? tr("failed.short") : summary);
  });
  return std::move(frame.tile);
}

std::unique_ptr<Flex> StoreParts::task(const StoreTask& task) {
  const float s = m_scale;
  auto tile = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s, .paddingH = Tokens::spaceP16 * s,
                       .fill = colorSpecFromRole(ColorRole::Fill1), .radius = Style::scaledRadius(Tokens::radiusR12, s),
                       .minHeight = Tokens::sizeControlXl * s});
  pressable(*tile, taskName(task.id), ColorRole::Fill2, [this, id = task.id] { m_actions.compare(id); });
  auto name = text(taskName(task.id), Tokens::typeBody.size, ColorRole::Label1);
  name->setFlexGrow(1.0F);
  name->setFontWeight(FontWeight::Medium);
  tile->addChild(std::move(name));
  for (const StoreApp& app : m_data.appsOf(task)) {
    tile->addChild(icon(app, Tokens::sizeControlS));
  }
  return tile;
}

std::size_t StoreParts::columnsFor(float width, float least, float gap, std::size_t most) {
  const auto fit = static_cast<std::size_t>(std::max(1.0F, std::floor((width + gap) / (least + gap))));
  return std::min(fit, most);
}

std::unique_ptr<Flex> StoreParts::grid(
    std::vector<std::unique_ptr<Flex>> cells, std::size_t columns, float width, float columnGap, float rowGap
) const {
  const float cell = std::floor((width - columnGap * static_cast<float>(columns - 1)) / static_cast<float>(columns));
  auto rows = ui::column({.align = FlexAlign::Stretch, .gap = rowGap});
  for (std::size_t start = 0; start < cells.size(); start += columns) {
    auto row = ui::row({.align = FlexAlign::Stretch, .justify = FlexJustify::SpaceBetween, .gap = columnGap});
    for (std::size_t i = start; i < start + columns; ++i) {
      auto node = i < cells.size() ? std::move(cells[i]) : ui::row({});
      node->setMinWidth(cell);
      node->setMaxWidth(cell);
      row->addChild(std::move(node));
    }
    rows->addChild(std::move(row));
  }
  return rows;
}
