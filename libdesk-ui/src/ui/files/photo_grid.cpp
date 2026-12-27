#include "ui/files/photo_grid.h"

#include "core/input/input_codes.h"
#include "core/input/key_modifiers.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "platform/input_events.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {
  constexpr Logger kLog("photo-grid");
  constexpr float kRowHeight = 144.0F;
  constexpr int kPastePx = 96; // the filmstrip's size: already in the cache
  constexpr float kRailWidth = 72.0F;
  constexpr float kDragStart = 6.0F;
  constexpr float kTickStep = 11.0F;    // between two months, where there is room
  constexpr float kTickStepMin = 3.0F;
  constexpr float kTickNow = 3.0F; // the mark of the month in view
  const float& kHeaderHeight = Tokens::sizeControlM;
  const float& kYearHeight = Tokens::spaceP24;
  const float& kEdge = Tokens::spaceP24;
  const float& kMark = Tokens::spaceP20;
  const float& kMarkInset = Tokens::spaceP8;

  ColorSpec role(ColorRole r) { return colorSpecFromRole(r); }
  // On a photo: white with a dark edge, on every scheme.
  constexpr Color kOnPhoto{1.0F, 1.0F, 1.0F, 1.0F};
  constexpr Color kOnPhotoShade{0.0F, 0.0F, 0.0F, 0.64F};

  // Fixed decode sizes, so that a resize does not start a decode per frame.
  int pictureSize(float px) { return px <= 256.0F ? 256 : px <= 512.0F ? 512 : 1024; }

  std::string clock(int seconds) {
    return seconds >= 3600 ? std::format("{}:{:02}:{:02}", seconds / 3600, seconds / 60 % 60, seconds % 60)
                           : std::format("{}:{:02}", seconds / 60, seconds % 60);
  }

  Button::ButtonPalette plainButton(ColorRole label) {
    const Button::ButtonStateColors rest{.bg = clearColorSpec(), .border = clearColorSpec(), .label = role(label)};
    Button::ButtonStateColors hover = rest;
    hover.bg = role(ColorRole::Fill1);
    Button::ButtonStateColors pressed = rest;
    pressed.bg = role(ColorRole::Fill2);
    return {.normal = rest, .hover = hover, .pressed = pressed, .disabled = rest};
  }
} // namespace

// As tall as every row together; its children stand where PhotoGrid puts them.
class PhotoGrid::Canvas final : public Node {
public:
  void setExtent(float width, float height) {
    m_w = width;
    m_h = height;
    setSize(width, height);
  }

protected:
  LayoutSize doMeasure(Renderer& /*renderer*/, const LayoutConstraints& constraints) override {
    return constraints.constrain(LayoutSize{.width = m_w, .height = m_h});
  }
  void doLayout(Renderer& /*renderer*/) override {}
  void doArrange(Renderer& /*renderer*/, const LayoutRect& rect) override {
    setPosition(rect.x, rect.y);
    setSize(m_w, m_h);
  }

private:
  float m_w = 0.0F;
  float m_h = 0.0F;
};

class PhotoGrid::Tile final : public Node {
public:
  struct Look {
    bool selected = false;
    bool mark = false; // the round mark shows
    bool cursor = false;
    bool starred = false;
  };

  explicit Tile(float scale) : m_scale(scale) {
    const float r = Style::scaledRadius(Tokens::radiusR8, scale);
    m_ring = static_cast<Box*>(addChild(ui::box({.radius = r + kRing * scale})));
    m_blank = static_cast<Box*>(addChild(ui::box({.fill = role(ColorRole::Fill1), .radius = r})));
    m_kind = static_cast<Glyph*>(addChild(ui::glyph({.glyphSize = Tokens::sizeSymbolL * scale, .color = role(ColorRole::Label3)})));
    m_image = static_cast<Image*>(addChild(std::make_unique<Image>()));
    m_image->setFit(ImageFit::Cover);
    m_image->setRadius(r);
    m_mark = static_cast<Box*>(addChild(ui::box({.radius = kMark * scale / 2.0F})));
    m_check = static_cast<Glyph*>(addChild(ui::glyph(
        {.glyph = std::string("check"), .glyphSize = Tokens::sizeSymbolInline * scale, .color = role(ColorRole::OnAccent)})));
    m_star = static_cast<Glyph*>(addChild(ui::glyph({.glyph = std::string("star-filled"), .glyphSize = Tokens::sizeSymbolInline * scale})));
    m_star->setColor(kOnPhoto);
    m_star->setShadow(kOnPhotoShade, 0.0F, scale);
    m_label = static_cast<Label*>(addChild(ui::label(
        {.fontSize = Style::fontSizeCaption * scale, .fontWeight = FontWeight::SemiBold, .maxLines = 1})));
    m_label->setColor(kOnPhoto);
    m_label->setShadow(kOnPhotoShade, 0.0F, scale);
    setHitTestVisible(false);
  }

  void bind(Renderer& renderer, const Item& item, const Look& look) {
    const float s = m_scale;
    const float w = width();
    const float h = height();
    m_blank->setPosition(0.0F, 0.0F);
    m_blank->setSize(w, h);
    m_image->setPosition(0.0F, 0.0F);
    m_image->setSize(w, h);
    m_kind->setGlyph(item.video ? "movie" : "photo"); // behind the picture: what is there until it comes
    m_kind->layout(renderer);
    m_kind->setPosition(std::round((w - m_kind->width()) / 2.0F), std::round((h - m_kind->height()) / 2.0F));
    const float ring = kRing * s;
    m_ring->setVisible(look.selected || look.cursor);
    m_ring->setPosition(-ring, -ring);
    m_ring->setSize(w + ring * 2.0F, h + ring * 2.0F);
    m_ring->setFill(look.selected ? role(ColorRole::Accent) : focusRingColorSpec());

    const float mark = kMark * s;
    const float inset = kMarkInset * s;
    const float markX = Style::rtl() ? w - inset - mark : inset;
    m_mark->setVisible(look.mark || look.selected);
    m_mark->setPosition(markX, inset);
    m_mark->setSize(mark, mark);
    if (look.selected) {
      m_mark->setFill(role(ColorRole::Accent));
      m_mark->setBorder(clearColorSpec(), 0.0F);
    } else {
      m_mark->setFill(Color{0.0F, 0.0F, 0.0F, 0.18F});
      m_mark->setBorder(Color{1.0F, 1.0F, 1.0F, 0.9F}, 1.5F * s);
    }
    m_check->setVisible(look.selected);
    m_check->layout(renderer);
    m_check->setPosition(std::round(markX + (mark - m_check->width()) / 2.0F), std::round(inset + (mark - m_check->height()) / 2.0F));

    m_star->setVisible(look.starred);
    m_star->layout(renderer);
    m_star->setPosition(Style::rtl() ? w - inset - m_star->width() : inset, h - inset - m_star->height());
    const std::string text = item.video && item.seconds >= 0 ? clock(item.seconds) : item.video ? i18n::tr("photo-grid.video") : item.raw ? "RAW" : std::string();
    m_label->setVisible(!text.empty());
    if (!text.empty()) {
      m_label->setText(text);
      m_label->layout(renderer);
      m_label->setPosition(Style::rtl() ? inset : w - inset - m_label->width(), h - inset - m_label->height());
    }
    Accessible& a = accessibleState();
    a.role = AccessibleRole::ListItem;
    a.name = std::filesystem::path(item.path).filename().string();
    a.selected = look.selected;
  }

  // The picture of this path and size; the old one is let go after the new one is held.
  void show(Renderer& renderer, ThumbnailService& thumbs, const std::string& path, int px, ThumbnailService::Priority priority) {
    if (m_path != path || m_px != px) {
      const std::string oldPath = std::exchange(m_path, path);
      const int oldPx = std::exchange(m_px, px);
      (void)thumbs.acquire(path, px, priority);
      if (!oldPath.empty()) {
        thumbs.release(oldPath, oldPx);
      }
    }
    const TextureHandle picture = thumbs.peek(path, px);
    m_image->setExternalTexture(renderer, picture);
    m_image->setVisible(picture.id != 0);
    m_kind->setVisible(picture.id == 0 && !thumbs.pending(path, px));
    picture.id != 0 ? m_label->setColor(kOnPhoto) : m_label->setColor(role(ColorRole::Label2));
    picture.id != 0 ? m_label->setShadow(kOnPhotoShade, 0.0F, m_scale) : m_label->clearShadow();
  }
  void letGo(ThumbnailService* thumbs) {
    if (thumbs != nullptr && !m_path.empty()) {
      thumbs->release(m_path, m_px);
    }
    m_path.clear();
    index = static_cast<std::size_t>(-1);
  }

  static constexpr float kRing = 3.0F;
  std::size_t index = static_cast<std::size_t>(-1);

private:
  float m_scale;
  Box* m_ring = nullptr;
  Box* m_blank = nullptr;
  Glyph* m_kind = nullptr;
  Image* m_image = nullptr;
  Box* m_mark = nullptr;
  Glyph* m_check = nullptr;
  Glyph* m_star = nullptr;
  Label* m_label = nullptr;
  std::string m_path;
  int m_px = 0;
};

PhotoGrid::PhotoGrid(float scale, ThumbnailService* thumbnails, AnimationManager& animations, Host host, std::shared_ptr<State> state)
    : m_scale(scale), m_thumbs(thumbnails), m_animations(animations), m_host(std::move(host)), m_state(std::move(state)),
      m_data(std::make_shared<Data>()) {
  const float s = scale;
  if (m_thumbs != nullptr) {
    m_thumbWake = m_thumbs->subscribePendingUpload([this] {
      if (visible()) {
        redraw();
      }
    });
  }
  auto scroll = ui::scrollView({.out = &m_scroll, .state = &m_state->scroll, .contentScale = s, .scrollbarVisible = false,
                                .viewportPaddingH = 0.0F, .viewportPaddingV = 0.0F});
  m_scroll->setOnScrollChanged([this](float) {
    m_hovered.reset();
    redraw();
  });
  m_canvas = static_cast<Canvas*>(m_scroll->content()->addChild(std::make_unique<Canvas>()));
  auto input = ui::inputArea({.focusable = true, .zIndex = 50});
  input->setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_RIGHT}));
  input->setOnEnter([this](const InputArea::PointerData& data) { setHovered(indexAt(data.localX, data.localY)); });
  input->setOnMotion([this](const InputArea::PointerData& data) { move(data); });
  input->setOnLeave([this] { setHovered(std::nullopt); });
  input->setOnPress([this](const InputArea::PointerData& data) { data.pressed ? press(data) : release(data); });
  input->setOnCancel([this] {
    m_pressed.reset();
    m_markPress = false;
  });
  m_input = static_cast<InputArea*>(m_canvas->addChild(std::move(input)));
  addChild(std::move(scroll));

  // The years down the side: a mark for each month, a press or a drag goes there.
  m_rail = addChild(std::make_unique<Node>());
  m_railNow = static_cast<Box*>(m_rail->addChild(ui::box({.fill = role(ColorRole::AccentText), .radius = kTickNow * s / 2.0F})));
  auto railInput = ui::inputArea({.zIndex = 2});
  railInput->setOnEnter([this](const InputArea::PointerData& data) {
    m_railHover = monthAt(data.localY);
    redraw();
  });
  railInput->setOnMotion([this](const InputArea::PointerData& data) {
    m_railHover = monthAt(data.localY);
    if (m_railDrag && m_railHover) {
      goToMonth(*m_railHover);
    }
    redraw();
  });
  railInput->setOnLeave([this] {
    m_railHover.reset();
    redraw();
  });
  railInput->setOnPress([this](const InputArea::PointerData& data) {
    m_railDrag = data.pressed;
    if (const auto month = data.pressed ? monthAt(data.localY) : std::nullopt) {
      m_railHover = month;
      goToMonth(*month);
    }
  });
  railInput->setOnCancel([this] { m_railDrag = false; });
  m_railInput = static_cast<InputArea*>(m_rail->addChild(std::move(railInput)));
  auto chip = ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP12 * s, .fill = role(ColorRole::Popover),
                       .radius = Tokens::spaceP32 * s / 2.0F, .border = role(ColorRole::Stroke), .borderWidth = std::max(1.0F, s / 2.0F),
                       .minHeight = Tokens::spaceP32 * s, .maxHeight = Tokens::spaceP32 * s});
  chip->addChild(ui::label({.out = &m_railChipText, .fontSize = Style::fontSizeBody * s, .fontWeight = FontWeight::SemiBold,
                            .color = role(ColorRole::Label1), .maxLines = 1}));
  chip->setHitTestVisible(false);
  chip->setZIndex(3);
  chip->setVisible(false);
  m_railChip = static_cast<Flex*>(addChild(std::move(chip)));

  // What can be done with the picked photos.
  auto bar = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP2 * s, .paddingH = Tokens::spaceP8 * s,
                      .fill = role(ColorRole::Popover), .radius = Tokens::spaceP48 * s / 2.0F, .border = role(ColorRole::Stroke),
                      .borderWidth = std::max(1.0F, s / 2.0F), .minHeight = Tokens::spaceP48 * s, .maxHeight = Tokens::spaceP48 * s});
  const auto line = [&] {
    return ui::box({.fill = role(ColorRole::Separator), .width = std::max(1.0F, s), .height = Tokens::spaceP20 * s});
  };
  bar->addChild(ui::row({.paddingH = Tokens::spaceP12 * s},
                        ui::label({.out = &m_count, .fontSize = Style::fontSizeBody * s, .fontWeight = FontWeight::SemiBold,
                                   .color = role(ColorRole::Label1), .maxLines = 1})));
  bar->addChild(line());
  const auto button = [&](std::size_t slot, const char* glyph, std::optional<std::string> text, std::optional<std::string> tooltip,
                          std::function<void()> onClick) {
    auto b = ui::button({.out = &m_barButtons[slot], .text = std::move(text), .glyph = *glyph != '\0' ? std::optional(std::string(glyph)) : std::nullopt,
                         .fontSize = Style::fontSizeBody * s, .glyphSize = Tokens::sizeSymbol * s, .variant = ButtonVariant::Ghost,
                         .customPalette = plainButton(ColorRole::Label1), .tooltip = std::move(tooltip),
                         .paddingV = 0.0F, .paddingH = Tokens::spaceP12 * s, .gap = Tokens::spaceP8 * s,
                         .radius = Tokens::spaceP32 * s / 2.0F, .height = Tokens::spaceP32 * s, .onClick = std::move(onClick)});
    bar->addChild(std::move(b));
  };
  const auto act = [this](std::size_t slot, const char* id) {
    return [this, slot, id] {
      float x = 0.0F;
      float y = 0.0F;
      Node::mapToScene(m_barButtons[slot], m_barButtons[slot]->width() / 2.0F, 0.0F, x, y);
      kLog.debug("photos action {} {}", id, m_state->selected.size()); // tests/e2e/photos_library.sh
      m_host.action(id, x, y);
    };
  };
  button(0, "share", i18n::tr("photo-grid.send"), std::nullopt, act(0, "share"));
  button(1, "star", i18n::tr("photo-grid.star"), std::nullopt, act(1, "favourite"));
  button(2, "", i18n::tr("photo-grid.paste"), i18n::tr("photo-grid.paste-tip"), act(2, "paste"));
  button(3, "trash", i18n::tr("photo-grid.delete"), std::nullopt, act(3, "trash"));
  bar->addChild(line());
  button(4, "x", std::nullopt, i18n::tr("photo-grid.done"), [this] { clearSelection(); });
  auto picture = std::make_unique<Image>();
  picture->setFit(ImageFit::Cover);
  picture->setRadius(Tokens::spaceP4 * s);
  picture->setSize(Tokens::spaceP32 * s, Tokens::spaceP24 * s);
  m_pastePicture = static_cast<Image*>(m_barButtons[2]->insertChildAt(0, std::move(picture)));
  m_barShadow = static_cast<Box*>(addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Shadow, isResolvedLightTheme() ? 0.24F : 0.5F),
                                                    .radius = Tokens::spaceP48 * s / 2.0F, .visible = false})));
  m_barShadow->setShadow(Tokens::spaceP24 * s, Tokens::spaceP8 * s);
  m_barShadow->setHitTestVisible(false);
  m_barShadow->setZIndex(4);
  bar->setZIndex(5);
  bar->setVisible(false);
  m_bar = static_cast<Flex*>(addChild(std::move(bar)));
  setClipChildren(true);
}

PhotoGrid::~PhotoGrid() {
  if (m_host.gone) {
    m_host.gone(this);
  }
  for (Tile* tile : m_tiles) {
    tile->letGo(m_thumbs);
  }
  if (m_thumbs != nullptr && !m_pastePath.empty()) {
    m_thumbs->release(m_pastePath, kPastePx);
  }
}

void PhotoGrid::setData(std::shared_ptr<const Data> data) {
  // The photo at the top of the view keeps its place while others come or go above it.
  if (!m_rows.rows.empty() && m_state->scroll.offset > 0.0F && !m_data->items.empty()) {
    const std::size_t row = photoRowAt(m_rows, m_state->scroll.offset);
    if (row < m_rows.rows.size()) {
      const PhotoRow& top = m_rows.rows[row];
      m_keep = {m_data->items[top.first].path, top.y - m_state->scroll.offset};
    }
  }
  m_data = std::move(data);
  m_starts.clear();
  m_months.clear();
  for (std::size_t i = 0; i < m_data->sections.size(); ++i) {
    const Section& section = m_data->sections[i];
    m_starts.push_back(section.first);
    if (section.year != 0 && (m_months.empty() || m_months.back().year != section.year || m_months.back().month != section.month)) {
      m_months.push_back({.year = section.year, .month = section.month, .section = i});
    }
  }
  m_aspects.clear();
  m_aspects.reserve(m_data->items.size());
  std::set<std::string> kept;
  for (const Item& item : m_data->items) {
    m_aspects.push_back(item.aspect);
    if (!m_state->selected.empty() && m_state->selected.contains(item.path)) {
      kept.insert(item.path);
    }
  }
  const bool fewer = kept.size() != m_state->selected.size();
  m_state->selected = std::move(kept);
  m_rowsWidth = -1.0F;
  m_hovered.reset();
  m_pressed.reset();
  for (Tile* tile : m_tiles) {
    tile->index = static_cast<std::size_t>(-1);
  }
  if (fewer) {
    changed();
  }
  redraw();
}

void PhotoGrid::refresh() { redraw(); }

void PhotoGrid::redraw() {
  markLayoutDirty();
  if (m_host.invalidate) {
    m_host.invalidate();
  }
}

float PhotoGrid::bottomRoom() const {
  return m_bar->visible() ? (Tokens::spaceP48 + Tokens::spaceP20 + Tokens::spaceP12) * m_scale : Tokens::spaceP16 * m_scale;
}

void PhotoGrid::clearSelection() {
  if (!m_state->selected.empty()) {
    m_state->selected.clear();
    changed();
  }
}

void PhotoGrid::selectAll() {
  if (!m_data->items.empty()) {
    selectRange(0, m_data->items.size() - 1);
  }
}

void PhotoGrid::changed() {
  kLog.debug("photos picked {}", m_state->selected.size()); // tests/e2e/photos_library.sh
  if (m_host.selectionChanged) {
    m_host.selectionChanged();
  }
  redraw();
}

void PhotoGrid::doArrange(Renderer& renderer, const LayoutRect& rect) {
  setPosition(rect.x, rect.y);
  setSize(rect.width, rect.height);
  doLayout(renderer);
}

void PhotoGrid::doLayout(Renderer& renderer) {
  if (width() <= 0.0F || height() <= 0.0F) {
    return;
  }
  layoutRows(width());
  const float bottom = (m_state->selected.empty() ? Tokens::spaceP24 : Tokens::spaceP48 * 2.0F) * m_scale;
  m_canvas->setExtent(width(), std::max(m_rows.height + Tokens::spaceP8 * m_scale + bottom, height()));
  m_input->setPosition(0.0F, 0.0F);
  m_input->setSize(m_canvas->width(), m_canvas->height());
  if (m_keep) {
    if (const auto index = indexOf(m_keep->first)) {
      m_scroll->setScrollOffset(std::max(0.0F, m_rows.rows[rowOf(*index)].y - m_keep->second));
    }
    m_keep.reset();
  }
  m_scroll->arrange(renderer, LayoutRect{.x = 0.0F, .y = 0.0F, .width = width(), .height = height()});
  if (!m_state->reveal.empty() && !m_data->items.empty()) { // the first read may still be under way
    const auto index = indexOf(std::exchange(m_state->reveal, {}));
    if (index) {
      reveal(*index);
      m_scroll->arrange(renderer, LayoutRect{.x = 0.0F, .y = 0.0F, .width = width(), .height = height()});
    }
  }
  layoutTiles(renderer);
  layoutRail(renderer);
  layoutBar(renderer);
  const bool empty = m_data->items.empty() && !m_data->emptyTitle.empty();
  if (const std::string key = empty ? m_data->emptyGlyph + m_data->emptyTitle + m_data->emptyBody : std::string(); key != m_emptyKey) {
    m_emptyKey = key;
    if (m_empty != nullptr) {
      (void)removeChild(m_empty);
      m_empty = nullptr;
    }
    if (empty) {
      m_empty = addChild(ui::emptyState({.glyph = m_data->emptyGlyph, .title = m_data->emptyTitle, .body = m_data->emptyBody, .scale = m_scale}));
      m_empty->setHitTestVisible(false);
    }
  }
  if (m_empty != nullptr) {
    const LayoutSize size = m_empty->measure(renderer, LayoutConstraints::available(width(), height()));
    m_empty->arrange(renderer, LayoutRect{.x = std::round((width() - size.width) / 2.0F), .y = std::round((height() - size.height) / 2.0F),
                                          .width = size.width, .height = size.height});
  }
}

void PhotoGrid::layoutRows(float width) {
  if (width == m_rowsWidth) {
    return;
  }
  const float s = m_scale;
  // A new width moves every row: the photo in view stays in view.
  if (m_rowsWidth > 0.0F && !m_keep && !m_rows.rows.empty() && m_state->scroll.offset > 0.0F) {
    const PhotoRow& top = m_rows.rows[std::min(photoRowAt(m_rows, m_state->scroll.offset), m_rows.rows.size() - 1)];
    m_keep = {m_data->items[top.first].path, top.y - m_state->scroll.offset};
  }
  m_rowsWidth = width;
  const bool rail = m_months.size() > 1;
  m_rows = layoutPhotoRows(m_aspects, m_starts, {.width = width - kEdge * s - (rail ? kRailWidth * s : kEdge * s),
                                                 .height = kRowHeight * s, .gap = Tokens::spaceP4 * s,
                                                 .header = kHeaderHeight * s, .space = Tokens::spaceP16 * s});
  for (PhotoRow& row : m_rows.rows) {
    row.y += Tokens::spaceP8 * s;
  }
  for (float& y : m_rows.sections) {
    y += Tokens::spaceP8 * s;
  }
}

std::size_t PhotoGrid::rowOf(std::size_t index) const {
  const auto it = std::ranges::upper_bound(m_rows.rows, index, {}, &PhotoRow::first);
  return it == m_rows.rows.begin() ? 0 : static_cast<std::size_t>(it - m_rows.rows.begin()) - 1;
}

LayoutRect PhotoGrid::itemRect(std::size_t index) const {
  const PhotoRow& row = m_rows.rows[rowOf(index)];
  float x = kEdge * m_scale;
  for (std::size_t i = row.first; i < index; ++i) {
    x += photoRowAspect(m_aspects[i]) * row.height + Tokens::spaceP4 * m_scale;
  }
  const float w = photoRowAspect(m_aspects[index]) * row.height;
  return {.x = Style::rtl() ? width() - x - w : x, .y = row.y, .width = w, .height = row.height};
}

std::optional<std::size_t> PhotoGrid::indexAt(float x, float y) const {
  if (m_rows.rows.empty()) {
    return std::nullopt;
  }
  const PhotoRow& row = m_rows.rows[photoRowAt(m_rows, y)];
  if (y < row.y || y > row.y + row.height) {
    return std::nullopt;
  }
  for (std::size_t i = row.first; i < row.first + row.count; ++i) {
    const LayoutRect rect = itemRect(i);
    if (x >= rect.x && x < rect.x + rect.width) {
      return i;
    }
  }
  return std::nullopt;
}

std::optional<std::size_t> PhotoGrid::indexOf(const std::string& path) const {
  const auto it = std::ranges::find(m_data->items, path, &Item::path);
  return it == m_data->items.end() ? std::nullopt : std::optional(static_cast<std::size_t>(it - m_data->items.begin()));
}

bool PhotoGrid::onMark(std::size_t index, float x, float y) const {
  const LayoutRect rect = itemRect(index);
  const float reach = (kMark + kMarkInset * 2.0F) * m_scale; // easier to hit than it looks
  const float in = Style::rtl() ? rect.x + rect.width - x : x - rect.x;
  return in >= 0.0F && in < reach && y >= rect.y && y - rect.y < reach;
}

void PhotoGrid::layoutTiles(Renderer& renderer) {
  const float top = m_scroll->scrollPosition();
  const float bottom = top + height();
  const float ahead = height() / 2.0F; // pictures are asked for before they come into view
  std::vector<std::size_t> wanted;
  for (std::size_t r = m_rows.rows.empty() ? 0 : photoRowAt(m_rows, top - ahead); r < m_rows.rows.size() && m_rows.rows[r].y < bottom + ahead; ++r) {
    for (std::size_t i = m_rows.rows[r].first; i < m_rows.rows[r].first + m_rows.rows[r].count; ++i) {
      wanted.push_back(i);
    }
  }
  // A tile keeps its photo while that is wanted; the others take the new ones.
  std::vector<Tile*> bound(wanted.size(), nullptr);
  std::vector<Tile*> spare;
  for (Tile* tile : m_tiles) {
    const auto it = std::ranges::lower_bound(wanted, tile->index);
    if (it != wanted.end() && *it == tile->index) {
      bound[static_cast<std::size_t>(it - wanted.begin())] = tile;
    } else {
      spare.push_back(tile);
    }
  }
  const bool picking = !m_state->selected.empty();
  for (std::size_t i = 0; i < wanted.size(); ++i) {
    if (bound[i] == nullptr) {
      if (spare.empty()) {
        m_tiles.push_back(static_cast<Tile*>(m_canvas->addChild(std::make_unique<Tile>(m_scale))));
        bound[i] = m_tiles.back();
      } else {
        bound[i] = spare.back();
        spare.pop_back();
      }
    }
    Tile& tile = *bound[i];
    const std::size_t index = wanted[i];
    const Item& item = m_data->items[index];
    const LayoutRect rect = itemRect(index);
    const bool inView = rect.y + rect.height > top && rect.y < bottom;
    tile.index = index;
    tile.setVisible(true);
    tile.setPosition(rect.x, rect.y);
    tile.setSize(rect.width, rect.height);
    tile.bind(renderer, item,
              {.selected = picking && m_state->selected.contains(item.path), .mark = picking || m_hovered == index,
               .cursor = m_state->ring && item.path == m_state->cursor, .starred = m_host.starred && m_host.starred(item.path)});
    if (m_thumbs != nullptr) {
      tile.show(renderer, *m_thumbs, item.path, pictureSize(std::max(rect.width, rect.height) * renderer.renderScale()),
                inView ? ThumbnailService::Priority::Visible : ThumbnailService::Priority::Prefetch);
    }
  }
  for (Tile* tile : spare) {
    tile->letGo(m_thumbs);
    tile->setVisible(false);
  }
  layoutHeadings(renderer, top - ahead, bottom + ahead);
}

void PhotoGrid::layoutHeadings(Renderer& renderer, float top, float bottom) {
  const float s = m_scale;
  std::size_t used = 0;
  const auto first = std::ranges::lower_bound(m_rows.sections, top - kHeaderHeight * s);
  for (auto it = first; it != m_rows.sections.end() && *it < bottom; ++it, ++used) {
    const auto index = static_cast<std::size_t>(it - m_rows.sections.begin());
    if (used == m_headings.size()) {
      Heading heading;
      auto row = ui::row({.align = FlexAlign::End, .gap = Tokens::spaceP8 * s});
      row->addChild(ui::label({.out = &heading.title, .fontSize = Style::fontSizeTitle * s, .fontWeight = FontWeight::SemiBold,
                               .color = role(ColorRole::Label1), .maxLines = 1}));
      row->addChild(ui::label({.out = &heading.detail, .fontSize = Style::fontSizeBody * s, .color = role(ColorRole::Label2), .maxLines = 1}));
      row->addChild(ui::glyph({.out = &heading.chevron, .glyph = std::string(Style::rtl() ? "chevron-left" : "chevron-right"),
                               .glyphSize = Tokens::sizeSymbolInline * s, .color = role(ColorRole::Label2)}));
      row->setHitTestVisible(false);
      heading.row = static_cast<Flex*>(m_canvas->addChild(std::move(row)));
      m_headings.push_back(heading);
    }
    Heading& heading = m_headings[used];
    const Section& section = index < m_data->sections.size() ? m_data->sections[index] : Section{};
    heading.title->setText(section.title);
    heading.detail->setText(section.detail);
    heading.detail->setVisible(!section.detail.empty());
    heading.chevron->setVisible(!section.opens.empty());
    heading.chevron->setParticipatesInLayout(!section.opens.empty());
    heading.row->setVisible(true);
    const float room = std::max(0.0F, width() - (kEdge + kRailWidth) * s);
    const LayoutSize size = heading.row->measure(renderer, LayoutConstraints::available(room, kHeaderHeight * s));
    heading.row->arrange(renderer, LayoutRect{.x = Style::rtl() ? width() - kEdge * s - size.width : kEdge * s,
                                              .y = *it + std::round((Tokens::spaceP24 * s - size.height) / 2.0F),
                                              .width = size.width, .height = size.height});
  }
  for (std::size_t i = used; i < m_headings.size(); ++i) {
    m_headings[i].row->setVisible(false);
  }
}

void PhotoGrid::layoutRail(Renderer& renderer) {
  const float s = m_scale;
  const bool shown = m_months.size() > 1 && !m_rows.sections.empty();
  m_rail->setVisible(shown);
  m_railChip->setVisible(shown && m_railHover.has_value());
  if (!shown) {
    return;
  }
  const float w = kRailWidth * s;
  const float railX = Style::rtl() ? 0.0F : width() - w;
  m_rail->setPosition(railX, 0.0F);
  m_rail->setSize(w, height());
  m_railInput->setPosition(0.0F, 0.0F);
  m_railInput->setSize(w, height());

  // Every year has its number and a mark per month with photos. Short of room the marks move closer, then years share.
  std::size_t years = 0;
  for (std::size_t i = 0; i < m_months.size(); ++i) {
    years += i == 0 || m_months[i].year != m_months[i - 1].year ? 1 : 0;
  }
  const float room = height() - Tokens::spaceP24 * 2.0F * s;
  const float marks = room - static_cast<float>(years) * kYearHeight * s;
  const float step = std::clamp(marks / static_cast<float>(m_months.size()), kTickStepMin * s, kTickStep * s);
  const float all = static_cast<float>(years) * kYearHeight * s + step * static_cast<float>(m_months.size());
  const float squeeze = std::min(1.0F, room / all);
  float y = Tokens::spaceP24 * s;
  std::size_t labels = 0;
  float labelEnd = -1000.0F;
  const auto now = std::ranges::upper_bound(m_rows.sections, m_scroll->scrollPosition() + kHeaderHeight * s + Tokens::spaceP16 * s);
  const auto section = static_cast<std::size_t>(std::max<std::ptrdiff_t>(0, now - m_rows.sections.begin() - 1));
  const auto after = std::ranges::upper_bound(m_months, section, {}, &Month::section);
  const std::size_t current = after == m_months.begin() ? 0 : static_cast<std::size_t>(after - m_months.begin()) - 1;
  const float edge = Tokens::spaceP16 * s;
  for (std::size_t i = 0; i < m_months.size(); ++i) {
    Month& month = m_months[i];
    if (i == 0 || month.year != m_months[i - 1].year) {
      if (y >= labelEnd) {
        if (labels == m_years.size()) {
          m_years.push_back(static_cast<Label*>(m_rail->addChild(ui::label(
              {.fontSize = Style::fontSizeCaption * s, .fontWeight = FontWeight::SemiBold, .maxLines = 1}))));
        }
        Label& label = *m_years[labels++];
        label.setVisible(true);
        label.setText(std::to_string(month.year));
        label.setColor(role(month.year == m_months[current].year ? ColorRole::Label1 : ColorRole::Label2));
        label.layout(renderer);
        label.setPosition(Style::rtl() ? edge : w - edge - label.width(), std::round(y));
        labelEnd = y + label.height();
      }
      y += kYearHeight * s * squeeze;
    }
    month.y = y;
    if (i == m_ticks.size()) {
      m_ticks.push_back(static_cast<Box*>(m_rail->addChild(ui::box({.fill = role(ColorRole::Label3), .radius = s}))));
    }
    Box& tick = *m_ticks[i];
    const float tickW = Tokens::spaceP8 * s;
    tick.setVisible(y >= labelEnd);
    tick.setPosition(Style::rtl() ? edge : w - edge - tickW, std::round(y));
    tick.setSize(tickW, Tokens::spaceP2 * s);
    if (i == current) {
      const float nowW = Tokens::spaceP20 * s;
      m_railNow->setPosition(Style::rtl() ? edge : w - edge - nowW, std::round(y - 0.5F * s));
      m_railNow->setSize(nowW, kTickNow * s);
      tick.setVisible(false);
    }
    y += step * squeeze;
  }
  for (std::size_t i = labels; i < m_years.size(); ++i) {
    m_years[i]->setVisible(false);
  }
  for (std::size_t i = m_months.size(); i < m_ticks.size(); ++i) {
    m_ticks[i]->setVisible(false);
  }
  if (m_railHover && *m_railHover < m_months.size()) {
    const Month& month = m_months[*m_railHover];
    const auto name = static_cast<std::size_t>(std::clamp(month.month, 1, 12) - 1);
    m_railChipText->setText(name < m_data->months.size() ? std::format("{} {}", m_data->months[name], month.year) : std::to_string(month.year));
    const LayoutSize size = m_railChip->measure(renderer, LayoutConstraints::available(width(), height()));
    const float gap = Tokens::spaceP8 * s;
    m_railChip->arrange(renderer, LayoutRect{.x = Style::rtl() ? w + gap : railX - gap - size.width,
                                             .y = std::clamp(std::round(month.y - size.height / 2.0F), gap, height() - gap - size.height),
                                             .width = size.width, .height = size.height});
  }
}

std::optional<std::size_t> PhotoGrid::openSectionAt(float x, float y) const {
  const auto it = std::ranges::upper_bound(m_rows.sections, y);
  if (it == m_rows.sections.begin()) {
    return std::nullopt;
  }
  const auto section = static_cast<std::size_t>(it - m_rows.sections.begin()) - 1;
  const float in = Style::rtl() ? width() - x : x;
  return y < m_rows.sections[section] + kHeaderHeight * m_scale && in >= kEdge * m_scale && !m_data->sections[section].opens.empty()
             ? std::optional(section)
             : std::nullopt;
}

std::optional<std::size_t> PhotoGrid::monthAt(float railY) const {
  if (m_months.empty()) {
    return std::nullopt;
  }
  const auto it = std::ranges::min_element(m_months, {}, [railY](const Month& month) { return std::abs(month.y - railY); });
  return static_cast<std::size_t>(it - m_months.begin());
}

void PhotoGrid::goToMonth(std::size_t month) {
  const std::size_t section = m_months[month].section;
  if (section < m_rows.sections.size()) {
    kLog.debug("photos month {}-{:02}", m_months[month].year, m_months[month].month); // tests/e2e/photos_library.sh
    m_scroll->setScrollOffset(std::max(0.0F, m_rows.sections[section] - Tokens::spaceP8 * m_scale));
    redraw();
  }
}

void PhotoGrid::layoutBar(Renderer& renderer) {
  const std::size_t count = m_state->selected.size();
  m_bar->setVisible(count > 0);
  m_barShadow->setVisible(count > 0);
  if (count == 0) {
    return;
  }
  m_count->setText(i18n::trp("photo-grid.count", static_cast<long>(count)));
  const bool narrow = width() < 480.0F * m_scale;
  for (std::size_t i = 0; i < 4; ++i) { // symbols alone where the words don't fit
    static constexpr std::array kWords{"photo-grid.send", "photo-grid.star", "photo-grid.paste", "photo-grid.delete"};
    m_barButtons[i]->setText(narrow ? std::string() : i18n::tr(kWords[i]));
  }
  const std::string from = m_host.pasteFrom ? m_host.pasteFrom() : std::string();
  m_barButtons[2]->setVisible(!from.empty());
  if (m_thumbs != nullptr && from != m_pastePath) {
    const std::string old = std::exchange(m_pastePath, from);
    if (!from.empty()) {
      (void)m_thumbs->acquire(from, kPastePx);
    }
    if (!old.empty()) {
      m_thumbs->release(old, kPastePx);
    }
  }
  if (const TextureHandle picture = m_thumbs != nullptr && !from.empty() ? m_thumbs->peek(from, kPastePx) : TextureHandle{}; picture.id != 0) {
    m_pastePicture->setExternalTexture(renderer, picture);
    m_pastePicture->setSize(Tokens::spaceP32 * m_scale, Tokens::spaceP24 * m_scale);
  }
  const LayoutSize size = m_bar->measure(renderer, LayoutConstraints::available(width(), Tokens::spaceP48 * m_scale));
  m_bar->arrange(renderer, LayoutRect{.x = std::round((width() - size.width) / 2.0F), .y = height() - Tokens::spaceP20 * m_scale - size.height,
                                      .width = size.width, .height = size.height});
  m_barShadow->setPosition(m_bar->x(), m_bar->y());
  m_barShadow->setSize(size.width, size.height);
}

void PhotoGrid::setHovered(std::optional<std::size_t> index) {
  if (index != m_hovered) {
    m_hovered = index;
    redraw();
  }
}

void PhotoGrid::toggle(std::size_t index) {
  const std::string& path = m_data->items[index].path;
  if (!m_state->selected.erase(path)) {
    m_state->selected.insert(path);
  }
  m_state->anchor = path;
  m_state->cursor = path;
  changed();
}

void PhotoGrid::selectRange(std::size_t from, std::size_t to) {
  for (std::size_t i = std::min(from, to); i <= std::max(from, to); ++i) {
    m_state->selected.insert(m_data->items[i].path);
  }
  changed();
}

void PhotoGrid::press(const InputArea::PointerData& data) {
  if (m_host.focus) {
    m_host.focus(m_input);
  }
  if (std::exchange(m_state->ring, false)) {
    changed();
  }
  const auto index = indexAt(data.localX, data.localY);
  if (data.button == BTN_RIGHT) {
    if (index && m_host.menu) {
      const std::string& path = m_data->items[*index].path;
      if (!m_state->selected.contains(path)) { // the menu is about this photo
        m_state->selected.clear();
        m_state->cursor = path;
        m_state->ring = true;
        changed();
      }
      m_host.menu(*index, data.sceneX, data.sceneY);
    }
    return;
  }
  m_pressed = index;
  m_pressX = data.localX;
  m_pressY = data.localY;
  m_dragged = false;
  m_markPress = index && onMark(*index, data.localX, data.localY);
  m_beforeRun = m_state->selected;
}

void PhotoGrid::move(const InputArea::PointerData& data) {
  const auto index = indexAt(data.localX, data.localY);
  setHovered(index);
  if (!m_pressed) {
    return;
  }
  if (!m_dragged && std::hypot(data.localX - m_pressX, data.localY - m_pressY) < kDragStart * m_scale) {
    return;
  }
  if (m_markPress) {
    // From a round mark, a drag picks every photo on the way.
    m_dragged = true;
    if (index) {
      m_state->selected = m_beforeRun;
      m_state->anchor = m_data->items[*m_pressed].path;
      selectRange(*m_pressed, *index);
    }
    return;
  }
  if (!m_dragged) {
    m_dragged = true;
    const std::string& path = m_data->items[*m_pressed].path;
    m_pressed.reset();
    if (m_host.drag) {
      (void)m_host.drag(path);
    }
  }
}

void PhotoGrid::release(const InputArea::PointerData& data) {
  if (data.button != BTN_LEFT) {
    return;
  }
  const auto pressed = std::exchange(m_pressed, std::nullopt);
  const bool mark = std::exchange(m_markPress, false);
  if (!pressed) {
    if (const auto section = m_dragged ? std::nullopt : openSectionAt(data.localX, data.localY); section && m_host.openSection) {
      m_host.openSection(std::string(m_data->sections[*section].opens));
      return;
    }
    if (!m_dragged && !indexAt(data.localX, data.localY)) {
      clearSelection(); // a click beside the photos
    }
    return;
  }
  if (m_dragged || indexAt(data.localX, data.localY) != pressed) {
    return;
  }
  const std::uint32_t mods = m_host.modifiers ? m_host.modifiers() : 0;
  if ((mods & KeyMod::Shift) != 0) {
    const auto anchor = indexOf(m_state->anchor);
    m_state->cursor = m_data->items[*pressed].path;
    selectRange(anchor.value_or(*pressed), *pressed);
  } else if (mark || (mods & KeyMod::Ctrl) != 0 || !m_state->selected.empty()) {
    toggle(*pressed);
  } else if (m_host.open) {
    m_state->cursor = m_data->items[*pressed].path;
    m_host.open(*pressed);
  }
}

void PhotoGrid::reveal(std::size_t index) {
  const LayoutRect rect = itemRect(index);
  const float margin = (kHeaderHeight + Tokens::spaceP16) * m_scale;
  const float top = m_scroll->scrollTarget();
  const float room = height() - bottomRoom();
  if (rect.y - margin < top) {
    m_scroll->setScrollOffset(std::max(0.0F, rect.y - margin));
  } else if (rect.y + rect.height > top + room) {
    m_scroll->setScrollOffset(rect.y + rect.height - room);
  }
}

void PhotoGrid::moveCursor(std::size_t index, bool extend) {
  if (extend) {
    const auto anchor = indexOf(m_state->anchor.empty() ? m_state->cursor : m_state->anchor);
    m_state->anchor = m_data->items[anchor.value_or(index)].path;
    m_state->selected.clear();
    selectRange(anchor.value_or(index), index);
  }
  m_state->cursor = m_data->items[index].path;
  m_state->ring = true;
  reveal(index);
  changed();
}

bool PhotoGrid::onKey(const KeyboardEvent& event) {
  if (!event.pressed || m_data->items.empty() || m_rows.rows.empty()) {
    return false;
  }
  const std::uint32_t mods = event.modifiers & (KeyMod::Ctrl | KeyMod::Shift | KeyMod::Alt);
  if (mods == KeyMod::Ctrl && (event.sym == XKB_KEY_a || event.sym == XKB_KEY_A)) {
    selectAll();
    return true;
  }
  if ((mods & (KeyMod::Ctrl | KeyMod::Alt)) != 0) {
    return false;
  }
  const bool extend = (mods & KeyMod::Shift) != 0;
  const auto at = indexOf(m_state->cursor);
  // Without a cursor the first key goes to the first photo in view.
  const std::size_t row = std::min(photoRowAt(m_rows, m_scroll->scrollTarget() + kHeaderHeight * m_scale), m_rows.rows.size() - 1);
  const std::size_t here = at.value_or(m_rows.rows[row].first);
  const std::size_t last = m_data->items.size() - 1;
  // The photo nearest above or below, `rows` on.
  const auto vertical = [&](std::ptrdiff_t rows) {
    const auto now = static_cast<std::ptrdiff_t>(rowOf(here));
    const auto to = std::clamp<std::ptrdiff_t>(now + rows, 0, static_cast<std::ptrdiff_t>(m_rows.rows.size()) - 1);
    if (to == now) {
      return here;
    }
    const LayoutRect from = itemRect(here);
    const PhotoRow& target = m_rows.rows[static_cast<std::size_t>(to)];
    std::size_t best = target.first;
    float distance = INFINITY;
    for (std::size_t i = target.first; i < target.first + target.count; ++i) {
      const LayoutRect rect = itemRect(i);
      if (const float d = std::abs(rect.x + rect.width / 2.0F - from.x - from.width / 2.0F); d < distance) {
        distance = d;
        best = i;
      }
    }
    return best;
  };
  const bool back = event.sym == (Style::rtl() ? XKB_KEY_Right : XKB_KEY_Left);
  const auto page = std::max<std::ptrdiff_t>(1, static_cast<std::ptrdiff_t>(height() / (kRowHeight * m_scale)) - 1);
  switch (event.sym) {
  case XKB_KEY_Left:
  case XKB_KEY_Right:
    moveCursor(!at ? here : back ? here - (here > 0 ? 1 : 0) : std::min(here + 1, last), extend);
    return true;
  case XKB_KEY_Up: moveCursor(at ? vertical(-1) : here, extend); return true;
  case XKB_KEY_Down: moveCursor(at ? vertical(1) : here, extend); return true;
  case XKB_KEY_Page_Up: moveCursor(vertical(-page), extend); return true;
  case XKB_KEY_Page_Down: moveCursor(vertical(page), extend); return true;
  case XKB_KEY_Home: moveCursor(0, extend); return true;
  case XKB_KEY_End: moveCursor(last, extend); return true;
  case XKB_KEY_space:
    if (at) {
      toggle(*at);
    }
    return true;
  case XKB_KEY_Return:
  case XKB_KEY_KP_Enter:
    if (at && m_host.open) {
      m_host.open(*at);
    }
    return true;
  case XKB_KEY_Escape:
    if (m_state->selected.empty()) {
      return false;
    }
    clearSelection();
    return true;
  default: return false;
  }
}

void PhotoGrid::appendGeometry(std::string& out) const {
  for (const Tile* tile : m_tiles) {
    if (tile->visible() && tile->index < m_data->items.size()) {
      float x = 0.0F;
      float y = 0.0F;
      Node::mapToScene(tile, 0.0F, 0.0F, x, y);
      out += std::format("photo {} {} {} {} {}\n", tile->index, static_cast<int>(x), static_cast<int>(y), static_cast<int>(tile->width()),
                         static_cast<int>(tile->height()));
    }
  }
  if (m_rail->visible()) {
    for (const Month& month : m_months) {
      float x = 0.0F;
      float y = 0.0F;
      Node::mapToScene(m_rail, m_rail->width() / 2.0F, month.y, x, y);
      out += std::format("photos-month {}-{:02} {} {}\n", month.year, month.month, static_cast<int>(x), static_cast<int>(y));
    }
  }
  if (m_bar->visible()) {
    static constexpr std::array kNames{"share", "favourite", "paste", "trash", "done"};
    for (std::size_t i = 0; i < m_barButtons.size(); ++i) {
      if (!m_barButtons[i]->visible()) {
        continue;
      }
      float x = 0.0F;
      float y = 0.0F;
      Node::mapToScene(m_barButtons[i], m_barButtons[i]->width() / 2.0F, m_barButtons[i]->height() / 2.0F, x, y);
      out += std::format("photos-bar {} {} {}\n", kNames[i], static_cast<int>(x), static_cast<int>(y));
    }
  }
}
