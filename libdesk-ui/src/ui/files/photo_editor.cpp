#include "ui/files/photo_editor.h"

#include "core/input/input_codes.h"
#include "core/input/key_modifiers.h"
#include "core/input/key_symbols.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "render/scene/texture_shader_node.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/focus_ring.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/files/photo_shader.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <format>
#include <iterator>
#include <numbers>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <xkbcommon/xkbcommon.h>

using photo_edit::Grip;
using photo_edit::Recipe;

namespace {
  constexpr Logger kLog("photo-editor");
  // The Gallery's own capsules (file_gallery.cpp).
  constexpr float kCapsuleAlpha = 0.56F;
  constexpr float kOverPhotoAlpha = 0.84F; // zoomed, the photo itself runs under the capsules
  const float& kCapsuleH = Tokens::spaceP40;
  const float& kEdge = Tokens::spaceP16;

  constexpr float kOutside = 0.32F; // what the crop leaves out stays readable, so it can be brought back
  const Color kWhite{1.0F, 1.0F, 1.0F, 1.0F};
  const Color kLine{1.0F, 1.0F, 1.0F, 0.75F};
  const Color kGrid{1.0F, 1.0F, 1.0F, 0.55F};
  const Color kDark{0.0F, 0.0F, 0.0F, 0.4F}; // around the white marks, for a white photo
  const Color kChip{0.08F, 0.08F, 0.1F, 0.72F};

  constexpr float kMark = 24.0F;     // a corner's arm and a side's bar
  constexpr float kMarkLine = 4.0F;
  constexpr float kReach = 16.0F;    // how far from its line a side can be caught
  constexpr float kDot = 6.0F;
  constexpr float kLevelH = 32.0F;   // the straighten ruler
  constexpr float kLevelW = 320.0F;
  constexpr float kNarrow = 760.0F;  // below this the groups have a row of their own
  constexpr float kRoomy = 640.0F;   // a bar this wide keeps its strips 24 apart
  constexpr float kLevelLeast = 160.0F; // a shorter ruler is no use
  constexpr int kSmallPx = 720;      // the photo in the strips and tiles
  constexpr float kZoomLeast = 4.0F; // a small photo still zooms this far past its fit
  constexpr float kZoomMost = 4.0F;  // screen pixels per photo pixel
  constexpr auto kSameStep = std::chrono::milliseconds(1200); // key presses this close together undo as one

  // One control of the bottom bar: its least and its usual width. A strip also takes what is left.
  struct Cell {
    float least = 0.0F;
    float wide = 0.0F;
    bool strip = false;
    bool line = false;  // a line before it
    bool spare = false; // left out where the bar would need a second row
  };
  constexpr Cell kShape{.least = 44.0F, .wide = 64.0F};
  constexpr Cell kTurn{.least = 44.0F, .wide = 64.0F};
  constexpr Cell kPhotoTile{.least = 56.0F, .wide = 72.0F};
  constexpr Cell kStrip{.least = 88.0F, .strip = true};
  constexpr std::array kCropCells{kShape, kShape, kShape, kShape, kShape, kShape, kShape, kShape,
                                  Cell{.least = 44.0F, .wide = 64.0F, .line = true, .spare = true}, kTurn, kTurn};
  constexpr std::array kLightCells{kPhotoTile, kStrip, kStrip, kStrip, kStrip};
  constexpr std::array kColorCells{kPhotoTile, kStrip, kStrip, kStrip};
  constexpr Cell kLook{.least = 48.0F, .wide = 80.0F};
  constexpr std::array kLookCells{kLook, kLook, kLook, kLook, kLook, kLook, kLook, kLook, Cell{.least = 88.0F, .strip = true, .line = true}};
  static_assert(kLookCells.size() == photo_edit::kLooks.size() + 1);
  constexpr Cell kTool{.least = 44.0F, .wide = 56.0F};
  constexpr Cell kColour{.least = 32.0F, .wide = 40.0F};
  constexpr Cell kSpareColour{.least = 32.0F, .wide = 40.0F, .spare = true};
  constexpr std::array kDrawCells{kTool, kTool, kTool, kTool, kTool, Cell{.least = 32.0F, .wide = 40.0F, .line = true}, kColour, kColour, kSpareColour,
                                  kSpareColour, kColour, kSpareColour, Cell{.least = 88.0F, .strip = true, .line = true}};
  constexpr Cell kCover{.least = 72.0F, .wide = 96.0F};
  constexpr std::array kHideCells{kCover, kCover};
  // The words, the brush, then what can be done with a place.
  constexpr std::array kRemoveCells{Cell{.least = 240.0F, .wide = 336.0F, .spare = true}, Cell{.least = 152.0F, .strip = true, .line = true},
                                    Cell{.least = 56.0F, .wide = 72.0F, .line = true}, kPhotoTile};
  constexpr std::array<std::span<const Cell>, PhotoEditor::kGroups> kCells{kCropCells, kLightCells, kColorCells, kLookCells, kRemoveCells, kDrawCells, kHideCells};
  constexpr float kEraserLeast = PhotoEditor::kEraserLeast;
  constexpr float kEraserMost = PhotoEditor::kEraserMost;
  constexpr float kNoteW = 360.0F; // the words beside the two covers

  struct Ink {
    std::uint32_t rgb;
    const char* name;
  };
  constexpr std::array<Ink, 7> kInks{{{0xFFFFFF, "white"}, {0x17171B, "black"}, {0xE5372C, "red"}, {0xF39A17, "orange"}, {0x2F9E4F, "green"},
                                      {0x2F7DF0, "blue"}, {0x7A55E8, "purple"}}};

  // How the controls of a bar stand in rows, from its inner width in unscaled px.
  struct Bar {
    float gap = 0.0F;                // beside a strip
    bool spares = true;
    std::vector<std::size_t> starts; // the first control of each row
  };
  bool lined(std::span<const Cell> cells, std::size_t i, bool spares) {
    return cells[i].line || (!spares && i > 0 && cells[i - 1].line && cells[i - 1].spare);
  }
  float gapBefore(std::span<const Cell> cells, std::size_t i, const Bar& bar) {
    return lined(cells, i, bar.spares) ? Tokens::spaceP24 : cells[i].strip ? bar.gap : Tokens::spaceP8;
  }
  Bar rowsOf(std::span<const Cell> cells, float inner) {
    Bar bar{.gap = inner < kRoomy ? Tokens::spaceP16 : Tokens::spaceP24, .spares = true, .starts = {}};
    // Everything in one row, or that without the spares, or everything in more rows.
    for (const bool spares : {true, false, true}) {
      bar.spares = spares;
      bar.starts = {0};
      std::size_t kind = 0; // where the last kind of controls began: a row ends there rather than inside it
      float x = 0.0F;
      for (std::size_t i = 0; i < cells.size(); ++i) {
        if (cells[i].spare && !spares) {
          continue;
        }
        if (lined(cells, i, spares)) {
          kind = i;
        }
        const float before = x > 0.0F ? gapBefore(cells, i, bar) : 0.0F;
        if (x > 0.0F && x + before + cells[i].least > inner) {
          i = kind > bar.starts.back() ? kind : i;
          bar.starts.push_back(i);
          x = cells[i].least;
        } else {
          x += before + cells[i].least;
        }
      }
      if (bar.starts.size() == 1) {
        break;
      }
    }
    return bar;
  }
  float innerOf(float width, float s) { return (width / s) - (2.0F * (kEdge + Tokens::spaceP16)); }
  // The same for every group, so nothing moves when another one opens.
  float barHeight(float width, float s) {
    std::size_t rows = 1;
    for (const auto& cells : kCells) {
      rows = std::max(rows, rowsOf(cells, innerOf(width, s)).starts.size());
    }
    const auto n = static_cast<float>(rows);
    return ((n * photo_dial::height()) + ((n - 1.0F) * Tokens::spaceP12) + Tokens::spaceP12 + Tokens::spaceP16) * s;
  }

  ColorSpec role(ColorRole r, float alpha = 1.0F) { return colorSpecFromRole(r, alpha); }

  std::unique_ptr<Flex> capsule(float s, float radius) {
    auto c = std::make_unique<Flex>();
    c->setDirection(FlexDirection::Horizontal);
    c->setAlign(FlexAlign::Center);
    c->setFill(role(ColorRole::Popover, kCapsuleAlpha));
    c->setBorder(role(ColorRole::Stroke), std::max(1.0F, s / 2.0F));
    c->setRadius(radius);
    return c;
  }

  void place(Node* n, float x, float y, float w, float h) {
    n->setPosition(x, y);
    n->setSize(w, h);
  }
} // namespace

PhotoEditor::PhotoEditor(float scale, Host host, std::shared_ptr<Session> session)
    : m_scale(scale), m_host(std::move(host)), m_session(std::move(session)), m_zoom(*this, [this] { refresh(); }) {
  buildStage();
  buildTitle();
  buildTools();
  buildPicker();
  buildSave();
  buildControls();
  buildParts();
  m_zoom.setPlace(m_session->zoom);
  show(m_session->group);
  syncControls();
}

PhotoEditor::~PhotoEditor() {
  *m_alive = false;
  m_session->zoom = m_zoom.place();
  for (TextureHandle* t : ownTextures()) {
    if (m_renderer != nullptr && t->id != 0) {
      m_renderer->textureManager().unload(*t);
    }
  }
}

LayoutRect PhotoEditor::stage(float width, float height, float s) {
  const float top = (kEdge + kCapsuleH + Tokens::spaceP24 + (width < kNarrow * s ? kCapsuleH + Tokens::spaceP16 : 0.0F)) * s;
  const float bottom = barHeight(width, s) + ((kEdge + Tokens::spaceP12 + kLevelH + Tokens::spaceP16) * s);
  const float side = std::min(Tokens::spaceP48 * s, width / 16.0F);
  return {.x = side, .y = top, .width = std::max(1.0F, width - side - side), .height = std::max(1.0F, height - top - bottom)};
}

void PhotoEditor::buildStage() {
  auto photoClip = std::make_unique<Node>();
  photoClip->setClipChildren(true);
  photoClip->setHitTestVisible(false);
  m_photoClip = addChild(std::move(photoClip));
  auto outside = std::make_unique<TextureShaderNode>();
  outside->setOpacity(kOutside);
  m_outside = static_cast<TextureShaderNode*>(m_photoClip->addChild(std::move(outside)));
  auto cropClip = std::make_unique<Node>();
  cropClip->setClipChildren(true);
  cropClip->setHitTestVisible(false);
  m_cropClip = addChild(std::move(cropClip));
  auto inside = std::make_unique<TextureShaderNode>();
  m_inside = static_cast<TextureShaderNode*>(m_cropClip->addChild(std::move(inside)));
  m_sharpNode = static_cast<TextureShaderNode*>(m_cropClip->addChild(std::make_unique<TextureShaderNode>()));
  for (TextureShaderNode* picture : {m_outside, m_inside, m_sharpNode}) {
    photo_shader::setUpPhoto(*picture);
  }

  auto area = std::make_unique<InputArea>();
  area->setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_RIGHT, BTN_MIDDLE})); // no folder menu over an edit
  wireZoom(*area);
  area->setFocusable(true);
  area->setAccessible({.role = AccessibleRole::Panel, .name = i18n::tr("desk.photo.crop")});
  area->setOnPress([this](const InputArea::PointerData& d) {
    if (pan(d) || d.button != BTN_LEFT || !live()) {
      return;
    }
    if (m_session->picking != Picking::None) {
      d.pressed ? pressPart(d.localX, d.localY) : endBrush();
      return;
    }
    if (!d.pressed) {
      if (std::exchange(m_dragging, false)) {
        end();
      }
      return;
    }
    if (doubleClicked(d) || !handled()) {
      return;
    }
    bool on = false;
    m_grip = gripAt(d.localX, d.localY, on);
    if (!on) {
      return;
    }
    m_dragging = true;
    m_pressX = d.localX;
    m_pressY = d.localY;
    begin();
  });
  area->setOnLeave([this] {
    m_pointerIn = false;
    hoverPart(m_pointerX, m_pointerY);
  });
  area->setOnMotion([this](const InputArea::PointerData& d) {
    m_pointerX = d.localX;
    m_pointerY = d.localY;
    m_pointerIn = true;
    if (m_panning) {
      m_zoom.drag(d.localX - m_panX, d.localY - m_panY);
      m_panX = d.localX;
      m_panY = d.localY;
      return;
    }
    if (m_session->picking != Picking::None) {
      m_pressed ? brush(d.localX, d.localY) : hoverPart(d.localX, d.localY);
      return;
    }
    if (m_dragging) {
      Step next = m_from;
      const float least = Tokens::spaceP48 * m_scale / m_perPixel;
      next.recipe = photo_edit::dragged(m_from.recipe, m_session->size, m_grip, (d.localX - m_pressX) / m_perPixel,
                                        (d.localY - m_pressY) / m_perPixel, ratio(m_from), least);
      next.framed = next.recipe;
      change(next);
      return;
    }
    bool on = false;
    const Grip g = handled() ? gripAt(d.localX, d.localY, on) : Grip{};
    if (zoomed()) {
      m_area->setCursorShape(CursorShape::Grab);
      return;
    }
    CursorShape shape = CursorShape::Default;
    if (on && live()) {
      shape = g.x == 0 && g.y == 0 ? CursorShape::Move
              : g.y == 0           ? CursorShape::EwResize
              : g.x == 0           ? CursorShape::NsResize
              : g.x == g.y         ? CursorShape::NwseResize
                                   : CursorShape::NeswResize;
    }
    m_area->setCursorShape(shape);
  });
  area->setOnCancel([this] {
    if (std::exchange(m_panning, false)) {
      m_zoom.release();
    }
    m_stroke = nullptr;
    m_early.clear();
    m_pressed = false;
    m_markedDirty = true;
    if (std::exchange(m_dragging, false)) {
      end();
    }
  });
  const auto ring = [this] {
    m_cropRing->setVisible(FocusRing::wanted(m_area));
    refresh();
  };
  area->setOnFocusGain(ring);
  area->setOnFocusLoss(ring);
  area->setOnFocusVisibleChange(ring);
  m_area = static_cast<InputArea*>(addChild(std::move(area)));

  const auto line = [this](const Color& color) {
    auto box = ui::box({});
    box->setFill(color);
    box->setHitTestVisible(false);
    return static_cast<Box*>(addChild(std::move(box)));
  };
  m_frame = line(Color{0.0F, 0.0F, 0.0F, 0.0F});
  m_frame->setBorder(kLine, std::max(1.0F, std::round(m_scale)));
  for (Box*& g : m_grid) {
    g = line(kGrid);
  }
  for (std::size_t i = 0; i < m_marks.size(); ++i) {
    m_marks[i] = line(i < m_marks.size() / 2 ? kDark : kWhite);
  }
  m_cropRing = line(Color{0.0F, 0.0F, 0.0F, 0.0F});
  m_cropRing->setBorder(focusRingColorSpec(), Style::focusRingWidth);
  m_cropRing->setVisible(false);

  m_ink = static_cast<PhotoInk*>(addChild(std::make_unique<PhotoInk>(
      m_scale,
      PhotoInk::Host{.begin = [this] { begin(); },
                     .change = [this](std::vector<photo_edit::Mark> marks) {
                       Step next = m_session->now;
                       next.recipe.marks = photo_edit::cleanedMarks(std::move(marks));
                       change(std::move(next));
                     },
                     .end = [this] { end(); },
                     .picked = [this] { syncInk(); },
                     .focus = [this](InputArea* area) {
                       if (m_host.focus) {
                         m_host.focus(area);
                       }
                     }},
      m_session->brush)));
  wireZoom(m_ink->area());

  m_brushDark = line(Color{0.0F, 0.0F, 0.0F, 0.0F});
  m_brushDark->setBorder(kDark, 3.0F * m_scale);
  m_brushRing = line(Color{0.0F, 0.0F, 0.0F, 0.0F});
  m_brushRing->setBorder(kWhite, 1.5F * m_scale);

  auto chip = std::make_unique<Flex>();
  chip->setDirection(FlexDirection::Horizontal);
  chip->setAlign(FlexAlign::Center);
  chip->setPadding(0.0F, Tokens::spaceP12 * m_scale);
  chip->setMinHeight(Tokens::spaceP24 * m_scale);
  chip->setMaxHeight(Tokens::spaceP24 * m_scale);
  chip->setRadius(Tokens::spaceP12 * m_scale);
  chip->setFill(kChip);
  chip->setHitTestVisible(false);
  auto text = ui::label({.out = &m_chipText, .fontSize = Style::fontSizeCaption * m_scale, .fontWeight = FontWeight::SemiBold, .maxLines = 1});
  text->setColor(kWhite);
  chip->addChild(std::move(text));
  m_chip = static_cast<Flex*>(addChild(std::move(chip)));
  m_chip->setVisible(false);
}

namespace {
  std::unique_ptr<Button> tool(Button** out, const char* glyph, std::string text, const std::string& tip, float s, std::function<void()> onClick) {
    const float side = Tokens::spaceP32 * s;
    const bool named = !text.empty();
    return ui::button({.out = out,
                       .text = named ? std::optional(std::move(text)) : std::nullopt,
                       .glyph = std::string(glyph),
                       .fontSize = named ? std::optional(Style::fontSizeBody * s) : std::nullopt,
                       .glyphSize = Tokens::sizeSymbol * s,
                       .variant = ButtonVariant::Ghost,
                       .tooltip = tip,
                       .minWidth = side,
                       .minHeight = side,
                       .maxHeight = side,
                       .paddingV = 0.0F,
                       .paddingH = named ? Tokens::spaceP12 * s : 0.0F,
                       .gap = Tokens::spaceP8 * s,
                       .radius = side / 2.0F,
                       .onClick = std::move(onClick)});
  }
} // namespace

void PhotoEditor::buildTitle() {
  const float s = m_scale;
  auto title = capsule(s, kCapsuleH * s / 2.0F);
  title->setPadding(0.0F, Tokens::spaceP4 * s);
  title->setMinHeight(kCapsuleH * s);
  title->setMaxHeight(kCapsuleH * s);
  title->addChild(tool(&m_cancel, "x", {}, i18n::tr("desk.photo.cancel"), s, [this] { ask(Ask::Cancel); }));
  auto text = std::make_unique<Flex>();
  text->setDirection(FlexDirection::Vertical);
  text->setJustify(FlexJustify::Center);
  text->setPadding(0.0F, Tokens::spaceP12 * s, 0.0F, Tokens::spaceP8 * s);
  text->addChild(ui::label({.out = &m_name, .fontSize = Style::fontSizeBody * s, .fontWeight = FontWeight::SemiBold,
                            .color = role(ColorRole::Label1), .maxLines = 1, .ellipsize = TextEllipsize::Middle}));
  text->addChild(ui::label({.out = &m_note, .fontSize = Style::fontSizeCaption * s, .fontWeight = FontWeight::Medium,
                            .color = role(ColorRole::Label2), .maxLines = 1}));
  m_titleText = static_cast<Flex*>(title->addChild(std::move(text)));
  m_title = static_cast<Flex*>(addChild(std::move(title)));
}

void PhotoEditor::buildTools() {
  const float s = m_scale;
  auto tools = capsule(s, kCapsuleH * s / 2.0F);
  tools->setGap(Tokens::spaceP2 * s);
  tools->setPadding(0.0F, Tokens::spaceP4 * s);
  tools->setMinHeight(kCapsuleH * s);
  tools->setMaxHeight(kCapsuleH * s);
  tools->addChild(tool(&m_undo, "arrow-back-up", {}, i18n::tr("desk.photo.undo"), s, [this] { undo(); }));
  tools->addChild(tool(&m_redo, "arrow-forward-up", {}, i18n::tr("desk.photo.redo"), s, [this] { redo(); }));
  tools->addChild(tool(&m_beforeButton, "theme-mode", {}, i18n::tr("desk.photo.before"), s, {}));
  m_beforeButton->setOnPress([this](float, float, bool pressed) { before(pressed); });
  m_beforeButton->setOnLeave([this] { before(false); });
  m_tools = static_cast<Flex*>(addChild(std::move(tools)));
}

namespace {
  struct GroupLook {
    std::string_view id;
    const char* glyph;
    const char* name;
  };
  constexpr std::array<GroupLook, PhotoEditor::kGroups> kGroupLooks{{
      {"crop", "crop", "desk.photo.group.crop"}, {"light", "sun", "desk.photo.group.light"}, {"color", "droplet", "desk.photo.group.color"},
      {"looks", "color-filter", "desk.photo.group.looks"}, {"remove", "eraser", "desk.photo.group.remove"},
      {"draw", "pencil", "desk.photo.group.draw"}, {"hide", "eye-off", "desk.photo.group.hide"}}};
} // namespace

void PhotoEditor::buildPicker() {
  const float s = m_scale;
  auto bar = capsule(s, kCapsuleH * s / 2.0F);
  bar->setGap(Tokens::spaceP2 * s);
  bar->setPadding(0.0F, Tokens::spaceP4 * s);
  bar->setMinHeight(kCapsuleH * s);
  bar->setMaxHeight(kCapsuleH * s);
  bar->setAccessible({.role = AccessibleRole::TabList, .name = i18n::tr("desk.photo.groups")});
  for (std::size_t i = 0; i < kGroups; ++i) {
    const std::string name = i18n::tr(kGroupLooks[i].name);
    bar->addChild(tool(&m_groups[i], kGroupLooks[i].glyph, name, std::format("{} ({})", name, i + 1), s,
                       [this, i] { show(static_cast<Group>(i)); }));
    m_groups[i]->accessibleState().role = AccessibleRole::Tab;
  }
  m_picker = static_cast<Flex*>(addChild(std::move(bar)));
  for (Box*& dot : m_dots) {
    dot = static_cast<Box*>(addChild(ui::box({.fill = role(ColorRole::AccentText), .radius = kDot * s / 2.0F})));
    dot->setHitTestVisible(false);
  }
}

void PhotoEditor::buildSave() {
  const float s = m_scale;
  auto bar = std::make_unique<Flex>();
  bar->setDirection(FlexDirection::Horizontal);
  bar->setAlign(FlexAlign::Center);
  bar->setRadius(kCapsuleH * s / 2.0F);
  bar->setMinHeight(kCapsuleH * s);
  bar->setMaxHeight(kCapsuleH * s);
  bar->setFill(role(ColorRole::Accent));
  const ColorSpec ink = role(ColorRole::OnAccent);
  Button::ButtonPalette colors;
  colors.normal = {.bg = clearColorSpec(), .border = clearColorSpec(), .label = ink};
  colors.hover = {.bg = role(ColorRole::OnAccent, 0.14F), .border = clearColorSpec(), .label = ink};
  colors.pressed = {.bg = role(ColorRole::OnAccent, 0.22F), .border = clearColorSpec(), .label = ink};
  colors.disabled = colors.normal;
  const auto part = [&](Button** out, std::optional<std::string> text, std::optional<std::string> glyph, const std::string& tip, float padding, std::function<void()> onClick) {
    const auto size = text ? std::optional(Style::fontSizeBody * s) : std::nullopt;
    return ui::button({.out = out, .text = std::move(text), .glyph = std::move(glyph), .fontSize = size,
                       .glyphSize = Tokens::spaceP12 * s, .customPalette = colors, .tooltip = tip,
                       .minHeight = kCapsuleH * s, .maxHeight = kCapsuleH * s, .paddingV = 0.0F, .paddingH = padding,
                       .radius = kCapsuleH * s / 2.0F, .onClick = std::move(onClick)});
  };
  bar->addChild(part(&m_save, i18n::tr("desk.photo.save"), std::nullopt, i18n::tr("desk.photo.save-tip"), Tokens::spaceP16 * s, [this] { ask(Ask::Save); }));
  m_save->label()->setFontWeight(FontWeight::SemiBold);
  auto line = ui::box({.width = std::max(1.0F, std::round(s)), .height = Tokens::spaceP16 * s});
  line->setFill(role(ColorRole::OnAccent, 0.35F));
  m_saveLine = bar->addChild(std::move(line));
  bar->addChild(part(&m_saveMore, std::nullopt, std::string("chevron-down"), i18n::tr("desk.photo.save-more"), Tokens::spaceP12 * s, [this] { saveMenu(); }));
  m_saveBar = static_cast<Flex*>(addChild(std::move(bar)));
}

PhotoDial* PhotoEditor::addDial(PhotoDial::Look look, std::function<Step(Step, float)> with) {
  auto dial = std::make_unique<PhotoDial>(m_scale, std::move(look));
  dial->onBegin = [this] { begin(); };
  dial->onChange = [this, with](float v) { change(with(m_session->now, v)); };
  dial->onEnd = [this] { end(); };
  dial->onStep = [this, with](const void* on, float v) {
    // Many presses of one key are one thing to undo.
    const auto now = std::chrono::steady_clock::now();
    const bool same = m_keyedOn == on && now - m_keyedAt < kSameStep;
    m_keyedOn = on;
    m_keyedAt = now;
    if (same) {
      change(with(m_session->now, v));
      syncControls();
    } else {
      once([&](const Step& step) { return with(step, v); });
      m_keyedOn = on;
    }
  };
  return static_cast<PhotoDial*>(addChild(std::move(dial)));
}

PhotoTile* PhotoEditor::addTile(PhotoTile::Look look, std::function<void()> onPress) {
  return m_tiles.emplace_back(static_cast<PhotoTile*>(addChild(std::make_unique<PhotoTile>(m_scale, std::move(look), std::move(onPress)))));
}

void PhotoEditor::buildControls() {
  const float s = m_scale;
  m_level = static_cast<Flex*>(addChild(capsule(s, kLevelH * s / 2.0F)));
  m_straighten = addDial({.id = "straighten", .name = i18n::tr("desk.photo.straighten"), .reach = photo_edit::kMaxDegrees, .step = 0.1F,
                          .digits = 1, .shown = 1.0F, .unit = "°"},
                         [this](Step step, float v) {
                           step.recipe = framedAt(step, v);
                           return step;
                         });
  m_bar = static_cast<Flex*>(addChild(capsule(s, Style::scaledRadius(Tokens::radiusR20, s))));

  for (Box*& line : m_lines) {
    line = static_cast<Box*>(addChild(ui::box({.fill = role(ColorRole::Separator)})));
  }

  auto& crop = m_cells[static_cast<std::size_t>(Group::Crop)];
  const auto shape = [&](Shape which, bool upright) {
    const auto id = std::format("shape-{}{}", static_cast<int>(which), upright ? "-upright" : "");
    m_shapes.push_back({.tile = addTile({.id = id, .frameW = 1.0F, .dashed = which == Shape::Free, .choice = true},
                                        [this, which, upright] { pressShape(which, upright); }),
                        .shape = which, .upright = upright});
    crop.push_back(m_shapes.back().tile);
  };
  for (const Shape which : {Shape::Free, Shape::Original, Shape::Square, Shape::R4x3, Shape::R3x2, Shape::R16x9}) {
    shape(which, false);
  }
  shape(Shape::R5x4, true);
  shape(Shape::R16x9, true);
  crop.push_back(addTile({.id = "turn-left", .name = i18n::tr("desk.photo.turn-left"), .tip = i18n::tr("desk.photo.turn-left-tip"), .glyph = "rotate-clockwise", .flipped = true}, [this] { turn(3); }));
  crop.push_back(addTile({.id = "turn", .name = i18n::tr("desk.photo.turn"), .tip = i18n::tr("desk.photo.turn-tip"), .glyph = "rotate-clockwise"}, [this] { turn(1); }));
  crop.push_back(addTile({.id = "mirror", .name = i18n::tr("desk.photo.mirror"), .tip = i18n::tr("desk.photo.mirror-tip"), .glyph = "flip-vertical"}, [this] { mirror(); }));

  auto& light = m_cells[static_cast<std::size_t>(Group::Light)];
  auto& color = m_cells[static_cast<std::size_t>(Group::Color)];
  m_autoTile = addTile({.id = "auto", .name = i18n::tr("desk.photo.auto"), .tip = i18n::tr("desk.photo.auto-tip"), .choice = true}, [this] { automatic(); });
  light.push_back(m_autoTile);
  m_noColor = addTile({.id = "no-color", .name = i18n::tr("desk.photo.no-color"), .tip = i18n::tr("desk.photo.no-color-tip"), .choice = true}, [this] { noColor(); });
  color.push_back(m_noColor);
  for (const auto& value : photo_edit::kGradeValues) {
    PhotoDial* dial = m_dials.emplace_back(addDial({.id = value.name, .name = i18n::tr(std::format("desk.photo.{}", value.name)), .sweep = value.at},
                                                   [this, at = value.at](Step step, float v) {
                                                     gradeOf(step.recipe).*at = v;
                                                     return step;
                                                   }));
    const bool colors = value.at == &photo_edit::Grade::warmth || value.at == &photo_edit::Grade::tint || value.at == &photo_edit::Grade::color;
    if (value.at == &photo_edit::Grade::color) {
      color.insert(color.begin() + 1, dial); // how much colour comes first
    } else {
      (colors ? color : light).push_back(dial);
    }
  }

  auto& looks = m_cells[static_cast<std::size_t>(Group::Looks)];
  for (std::size_t i = 0; i < m_looks.size(); ++i) {
    const std::string name = photo_edit::kLooks[i].name;
    m_looks[i] = addTile({.id = "look-" + name, .name = i18n::tr("desk.photo.look." + name), .choice = true}, [this, i] { chooseLook(static_cast<int>(i)); });
    looks.push_back(m_looks[i]);
  }
  m_strength = m_dials.emplace_back(addDial({.id = "strength", .name = i18n::tr("desk.photo.strength"), .sweep = &photo_edit::Grade::strength, .least = 0.0F, .rest = 1.0F},
                                            [this](Step step, float v) {
                                              gradeOf(step.recipe).strength = v;
                                              return step;
                                            }));
  looks.push_back(m_strength);

  buildRemove();

  using Kind = PhotoInk::Kind;
  auto& draw = m_cells[static_cast<std::size_t>(Group::Draw)];
  auto& hide = m_cells[static_cast<std::size_t>(Group::Hide)];
  const auto pen = [&](std::vector<Node*>& in, Kind kind, std::string glyph) {
    const std::string name = photo_edit::kMarkNames[static_cast<std::size_t>(kind)];
    PhotoTile* tile = addTile({.id = "tool-" + name, .name = i18n::tr("desk.photo.tool." + name), .glyph = std::move(glyph), .choice = true}, [this, kind] {
      m_ink->setTool(kind);
      syncInk();
    });
    m_drawTools.push_back({.tile = tile, .kind = kind});
    in.push_back(tile);
  };
  pen(draw, Kind::Pen, "pencil");
  pen(draw, Kind::Marker, "highlight");
  pen(draw, Kind::Arrow, "arrow-up-right");
  pen(draw, Kind::Text, "letter-t");
  pen(draw, Kind::Box, "square");
  for (const Ink& ink : kInks) {
    const std::string name = i18n::tr(std::format("desk.photo.ink.{}", ink.name));
    m_inks.push_back(addTile({.id = std::format("ink-{}", ink.name), .name = m_inks.empty() ? i18n::tr("desk.photo.ink.title") : std::string(), .tip = name,
                              .choice = true, .ink = ink.rgb, .spoken = name},
                             [this, rgb = ink.rgb] {
                               m_ink->setInk(rgb);
                               syncInk();
                             }));
    draw.push_back(m_inks.back());
  }
  m_size = static_cast<PhotoDial*>(addChild(std::make_unique<PhotoDial>(s, PhotoDial::Look{.id = "size", .name = {}, .step = 1.0F, .shown = 1.0F, .wedge = true})));
  m_size->onBegin = [this] { begin(); };
  m_size->onChange = [this](float v) {
    m_ink->setThickness(v / 1000.0F);
    m_size->show(v);
    refresh();
  };
  m_size->onEnd = [this] { end(); };
  m_size->onStep = [this](const void*, float v) {
    begin();
    m_size->onChange(v);
    end();
  };
  draw.push_back(m_size);

  pen(hide, Kind::Blur, {}); // its tile shows the photo blurred
  pen(hide, Kind::Solid, "square-filled");
  addChild(ui::label({.out = &m_hideNote, .text = i18n::tr("desk.photo.hide-how"), .fontSize = Style::fontSizeBody * s, .fontWeight = FontWeight::SemiBold,
                      .color = role(ColorRole::Label1), .maxLines = 1}));
  addChild(ui::label({.out = &m_hideMore, .text = i18n::tr("desk.photo.hide-note"), .fontSize = Style::fontSizeCaption * s, .fontWeight = FontWeight::Medium,
                      .color = role(ColorRole::Label2), .maxLines = 2}));
}

// The Draw and Hide bars follow the chosen mark, or say how the next one will be.
void PhotoEditor::syncInk() {
  if (m_size == nullptr) {
    return;
  }
  for (const ToolTile& t : m_drawTools) {
    const auto& brush = m_session->brush;
    t.tile->setOn(t.kind == (t.kind == PhotoInk::Kind::Blur || t.kind == PhotoInk::Kind::Solid ? brush.hide : brush.draw));
  }
  for (std::size_t i = 0; i < m_inks.size(); ++i) {
    m_inks[i]->setOn(kInks[i].rgb == m_ink->inkNow());
  }
  const bool text = m_ink->kindNow() == PhotoInk::Kind::Text;
  m_size->setWedge(i18n::tr(text ? "desk.photo.text-size" : "desk.photo.thickness"), text ? 15.0F : 1.0F, text ? 150.0F : 20.0F, text ? 40.0F : 5.0F, text);
  m_size->show(std::round(m_ink->sizeNow() * 1000.0F));
  refresh();
}

void PhotoEditor::show(Group group) {
  m_session->group = group;
  for (std::size_t i = 0; i < kGroups; ++i) {
    const bool on = i == static_cast<std::size_t>(group);
    // The lens of the view switch above it.
    const Button::ButtonStateColors off{.bg = clearColorSpec(), .border = clearColorSpec(), .label = role(ColorRole::Label2)};
    const Button::ButtonStateColors lens{.bg = role(ColorRole::Lens), .border = role(ColorRole::LensEdge), .label = role(ColorRole::Label1)};
    Button::ButtonStateColors hover = off;
    hover.label = role(ColorRole::Label1);
    m_groups[i]->setCustomPalette({.borderWidth = on ? m_scale / 2.0F : 0.0F, .normal = on ? lens : off, .hover = on ? lens : hover,
                                   .pressed = on ? lens : hover, .disabled = on ? lens : off});
    m_groups[i]->label()->setFontWeight(on ? FontWeight::SemiBold : FontWeight::Medium);
    m_groups[i]->accessibleState().selected = on;
    for (Node* cell : m_cells[i]) {
      cell->setVisible(on);
    }
  }
  if (removing() && live()) {
    if (m_session->picking != Picking::Remove) {
      pick(Picking::Remove); // the brush is ready at once
    }
  } else if (!grading() || m_session->picking == Picking::Remove) {
    m_session->picking = Picking::None;
    m_thing = nullptr;
    m_area->setCursorShape(CursorShape::Default);
  }
  if (group == Group::Crop) {
    m_zoom.fit();
  }
  syncParts();
  m_hideNote->setVisible(group == Group::Hide);
  m_hideMore->setVisible(group == Group::Hide);
  m_ink->setMode(!m_session->ready ? PhotoInk::Mode::Off
                 : group == Group::Draw ? PhotoInk::Mode::Draw
                 : group == Group::Hide ? PhotoInk::Mode::Hide
                                        : PhotoInk::Mode::Off);
  syncInk();
  kLog.debug("photo edit group {}", kGroupLooks[static_cast<std::size_t>(group)].id); // tests/e2e/files_photo_edit.sh
  refresh();
}

bool PhotoEditor::changedIn(Group group, const Recipe& r) {
  switch (group) {
  case Group::Crop: {
    Recipe frame = r;
    frame.marks.clear();
    frame.grade = {};
    frame.parts.clear();
    frame.patches.clear();
    return !frame.untouched();
  }
  case Group::Light: return !r.grade.lightUntouched() || std::ranges::any_of(r.parts, [](const auto& part) { return !part.grade.lightUntouched(); });
  case Group::Color: return !r.grade.colorUntouched() || std::ranges::any_of(r.parts, [](const auto& part) { return !part.grade.colorUntouched(); });
  case Group::Looks: return r.grade.look != 0 || std::ranges::any_of(r.parts, [](const auto& part) { return part.grade.look != 0; });
  case Group::Remove: return !r.patches.empty();
  case Group::Draw: return std::ranges::any_of(r.marks, [](const auto& mark) { return !mark.hides(); });
  case Group::Hide: return std::ranges::any_of(r.marks, &photo_edit::Mark::hides);
  }
  return false;
}

bool PhotoEditor::live() const { return m_session->ready && !m_session->busy; }

float PhotoEditor::ratio(const Step& step) const {
  const auto turned = photo_edit::turnedSize(m_session->size, step.recipe.turns);
  float r = 0.0F;
  switch (step.shape) {
  case Shape::Free: return 0.0F;
  case Shape::Original: return static_cast<float>(turned.width) / static_cast<float>(std::max(1, turned.height));
  case Shape::Square: return 1.0F;
  case Shape::R4x3: r = 4.0F / 3.0F; break;
  case Shape::R3x2: r = 3.0F / 2.0F; break;
  case Shape::R16x9: r = 16.0F / 9.0F; break;
  case Shape::R5x4: r = 5.0F / 4.0F; break;
  }
  return step.upright ? 1.0F / r : r;
}

// The recipe at another tilt: the crop as people last set it, as large as the tilt allows.
Recipe PhotoEditor::framedAt(const Step& step, float degrees) const {
  Recipe r = step.recipe;
  r.degrees = degrees;
  r.cx = step.framed.cx;
  r.cy = step.framed.cy;
  r.cw = step.framed.cw;
  r.ch = step.framed.ch;
  return photo_edit::fitted(r, m_session->size);
}

void PhotoEditor::begin() {
  if (!m_changing) {
    m_from = m_session->now;
    m_changing = true;
    m_keyedOn = nullptr;
    refresh();
  }
}

void PhotoEditor::end() {
  if (!std::exchange(m_changing, false)) {
    return;
  }
  if (m_session->now != m_from) {
    m_session->undo.push_back(m_from);
    m_session->redo.clear();
    const Recipe& r = m_session->now.recipe;
    const auto& g = r.grade;
    kLog.debug("photo edit turns {} mirror {} degrees {:.1f} crop {:.3f} {:.3f} {:.3f} {:.3f} light {:.2f} {:.2f} {:.2f} {:.2f} color {:.2f} {:.2f} {:.2f} look {} {:.2f} marks {}{}{}",
               r.turns, r.mirror ? 1 : 0, r.degrees, r.cx, r.cy, r.cw, r.ch, g.brightness, g.contrast, g.highlights, g.shadows, g.color,
               g.warmth, g.tint, photo_edit::kLooks[static_cast<std::size_t>(g.look)].name, g.strength,
               r.marks.size(), (r.marks.empty() ? std::string() : std::format(" last {}", photo_edit::kMarkNames[static_cast<std::size_t>(r.marks.back().kind)])) +
                   (r.parts.empty() ? std::string() : std::format(" parts {} light {:.2f} color {:.2f} covers {:.3f}", r.parts.size(), r.parts.back().grade.brightness, r.parts.back().grade.color,
                                                                     photo_parts::share(*r.parts.back().mask))),
               r.patches.empty() ? std::string() : std::format(" removed {}", r.patches.size())); // tests/e2e/files_photo_edit.sh
  }
  syncControls();
  for (const auto& [patch, instead] : std::exchange(m_filled, {})) {
    setFilled(patch, instead);
  }
}

void PhotoEditor::change(Step next) {
  if (!live() || next == m_session->now) {
    return;
  }
  m_session->now = std::move(next);
  if (m_session->part >= static_cast<int>(m_session->now.recipe.parts.size())) {
    m_session->part = -1;
    m_session->picking = m_session->picking == Picking::New || m_session->picking == Picking::Remove ? m_session->picking : Picking::None;
  }
  patchesChanged();
  showValues();
  refresh();
}

void PhotoEditor::once(const std::function<Step(Step)>& edit) {
  if (!live() || m_changing) {
    return;
  }
  begin();
  change(edit(m_session->now));
  end();
}

void PhotoEditor::undo() {
  m_ink->finishText();
  if (live() && !m_going.empty()) {
    m_going.pop_back(); // it had not gone yet
    syncControls();
    return;
  }
  if (!live() || m_changing || m_session->undo.empty()) {
    return;
  }
  m_session->redo.push_back(m_session->now);
  const Step to = m_session->undo.back();
  m_session->undo.pop_back();
  m_keyedOn = nullptr;
  change(to);
  syncControls();
}

void PhotoEditor::redo() {
  m_ink->finishText();
  if (!live() || m_changing || m_session->redo.empty()) {
    return;
  }
  m_session->undo.push_back(m_session->now);
  const Step to = m_session->redo.back();
  m_session->redo.pop_back();
  m_keyedOn = nullptr;
  change(to);
  syncControls();
}

void PhotoEditor::turn(int quarters) {
  once([quarters](Step step) {
    for (int i = 0; i < quarters; ++i) {
      step.recipe = photo_edit::turnedClockwise(step.recipe);
      step.framed = photo_edit::turnedClockwise(step.framed);
      step.upright = !step.upright;
    }
    return step;
  });
}

void PhotoEditor::mirror() {
  once([](Step step) {
    step.recipe = photo_edit::mirrored(step.recipe);
    step.framed = photo_edit::mirrored(step.framed);
    return step;
  });
}

// The present light with Auto's brightness and contrast.
photo_edit::Grade PhotoEditor::autoGrade() {
  const photo_edit::Part* part = partNow();
  const std::pair on{part != nullptr ? part->mask : MaskPtr{}, part != nullptr ? m_session->now.recipe.grade : photo_edit::Grade{}};
  if (!m_autoLight || m_autoFor != on) {
    m_autoFor = on;
    const auto& preview = picture();
    if (part == nullptr || m_session->edges == nullptr) {
      const auto& past = beyond();
      m_autoLight = photo_edit::automatic({}, preview.rgba.data(), {.width = preview.width, .height = preview.height},
                                          {.rgba = past.rgba.empty() ? nullptr : past.rgba.data(), .top = m_session->top}).grade;
    } else {
      // Only the part counts, as the whole photo's light leaves it.
      const auto& small = m_session->edges->picture.rgba;
      std::vector<std::uint8_t> pixels;
      for (std::size_t i = 0; i < part->mask->cover.size() && (i * 4) + 3 < small.size(); ++i) {
        if (part->mask->cover[i] > 127) {
          pixels.insert(pixels.end(), small.begin() + static_cast<std::ptrdiff_t>(i * 4), small.begin() + static_cast<std::ptrdiff_t>((i * 4) + 4));
        }
      }
      photo_edit::applyLight(pixels.data(), pixels.data(), pixels.size() / 4, photo_edit::light(on.second));
      m_autoLight = pixels.empty() ? photo_edit::Grade{} : photo_edit::automatic({}, pixels.data(), {.width = static_cast<int>(pixels.size() / 4), .height = 1}).grade;
    }
  }
  photo_edit::Grade g = gradeNow();
  g.brightness = m_autoLight->brightness;
  g.contrast = m_autoLight->contrast;
  if (m_autoLight->highlights != 0.0F) {
    g.highlights = m_autoLight->highlights;
  }
  return g;
}

// Pressed again, Auto and No Color go back to the light and the colour as taken.
void PhotoEditor::automatic() {
  once([this](Step step) {
    auto& now = gradeOf(step.recipe);
    if (const auto wanted = autoGrade(); now != wanted) {
      now = wanted;
    } else {
      now.brightness = now.contrast = 0.0F;
    }
    return step;
  });
}

void PhotoEditor::noColor() {
  once([this](Step step) {
    float& color = gradeOf(step.recipe).color;
    color = color == -1.0F ? 0.0F : -1.0F;
    return step;
  });
}

void PhotoEditor::chooseLook(int look) {
  once([this, look](Step step) {
    gradeOf(step.recipe).look = look;
    gradeOf(step.recipe).strength = 1.0F;
    return step;
  });
}

void PhotoEditor::reset() {
  once([](const Step&) { return Step{}; });
}

void PhotoEditor::setShape(Shape shape, bool upright) {
  once([this, shape, upright](Step step) {
    step.shape = shape;
    step.upright = upright;
    if (const float r = ratio(step); r > 0.0F) {
      step.recipe = photo_edit::shaped(step.recipe, m_session->size, r);
      step.framed = step.recipe;
    }
    return step;
  });
}

namespace {
  constexpr std::array<const char*, 3> kShapeKeys{"desk.photo.shape.free", "desk.photo.shape.original", "desk.photo.shape.square"};
  std::string shapeName(PhotoEditor::Shape shape, bool upright) {
    switch (shape) {
    case PhotoEditor::Shape::R4x3: return upright ? "3:4" : "4:3";
    case PhotoEditor::Shape::R3x2: return upright ? "2:3" : "3:2";
    case PhotoEditor::Shape::R16x9: return upright ? "9:16" : "16:9";
    case PhotoEditor::Shape::R5x4: return upright ? "4:5" : "5:4";
    default: return i18n::tr(kShapeKeys[static_cast<std::size_t>(shape)]);
    }
  }
  // Shapes that a second press stands up or lays down; 16:9 has a tile for each.
  bool turnsOver(PhotoEditor::Shape shape) { return shape == PhotoEditor::Shape::R4x3 || shape == PhotoEditor::Shape::R3x2 || shape == PhotoEditor::Shape::R5x4; }
} // namespace

void PhotoEditor::pressShape(Shape shape, bool upright) {
  const Step& now = m_session->now;
  if (turnsOver(shape)) {
    const auto turned = photo_edit::turnedSize(m_session->size, now.recipe.turns);
    upright = now.shape == shape ? !now.upright : shape == Shape::R5x4 || turned.height > turned.width;
  }
  setShape(shape, upright);
}

void PhotoEditor::saveMenu() {
  if (!m_host.menu || !live()) {
    return;
  }
  std::vector<ContextMenuControlEntry> entries{
      {.id = 1, .label = i18n::tr("desk.photo.save"), .shortcut = "Ctrl+S", .enabled = m_session->changed(), .subtitle = i18n::tr("desk.photo.save-note")},
      {.id = 2, .label = i18n::tr("desk.photo.save-copy"), .shortcut = "Ctrl+Shift+S", .subtitle = i18n::tr("desk.photo.save-copy-note")},
      {.separator = true},
      {.id = 3, .label = i18n::tr("desk.photo.to-original"), .shortcut = "Ctrl+Backspace", .enabled = !m_session->now.recipe.untouched()},
  };
  float x = 0.0F;
  float y = 0.0F;
  Node::mapToScene(m_saveBar, 0.0F, m_saveBar->height() + (Tokens::spaceP8 * m_scale), x, y);
  m_host.menu(std::move(entries), x, y, [this, alive = std::weak_ptr<bool>(m_alive)](std::int32_t id) {
    if (alive.expired()) {
      return;
    }
    if (id == 1 || id == 2) {
      ask(id == 1 ? Ask::Save : Ask::SaveCopy);
    } else if (id == 3) {
      reset();
    }
  });
}

void PhotoEditor::before(bool held) {
  if (m_before != (held && live())) {
    m_before = held && live();
    refresh();
  }
}

void PhotoEditor::nudgeCrop(float dx, float dy, bool size) {
  const auto now = std::chrono::steady_clock::now();
  const bool same = m_keyedOn == m_area && now - m_keyedAt < kSameStep;
  const auto moved = [&](Step step) {
    const auto turned = photo_edit::turnedSize(m_session->size, step.recipe.turns);
    const float one = static_cast<float>(std::max(turned.width, turned.height)) / 100.0F;
    const Grip grip = size ? Grip{.x = dx != 0.0F ? 1 : 0, .y = dy != 0.0F ? 1 : 0} : Grip{};
    step.recipe = photo_edit::dragged(step.recipe, m_session->size, grip, dx * one, dy * one, ratio(step), Tokens::spaceP48 * m_scale / m_perPixel);
    step.framed = step.recipe;
    return step;
  };
  if (same) {
    change(moved(m_session->now));
    syncControls();
  } else {
    once(moved);
  }
  m_keyedOn = m_area;
  m_keyedAt = now;
}

bool PhotoEditor::onKey(const KeyboardEvent& event) {
  if (KeySymbol::isTab(event.sym) || KeySymbol::isModifier(event.sym)) {
    return false;
  }
  const std::uint32_t mods = event.modifiers & (KeyMod::Ctrl | KeyMod::Shift | KeyMod::Alt);
  if (marking() && live() && m_ink->onKey(event)) {
    return true;
  }
  // Space or Enter on a button that the keyboard reached belongs to that button. It is pressed from here: past this
  // point the keys are the folder's, where Enter opens the photo.
  if (KeySymbol::isEnterOrSpace(event.sym)) {
    if (event.pressed && !event.repeat && m_partsBar->visible() && m_partsBar->activateFocused()) {
      return true;
    }
    for (PhotoTile* tile : m_tiles) {
      if (tile->focused()) {
        if (event.pressed && !event.repeat) {
          tile->activate();
        }
        return true;
      }
    }
    std::vector<Button*> buttons{m_cancel, m_undo, m_redo, m_beforeButton, m_save, m_saveMore};
    buttons.insert(buttons.end(), m_groups.begin(), m_groups.end());
    for (Button* b : buttons) {
      if (b->inputArea() == nullptr || !b->inputArea()->focused()) {
        continue;
      }
      if (b == m_beforeButton) {
        before(event.pressed);
      } else if (event.pressed && !event.repeat && b->enabled()) {
        (void)b->inputArea()->activate();
      }
      return true;
    }
  }
  if (!event.pressed || event.preedit) {
    return false;
  }
  const auto sym = xkb_keysym_to_lower(event.sym);
  if (mods == KeyMod::Ctrl || mods == (KeyMod::Ctrl | KeyMod::Shift)) {
    const bool shift = mods != KeyMod::Ctrl;
    if (sym == XKB_KEY_z) {
      shift ? redo() : undo();
    } else if (sym == XKB_KEY_y && !shift) {
      redo();
    } else if (KeySymbol::isBackspaceOrDelete(event.sym) && !shift && !event.repeat) {
      reset();
    } else if (sym == XKB_KEY_plus || sym == XKB_KEY_equal || sym == XKB_KEY_KP_Add) {
      zoomBy(1.0F);
    } else if (sym == XKB_KEY_minus || sym == XKB_KEY_underscore || sym == XKB_KEY_KP_Subtract) {
      zoomBy(-1.0F);
    } else if (sym == XKB_KEY_0 || sym == XKB_KEY_KP_0) {
      m_zoom.fit();
      refresh();
    } else if (sym == XKB_KEY_s && !event.repeat) {
      ask(shift ? Ask::SaveCopy : Ask::Save);
    } else if (!shift && (sym == XKB_KEY_q || sym == XKB_KEY_w)) {
      return false; // the window's own
    }
    return true;
  }
  if (mods != 0 && mods != KeyMod::Shift) {
    return false;
  }
  if (event.sym >= XKB_KEY_F1 && event.sym <= XKB_KEY_F35) {
    return event.sym != XKB_KEY_F11;
  }
  if (KeySymbol::isEscape(event.sym)) {
    if (event.repeat) {
      return true;
    }
    if (m_session->picking != Picking::None && !removing()) {
      pick(Picking::None);
    } else {
      ask(Ask::Cancel);
    }
    return true;
  }
  if (m_straighten->focused() && m_straighten->key(event.sym)) {
    return true;
  }
  for (PhotoDial* dial : m_dials) {
    if (dial->focused() && dial->key(event.sym)) {
      return true;
    }
  }
  for (PhotoDial* dial : {m_size, m_eraser}) {
    if (dial->focused() && dial->key(event.sym)) {
      return true;
    }
  }
  const float dx = KeySymbol::isLeft(event.sym) ? -1.0F : KeySymbol::isRight(event.sym) ? 1.0F : 0.0F;
  const float dy = KeySymbol::isUp(event.sym) ? -1.0F : KeySymbol::isDown(event.sym) ? 1.0F : 0.0F;
  if ((dx != 0.0F || dy != 0.0F) && marking()) {
    // Nothing chosen to move, and the crop is out of reach here.
  } else if ((event.sym == XKB_KEY_bracketleft || event.sym == XKB_KEY_bracketright) && removing() && live()) {
    m_eraser->onStep(nullptr, std::clamp(m_session->eraser + (event.sym == XKB_KEY_bracketleft ? -4.0F : 4.0F), kEraserLeast, kEraserMost));
  } else if (KeySymbol::isBackspaceOrDelete(event.sym) && !event.repeat && removing()) {
    bringBack();
  } else if ((dx != 0.0F || dy != 0.0F) && zoomed()) {
    const float step = Tokens::spaceP64 * m_scale;
    m_zoom.grab();
    m_zoom.drag(-dx * step, -dy * step);
    m_zoom.release();
  } else if ((dx != 0.0F || dy != 0.0F) && live() && handled()) {
    nudgeCrop(dx, dy, mods == KeyMod::Shift);
  } else if (KeySymbol::isEnter(event.sym) && !event.repeat) {
    ask(Ask::Save);
  } else if (sym >= XKB_KEY_1 && sym < XKB_KEY_1 + kGroups && !event.repeat) {
    show(static_cast<Group>(sym - XKB_KEY_1));
  } else if (sym == XKB_KEY_r) {
    turn(mods == KeyMod::Shift ? 3 : 1);
  } else if (sym == XKB_KEY_m) {
    mirror();
  } else if (sym == XKB_KEY_a && !event.repeat) {
    automatic();
  } else if (sym == XKB_KEY_p && !event.repeat) {
    pick(Picking::New);
  } else if (KeySymbol::isBackspaceOrDelete(event.sym) && !event.repeat && grading() && partNow() != nullptr) {
    removePart();
  }
  return true;
}

void PhotoEditor::ask(Ask what) {
  m_ink->finishText(); // a text being typed belongs to what is saved
  if (what != Ask::Cancel && (!m_going.empty() || m_session->developing)) {
    m_askLater = what; // and so does what is just going
    syncControls();
    return;
  }
  m_host.ask(what);
}

void PhotoEditor::sync() {
  m_painted = false;
  m_turnedFor.reset();
  m_autoLight.reset();
  if (!live()) {
    m_dragging = false;
    m_changing = false;
    m_before = false;
    m_going.clear();
    m_filled.clear();
    m_askLater.reset();
  }
  patchesChanged();
  show(m_session->group); // the pointer draws only on a photo that is here
  syncControls();
  if (m_askLater && !m_session->developing && m_going.empty()) {
    ask(*std::exchange(m_askLater, std::nullopt));
  }
}

void PhotoEditor::syncControls() {
  const Session& at = *m_session;
  const bool on = live();
  const Recipe& r = at.now.recipe;
  showValues();
  m_straighten->setEnabled(on);
  for (PhotoDial* dial : m_dials) {
    dial->setEnabled(on && (dial != m_strength || gradeNow().look != 0));
  }
  for (PhotoTile* tile : m_tiles) {
    tile->setEnabled(on);
  }
  m_size->setEnabled(on);
  syncRemove();
  m_beforeButton->setEnabled(on);
  m_undo->setEnabled(on && (!at.undo.empty() || !m_going.empty()));
  m_redo->setEnabled(on && !at.redo.empty());
  // Each shape as it stands on this photo, no larger than its tile.
  const auto photo = photo_edit::turnedSize(at.size, r.turns);
  for (const ShapeTile& t : m_shapes) {
    Step step = at.now;
    const bool chosen = step.shape == t.shape && (turnsOver(t.shape) || t.shape < Shape::R4x3 || step.upright == t.upright);
    step.upright = !turnsOver(t.shape) ? t.upright : chosen ? step.upright : t.shape == Shape::R5x4 || photo.height > photo.width;
    step.shape = t.shape == Shape::Free ? Shape::Original : t.shape;
    const float form = std::max(0.01F, ratio(step));
    const float high = std::min(20.0F, 28.0F / form);
    t.tile->setFrame(std::max(6.0F, high * form), std::max(6.0F, high));
    t.tile->setName(shapeName(t.shape, step.upright));
    t.tile->setOn(chosen);
  }
  m_cancel->setEnabled(!at.busy);
  m_area->setEnabled(true); // it also keeps presses from what lies below
  m_name->setText(at.path.filename().string());
  m_note->setText(i18n::tr(at.developing             ? "desk.photo.note-raw-reading"
                           : at.raw                  ? "desk.photo.note-raw"
                           : at.goes == Goes::Here   ? "desk.photo.note-kept"
                           : at.goes == Goes::Beside ? "desk.photo.note-new"
                                                     : "desk.photo.note-pictures"));
  const bool saves = on && !m_askLater && (at.raw || at.changed());
  const bool saving = at.busy || m_askLater;
  const bool only = at.goes != Goes::Here; // there is nothing to choose from
  m_save->setText(i18n::tr(saving ? "desk.photo.saving" : at.raw ? "desk.photo.save-photo" : only ? "desk.photo.save-copy" : "desk.photo.save"));
  m_save->setEnabled(saves);
  m_saveMore->setEnabled(on);
  m_saveMore->setVisible(!only);
  m_saveLine->setVisible(!only);
  m_saveBar->setOpacity(saves || saving ? 1.0F : Style::enabledOpacity(false));
  syncParts();
}

// What follows every step of a drag.
void PhotoEditor::showValues() {
  const Recipe& r = m_session->now.recipe;
  m_straighten->show(r.degrees);
  m_ink->setMarks(r.marks);
  m_ink->setRecipe(r);
  m_size->show(std::round(m_ink->sizeNow() * 1000.0F)); // a text's corner changes it too
  const photo_edit::Grade grade = gradeNow();
  for (PhotoDial* dial : m_dials) {
    dial->show(grade.*dial->look().sweep);
    dial->setGrade(grade); // a strip shows the photo with the rest of its light
  }
  for (std::size_t i = 0; i < m_looks.size(); ++i) {
    auto with = grade;
    with.look = static_cast<int>(i);
    with.strength = 1.0F;
    m_looks[i]->setGrade(with);
    m_looks[i]->setOn(grade.look == with.look);
  }
  auto grey = grade;
  grey.color = -1.0F;
  m_noColor->setGrade(grey);
  m_noColor->setOn(grade.color == -1.0F);
  if (m_session->ready) {
    const auto wanted = autoGrade();
    m_autoTile->setGrade(wanted);
    m_autoTile->setOn(grade == wanted && (wanted.brightness != 0.0F || wanted.contrast != 0.0F));
  }
  for (std::size_t i = 0; i < kGroups; ++i) {
    m_dots[i]->setVisible(changedIn(static_cast<Group>(i), r));
  }
}

void PhotoEditor::refresh() {
  markLayoutDirty();
  if (m_host.invalidate) {
    m_host.invalidate();
  }
}

Grip PhotoEditor::gripAt(float x, float y, bool& on) const {
  const LayoutRect& c = m_cropRect;
  const float out = kReach * m_scale;
  const auto side = [&](float at, float from, float length) {
    const float in = std::min(out, length / 4.0F); // a small crop keeps a middle to move it by
    if (at > from - out && at < from + in) {
      return -1;
    }
    return at > from + length - in && at < from + length + out ? 1 : 0;
  };
  on = c.width > 0.0F && x > c.x - out && x < c.x + c.width + out && y > c.y - out && y < c.y + c.height + out;
  if (!on) {
    return {};
  }
  const Grip grip{.x = side(x, c.x, c.width), .y = side(y, c.y, c.height)};
  const Recipe& r = m_session->now.recipe;
  if (grip.x == 0 && grip.y == 0 && r.cw >= 1.0F && r.ch >= 1.0F) {
    on = false; // the whole photo has nowhere to go
  }
  return grip;
}

void PhotoEditor::doInvalidateGpuResources(Renderer& renderer) {
  m_renderer = &renderer;
  for (TextureHandle* t : ownTextures()) {
    if (t->id != 0) {
      renderer.textureManager().unload(*t);
    }
    *t = {};
  }
  m_ink->dropTextures(renderer);
  m_painted = false;
  m_sharpPainted = false;
  m_coversFor.clear();
  m_thumbsFor.clear();
  m_markedDirty = true;
  for (TextureShaderNode* picture : {m_outside, m_inside, m_sharpNode}) {
    picture->setTexture({});
    photo_shader::setParts(*picture, {}, {}, {});
    photo_shader::setBeyond(*picture, {}, 1.0F);
    photo_shader::setMarked(*picture, {}, {}, {});
  }
}

// Brings the textures up to the photo's turns, and the shader up to its light. The tilt and the crop are only drawn.
void PhotoEditor::paint(Renderer& renderer) {
  const Session& at = *m_session;
  const Recipe& r = at.now.recipe;
  for (TextureShaderNode* picture : {m_outside, m_inside, m_sharpNode}) {
    photo_shader::setGrade(*picture, m_before ? photo_edit::Grade{} : r.grade);
  }
  const std::pair turned{r.turns, r.mirror};
  TextureManager& textures = renderer.textureManager();
  const bool alive = m_texture.id != 0 && m_texture.generation == textures.generation();
  // Held, "before" shows what was taken out, too.
  const std::vector<PatchPtr> with = m_before ? std::vector<PatchPtr>{} : r.patches;
  if (m_painted && alive && m_turnedFor == turned && m_turnedWith == with) {
    paintParts(renderer, false);
    return;
  }
  if (m_turnedFor != turned || m_turnedWith != with) {
    const Recipe only{.turns = r.turns, .mirror = r.mirror};
    const photo_edit::Picture& photo = with.empty() ? at.preview : picture();
    m_turned = photo_edit::render(photo.rgba.data(), {.width = photo.width, .height = photo.height}, only);
    const photo_edit::Picture& past = with.empty() ? at.beyond : beyond();
    m_turnedBeyond = past.rgba.empty() ? photo_edit::Picture{} : photo_edit::render(past.rgba.data(), {.width = past.width, .height = past.height}, only);
    m_turnedFor = turned;
    m_turnedWith = with;
    m_thumbsFor.clear();
    m_ink->setPhoto(&m_turned, ++m_turnedCount);
  }
  if (!alive) {
    for (TextureHandle* t : ownTextures()) {
      *t = {};
    }
    m_sharpPainted = false;
  }
  const auto small = photo_edit::preview(m_turned.rgba.data(), {.width = m_turned.width, .height = m_turned.height}, kSmallPx);
  const auto load = [&](TextureHandle& texture, const photo_edit::Picture& p) {
    return textures.replace(texture, p.rgba.data(), p.width, p.height, TextureDataFormat::Rgba, TextureFilter::Linear, true);
  };
  m_painted = load(m_texture, m_turned) && load(m_small, small);
  if (!m_turnedBeyond.rgba.empty()) {
    load(m_beyond, m_turnedBeyond);
    load(m_smallBeyond, photo_edit::preview(m_turnedBeyond.rgba.data(), {.width = m_turnedBeyond.width, .height = m_turnedBeyond.height}, kSmallPx));
  } else {
    for (TextureHandle* t : {&m_beyond, &m_smallBeyond}) {
      if (t->id != 0) {
        textures.unload(*t);
        *t = {};
      }
    }
  }
  photo_shader::setBeyond(*m_outside, m_beyond.id, at.top);
  photo_shader::setBeyond(*m_inside, m_beyond.id, at.top);
  m_outside->setTexture(m_texture.id);
  m_inside->setTexture(m_texture.id);
  m_size->setPicture(m_small);
  m_eraser->setPicture(m_small);
  const auto hazy = photo_marks::softened(m_turned);
  if (textures.replace(m_hazy, hazy.rgba.data(), hazy.width, hazy.height, TextureDataFormat::Rgba, TextureFilter::Linear, false)) {
    std::ranges::find(m_drawTools, PhotoInk::Kind::Blur, &ToolTile::kind)->tile->setPicture(m_hazy);
  }
  paintParts(renderer, true);
}

void PhotoEditor::layoutStage(Renderer& renderer) {
  const float s = m_scale;
  const float w = width();
  const float h = height();
  place(m_area, 0.0F, 0.0F, w, h);
  place(m_photoClip, 0.0F, 0.0F, w, h);
  const bool shown = m_session->ready && m_session->preview.width > 0;
  const bool handles = shown && !m_before && handled();
  m_ink->setShown(shown && !m_before);
  m_photoClip->setVisible(shown);
  m_cropClip->setVisible(shown);
  m_frame->setVisible(handles);
  for (Box* mark : m_marks) {
    mark->setVisible(handles);
  }
  const bool working = handles && m_changing && (m_dragging || m_session->now.recipe.degrees != m_from.recipe.degrees);
  for (Box* g : m_grid) {
    g->setVisible(working);
  }
  m_chip->setVisible(working && m_dragging);
  if (!shown) {
    m_cropRect = {};
    m_photoRect = {};
    m_sharpNode->setVisible(false);
    m_brushRing->setVisible(false);
    m_brushDark->setVisible(false);
    return;
  }
  paint(renderer);

  const Recipe& r = m_session->now.recipe;
  const auto turned = photo_edit::turnedSize(m_session->size, r.turns);
  const LayoutRect free = stage(w, h, s);
  const auto pw = static_cast<float>(turned.width);
  const auto ph = static_cast<float>(turned.height);
  const float fit = std::min(free.width / pw, free.height / ph);
  m_zoom.setLimits(fit, std::max(fit * kZoomLeast, kZoomMost / std::max(0.1F, renderer.renderScale())));
  m_zoom.layout(pw, ph, w, free.height, fit);
  const ZoomPan::Box box = m_zoom.box();
  m_perPixel = box.width / pw;
  const float width = box.width;
  const float height = box.height;
  m_photoRect = {.x = box.x, .y = free.y + box.y, .width = width, .height = height};
  const float cw = m_before ? width : r.cw * width;
  const float ch = m_before ? height : r.ch * height;
  const float middleX = m_photoRect.x + (width / 2.0F);
  const float middleY = m_photoRect.y + (height / 2.0F);
  m_cropRect = {.x = middleX + (m_before ? 0.0F : r.cx * width) - (cw / 2.0F), .y = middleY + (m_before ? 0.0F : r.cy * height) - (ch / 2.0F), .width = cw, .height = ch};
  const float tilt = m_before ? 0.0F : r.degrees * std::numbers::pi_v<float> / 180.0F;
  const bool whole = !m_before && r.cw >= 1.0F && r.ch >= 1.0F && r.degrees == 0.0F;

  place(m_outside, m_photoRect.x, m_photoRect.y, width, height);
  photo_shader::setShape(*m_outside, 0.0F);
  m_outside->setRotation(tilt);
  m_outside->setVisible(!whole && !m_before && !marking());
  place(m_cropClip, m_cropRect.x, m_cropRect.y, cw, ch);
  place(m_inside, m_photoRect.x - m_cropRect.x, m_photoRect.y - m_cropRect.y, width, height);
  photo_shader::setShape(*m_inside, 0.0F);
  m_inside->setRotation(tilt);
  sharpen(renderer);
  const bool brushes = m_session->picking != Picking::None && m_pointerIn && live() && onPhoto(m_pointerX, m_pointerY);
  m_brushRing->setVisible(brushes);
  m_brushDark->setVisible(brushes);
  if (brushes) {
    const float round = brushNow() * s;
    const float dark = round + (0.75F * s);
    place(m_brushRing, m_pointerX - round, m_pointerY - round, 2.0F * round, 2.0F * round);
    m_brushRing->setRadius(round);
    place(m_brushDark, m_pointerX - dark, m_pointerY - dark, 2.0F * dark, 2.0F * dark);
    m_brushDark->setRadius(dark);
  }

  m_ink->setPosition(0.0F, 0.0F);
  m_ink->setSize(w, h);
  m_ink->setPlace({.crop = m_cropRect, .middle = {.x = middleX, .y = middleY}, .longer = std::max(width, height), .degrees = m_before ? 0.0F : r.degrees});
  m_ink->layout(renderer);

  const LayoutRect& c = m_cropRect;
  const float hair = std::max(1.0F, std::round(s));
  place(m_frame, c.x - hair, c.y - hair, c.width + (2.0F * hair), c.height + (2.0F * hair));
  for (std::size_t i = 0; i < 2; ++i) {
    const float part = static_cast<float>(i + 1) / 3.0F;
    place(m_grid[i], std::round(c.x + (c.width * part)), c.y, hair, c.height);
    place(m_grid[i + 2], c.x, std::round(c.y + (c.height * part)), c.width, hair);
  }
  // Corner arms and side bars lie on the crop's line, a little outside it, so they hide none of the photo.
  const float line = kMarkLine * s;
  const float out = line - hair;
  const float arm = std::min({kMark * s, c.width / 3.0F, c.height / 3.0F});
  const float left = c.x - out;
  const float top = c.y - out;
  const float right = c.x + c.width + out;
  const float bottom = c.y + c.height + out;
  const std::array<LayoutRect, 12> marks{{
      {left, top, arm, line}, {left, top, line, arm},
      {right - arm, top, arm, line}, {right - line, top, line, arm},
      {left, bottom - line, arm, line}, {left, bottom - arm, line, arm},
      {right - arm, bottom - line, arm, line}, {right - line, bottom - arm, line, arm},
      {c.x + ((c.width - arm) / 2.0F), top, arm, line}, {c.x + ((c.width - arm) / 2.0F), bottom - line, arm, line},
      {left, c.y + ((c.height - arm) / 2.0F), line, arm}, {right - line, c.y + ((c.height - arm) / 2.0F), line, arm},
  }};
  for (std::size_t i = 0; i < marks.size(); ++i) {
    const LayoutRect& m = marks[i];
    place(m_marks[i], m.x - hair, m.y - hair, m.width + (2.0F * hair), m.height + (2.0F * hair));
    place(m_marks[i + marks.size()], m.x, m.y, m.width, m.height);
  }
  const float ring = Style::focusRingGap + Style::focusRingWidth + out;
  place(m_cropRing, c.x - ring, c.y - ring, c.width + (2.0F * ring), c.height + (2.0F * ring));
  if (m_chip->visible()) {
    const auto size = photo_edit::resultSize(m_session->size, r);
    m_chipText->setText(std::format("{} × {}", size.width, size.height));
    const LayoutSize chip = m_chip->measure(renderer, LayoutConstraints::available(w, Tokens::spaceP24 * s));
    // Inside at the bottom; below a crop too low for it.
    const float inside = c.y + c.height - ((Tokens::spaceP24 + Tokens::spaceP12) * s);
    const float y = c.height > 96.0F * s ? inside : c.y + c.height + (Tokens::spaceP12 * s);
    m_chip->arrange(renderer, {.x = std::round(c.x + ((c.width - chip.width) / 2.0F)), .y = std::round(y), .width = chip.width, .height = Tokens::spaceP24 * s});
  }
}

void PhotoEditor::layoutBars(Renderer& renderer) {
  const float s = m_scale;
  const float w = width();
  const float edge = kEdge * s;
  const float gap = Tokens::spaceP8 * s;
  const float barH = kCapsuleH * s;
  const auto widthOf = [&](Node* n) { return n->measure(renderer, LayoutConstraints::available(w, barH)).width; };

  // Bottom: the controls of the open group, the strips as wide as the bar allows, everything else in its middle.
  const float bottomH = barHeight(w, s);
  const float top = height() - edge - bottomH;
  m_bar->arrange(renderer, {.x = edge, .y = top, .width = w - edge - edge, .height = bottomH});
  const auto group = static_cast<std::size_t>(m_session->group);
  layoutCells(renderer, group, top);
  const float levelY = top - ((Tokens::spaceP12 + kLevelH) * s);
  const float zoomW = zoomed() ? widthOf(m_zoomBar) : 0.0F;
  const bool parted = grading() || removing();
  float from = edge;
  if (parted) {
    m_partsBar->setPosition(edge, levelY);
    from += m_partsBar->layoutRow(renderer, w - edge - edge);
  }
  // In the middle, or as far to the right of the parts as it must.
  const float to = w - edge - (zoomW > 0.0F ? zoomW + gap : 0.0F);
  const float levelW = std::min(kLevelW * s, to - from);
  const bool levels = !marking() && !removing() && (!parted || !m_partsBar->middle()) && levelW > kLevelLeast * s;
  const LayoutRect level{.x = std::round(std::clamp((w - levelW) / 2.0F, from, std::max(from, to - levelW))), .y = levelY, .width = std::max(1.0F, levelW), .height = kLevelH * s};
  m_level->setVisible(levels);
  m_straighten->setVisible(levels);
  if (levels) {
    m_level->arrange(renderer, level);
    m_straighten->arrange(renderer, level);
  }
  m_zoomBar->setVisible(zoomW > 0.0F);
  if (const float alpha = zoomed() ? kOverPhotoAlpha : kCapsuleAlpha; alpha != std::exchange(m_capsuleAlpha, alpha)) {
    for (Flex* c : {m_title, m_tools, m_picker, m_bar, m_zoomBar}) {
      c->setFill(role(ColorRole::Popover, alpha));
    }
    m_partsBar->setFill(alpha);
  }
  if (zoomW > 0.0F) {
    m_zoomText->setText(std::format("{}%", std::lround(m_zoom.target() * renderer.renderScale() * 100.0F)));
    m_zoomBar->arrange(renderer, {.x = w - edge - zoomW, .y = levelY, .width = zoomW, .height = kLevelH * s});
  }
  if (m_session->group == Group::Hide) {
    const float x = m_noteX * s;
    const float room = std::max(1.0F, w - edge - (Tokens::spaceP16 * s) - x);
    const LayoutSize how = m_hideNote->Node::measure(renderer, LayoutConstraints::available(room, bottomH));
    m_hideMore->setMaxWidth(room);
    const LayoutSize more = m_hideMore->Node::measure(renderer, LayoutConstraints::available(room, bottomH));
    const float y = top + std::round((bottomH - how.height - more.height - (Tokens::spaceP2 * s)) / 2.0F);
    m_hideNote->arrange(renderer, {.x = x, .y = y, .width = how.width, .height = how.height});
    m_hideMore->arrange(renderer, {.x = x, .y = y + how.height + (Tokens::spaceP2 * s), .width = more.width, .height = more.height});
  }

  // Top: the groups in the middle. Without the room the title keeps only its X, then the groups go below.
  const bool narrow = w < kNarrow * s;
  const float saveW = widthOf(m_saveBar);
  const float saveX = w - edge - saveW;
  const float toolsW = widthOf(m_tools);
  const float toolsX = saveX - gap - toolsW;
  for (std::size_t i = 0; i < kGroups; ++i) {
    m_groups[i]->label()->setVisible(true);
  }
  float pickerW = widthOf(m_picker);
  if (narrow && pickerW > w - edge - edge) {
    for (std::size_t i = 0; i < kGroups; ++i) {
      m_groups[i]->label()->setVisible(i == group);
    }
    pickerW = widthOf(m_picker);
  }
  const float pickerY = narrow ? edge + barH + (Tokens::spaceP16 * s) : edge;
  float pickerX = std::round((w - pickerW) / 2.0F);
  if (!narrow && pickerX + pickerW + gap > toolsX) {
    pickerX = toolsX - gap - pickerW;
  }
  const float titleRoom = (narrow ? toolsX : pickerX) - gap - edge;
  const float textRoom = titleRoom - barH - (Tokens::spaceP24 * s);
  m_titleText->setVisible(true);
  m_titleText->setVisible(textRoom >= std::max(Tokens::spaceP64 * s, m_note->Node::measure(renderer, LayoutConstraints::available(w, barH)).width));
  m_name->setMaxWidth(std::max(1.0F, textRoom));
  m_title->arrange(renderer, {.x = edge, .y = edge, .width = std::min(std::max(barH, titleRoom), widthOf(m_title)), .height = barH});
  m_picker->arrange(renderer, {.x = pickerX, .y = pickerY, .width = pickerW, .height = barH});
  m_tools->arrange(renderer, {.x = toolsX, .y = edge, .width = toolsW, .height = barH});
  m_saveBar->arrange(renderer, {.x = saveX, .y = edge, .width = saveW, .height = barH});
  for (std::size_t i = 0; i < kGroups; ++i) {
    // On the symbol's upper right.
    const float x = pickerX + m_groups[i]->x() + ((Tokens::spaceP12 + Tokens::sizeSymbol) * s) - (kDot * s / 2.0F);
    place(m_dots[i], x, pickerY + m_groups[i]->y() + (Tokens::spaceP4 * s), kDot * s, kDot * s);
  }
}

void PhotoEditor::layoutCells(Renderer& renderer, std::size_t group, float top) {
  const float s = m_scale;
  const auto cells = kCells[group];
  const float inner = innerOf(width(), s);
  const Bar bar = rowsOf(cells, inner);
  std::vector<std::size_t> used;
  for (std::size_t i = 0; i < cells.size(); ++i) {
    m_cells[group][i]->setVisible(!cells[i].spare || bar.spares);
    if (!cells[i].spare || bar.spares) {
      used.push_back(i);
    }
  }
  for (Box* line : m_lines) {
    line->setVisible(false);
  }
  std::size_t lines = 0;
  // Fewer rows than the bar is high for stand in its middle.
  const auto rows = static_cast<float>(bar.starts.size());
  const float spare = (barHeight(width(), s) / s) - Tokens::spaceP12 - Tokens::spaceP16 - (rows * photo_dial::height()) - ((rows - 1.0F) * Tokens::spaceP12);
  float y = (top / s) + Tokens::spaceP12 + (spare / 2.0F);
  for (std::size_t row = 0; row < bar.starts.size(); ++row, y += photo_dial::height() + Tokens::spaceP12) {
    const std::size_t end = row + 1 < bar.starts.size() ? bar.starts[row + 1] : cells.size();
    std::vector<std::size_t> in;
    std::ranges::copy_if(used, std::back_inserter(in), [&](std::size_t i) { return i >= bar.starts[row] && i < end; });
    float gaps = 0.0F;
    float least = 0.0F;
    float wide = 0.0F;
    float strips = 0.0F;
    for (const std::size_t i : in) {
      gaps += i == in.front() ? 0.0F : gapBefore(cells, i, bar);
      least += cells[i].least;
      wide += cells[i].strip ? cells[i].least : cells[i].wide;
      strips += cells[i].strip ? 1.0F : 0.0F;
    }
    // Tiles first grow to their usual width, then the strips share the rest.
    const float grow = wide > least ? std::clamp((inner - gaps - least) / (wide - least), 0.0F, 1.0F) : 0.0F;
    const float tiles = least + ((wide - least) * grow);
    const float each = strips > 0.0F ? (inner - gaps - tiles) / strips : 0.0F;
    const bool words = group == static_cast<std::size_t>(Group::Hide);
    const float beside = words ? std::min(kNoteW + Tokens::spaceP24, std::max(0.0F, inner - gaps - tiles)) : 0.0F;
    float x = kEdge + Tokens::spaceP16 + (strips > 0.0F ? 0.0F : (inner - gaps - tiles - beside) / 2.0F);
    for (const std::size_t i : in) {
      const Cell& cell = cells[i];
      if (i != in.front()) {
        const float before = gapBefore(cells, i, bar);
        if (lined(cells, i, bar.spares)) {
          Box* line = m_lines[std::min(lines++, m_lines.size() - 1)];
          line->setVisible(true);
          place(line, std::round((x + (before / 2.0F)) * s), (y + photo_dial::kHead + photo_dial::kGap) * s, std::max(1.0F, std::round(s)), photo_dial::kBody * s);
        }
        x += before;
      }
      const float cellW = cell.strip ? cell.least + each : cell.least + ((cell.wide - cell.least) * grow);
      m_cells[group][i]->arrange(renderer, {.x = std::round(x * s), .y = std::round(y * s), .width = std::round(cellW * s), .height = photo_dial::height() * s});
      x += cellW;
    }
    m_noteX = words ? x + Tokens::spaceP24 : m_noteX;
  }
}

float PhotoEditor::barTop() const { return m_bar != nullptr ? height() - m_bar->y() + ((Tokens::spaceP12 + kLevelH) * m_scale) : 0.0F; }

void PhotoEditor::doArrange(Renderer& renderer, const LayoutRect& rect) {
  setPosition(rect.x, rect.y);
  setSize(rect.width, rect.height);
  doLayout(renderer);
}

void PhotoEditor::doLayout(Renderer& renderer) {
  m_renderer = &renderer;
  layoutBars(renderer);
  layoutStage(renderer);
  // The browser logs its geometry with the whole window's layout; a step in here lays out the editor alone.
  static const bool geometry = std::getenv("DESK_FILES_GEOMETRY") != nullptr;
  if (std::string now; geometry) {
    appendGeometry(now);
    if (now != m_geometry) {
      m_geometry = now;
      for (const auto line : std::views::split(now, '\n')) {
        if (!line.empty()) {
          kLog.debug("geometry {}", std::string_view(line));
        }
      }
    }
  }
}

void PhotoEditor::appendGeometry(std::string& out) const {
  const auto add = [&out](std::string_view id, const Node* n, float x, float y) {
    float sx = 0.0F;
    float sy = 0.0F;
    Node::mapToScene(n, x, y, sx, sy);
    out += std::format("photo-edit {} {} {}\n", id, static_cast<int>(sx), static_cast<int>(sy));
  };
  const std::array<std::pair<std::string_view, const Button*>, 6> buttons{{{"cancel", m_cancel}, {"undo", m_undo}, {"redo", m_redo},
      {"before", m_beforeButton}, {"save", m_save}, {"save-more", m_saveMore}}};
  for (const auto& [id, button] : buttons) {
    if (button->visible()) {
      add(id, button, button->width() / 2.0F, button->height() / 2.0F);
    }
  }
  for (std::size_t i = 0; i < kGroups; ++i) {
    add(std::format("group-{}", kGroupLooks[i].id), m_groups[i], m_groups[i]->width() / 2.0F, m_groups[i]->height() / 2.0F);
  }
  if (m_straighten->visible()) {
    m_straighten->appendGeometry(out);
  }
  for (const PhotoDial* dial : {m_size, m_eraser}) {
    if (dial->visible()) {
      dial->appendGeometry(out);
    }
  }
  m_ink->appendGeometry(out);
  if (m_partsBar->visible()) {
    m_partsBar->appendGeometry(out);
  }
  if (m_zoomBar->visible()) {
    add("zoom", m_zoomBar, m_zoomBar->width() / 2.0F, m_zoomBar->height() / 2.0F);
  }
  for (const PhotoDial* dial : m_dials) {
    if (dial->visible()) {
      dial->appendGeometry(out);
    }
  }
  for (const PhotoTile* tile : m_tiles) {
    if (tile->visible()) {
      tile->appendGeometry(out);
    }
  }
  if (m_cropRect.width > 0.0F) { // in Draw and Hide it is where the photo is
    add("crop-start", this, m_cropRect.x, m_cropRect.y);
    add("crop-end", this, m_cropRect.x + m_cropRect.width, m_cropRect.y + m_cropRect.height);
  }
}
