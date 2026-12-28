#include "overview/chrome.h"

#include "core/animation.h"
#include "core/color.h"
#include "design_tokens.h"
#include "i18n/strings.h"
#include "output/output.h"
#include "scene/animation_settings.h"
#include "scene/appearance_settings.h"
#include "scene/border_rect.h"
#include "scene/surface_blur.h"
#include "scene/text_buffer.h"
#include "wlr.h"

#include <algorithm>
#include <cairo.h>
#include <cmath>
#include <format>

namespace andromeda::ov {

  namespace {
    constexpr int kNameHeight = 22;
    constexpr int kNameGap = 6;
    constexpr int kFieldHeight = 36;
    constexpr int kCapsuleHeight = 28;
    constexpr int kCapsuleIcon = 18; // app icon in a title capsule (overview handoff)
    constexpr int kIconGap = 6;      // icon to title
    constexpr int kSearchIcon = 16;  // filter field glyph (overview mockup .ov-search .i)
    constexpr int kCapsuleGap = 6;
    constexpr int kCapsuleMaxWidth = 260;
    constexpr int kCapsuleMinCard = 60; // a card narrower than this shows no title
    constexpr int kCloseMinCard = 80;   // nor, narrower than this, a close button
    constexpr int kCloseSize = 24;
    constexpr int kCloseInset = 4; // the button centres this far inside the card's top-right corner
    constexpr int kMenuWidth = 280;
    constexpr int kMenuMargin = 6; // from the output's edge
    constexpr int kMenuGap = 6; // between the chip and the menu
    constexpr int kMenuArtWidth = 44;
    constexpr int kMenuArtHeight = 28;
    constexpr int kMenuArtRadius = 2;

    // One block of a row's drawing, in its 44 x 28 box (prototype MODE_SVG, cut to the box).
    struct ArtBlock {
      int x, y, w, h;
      float alpha;
    };
    struct MenuRow {
      std::string_view key; // compositor.overview.arrange.<key>.name and .description
      std::array<ArtBlock, 4> art;
      size_t blocks;
    };
    constexpr std::array<MenuRow, kMenuRows> kMenu{{
        {"free",
         {{{3, 3, 22, 14, 1.0F}, {17, 10, 24, 15, 0.7F}}}, 2},
        {"scrolling",
         {{{0, 3, 8, 22, 0.35F}, {11, 3, 14, 22, 1.0F}, {28, 3, 14, 22, 1.0F}}}, 3},
        {"split",
         {{{3, 3, 18, 22, 1.0F}, {23, 3, 18, 10, 1.0F}, {23, 15, 8, 10, 1.0F}, {33, 15, 8, 10, 1.0F}}}, 4},
        {"main-stack",
         {{{3, 3, 23, 22, 1.0F}, {28, 3, 13, 6, 1.0F}, {28, 11, 13, 6, 1.0F}, {28, 19, 13, 6, 1.0F}}}, 4},
    }};

    bool boxHolds(const wlr_box& box, double lx, double ly) {
      return lx >= box.x && lx < box.x + box.width && ly >= box.y && ly < box.y + box.height;
    }

    const Tokens::Scheme& activeScheme() {
      return appearanceSettings().scheme == ColorScheme::Light ? Tokens::schemeLight : Tokens::schemeDark;
    }

    const Tokens::Scheme& menuScheme(const GlassPanel& glass) {
      return glass.ink() == glass::Ink::Black ? Tokens::schemeLight : Tokens::schemeDark;
    }

    // Rulebook P3: a level rises on fade_out (quick) and falls on fade.
    void steerLevel(AnimatedValue& level, bool on) {
      const double to = on ? 1.0 : 0.0;
      if (level.target() == to) {
        return;
      }
      if (animationSettings().enabled) {
        level.steerSpring(to, motionSpring(on ? Tokens::springFadeOut : Tokens::springFade));
      } else {
        level.snap(to);
      }
    }

    bool tickLevel(AnimatedValue& level, double nowMsec) {
      const bool ticked = level.tick(nowMsec);
      if (ticked) {
        static_cast<void>(level.finishSpringTail(255.0));
      }
      return ticked;
    }

    float opacityOf(const AnimatedValue& level) { return static_cast<float>(std::clamp(level.current(), 0.0, 1.0)); }

    std::string span(const std::array<float, 4>& color, std::string_view weight, std::string_view text) {
      return std::format("<span foreground='{}' weight='{}'>{}</span>", rgbaHex(color), weight, escapeMarkup(text));
    }

    // The rename caret and the chip's chevron use glyphs the UI font has: "▏" and "▾" each load a fallback font.
    std::string caret(const std::array<float, 4>& color) {
      return std::format("<span background='{}'>&#x2006;</span><span size='83%'>&#x2003;</span>", rgbaHex(color));
    }

    std::string chevron(const std::array<float, 4>& color, double fontPx) {
      return std::format(
          "<span foreground='{}' weight='500' size='46%' rise='{:.2f}pt'>&#x2009;▼&#x2009;</span>", rgbaHex(color),
          0.17 * fontPx
      );
    }

    // Tabler "search" and "circle-x" on their 24-unit grid.
    void drawSearch(cairo_t* cr) {
      cairo_arc(cr, 10.0, 10.0, 7.0, 0.0, 2.0 * M_PI);
      cairo_stroke(cr);
      cairo_move_to(cr, 21.0, 21.0);
      cairo_line_to(cr, 15.0, 15.0);
      cairo_stroke(cr);
    }

    void drawCircleX(cairo_t* cr) {
      cairo_arc(cr, 12.0, 12.0, 9.0, 0.0, 2.0 * M_PI);
      cairo_stroke(cr);
      cairo_move_to(cr, 10.0, 10.0);
      cairo_line_to(cr, 14.0, 14.0);
      cairo_move_to(cr, 14.0, 10.0);
      cairo_line_to(cr, 10.0, 14.0);
      cairo_stroke(cr);
    }

    // A symbol with stroke 2 and round caps, px device pixels square.
    wlr_buffer* strokeIcon(void (*draw)(cairo_t*), int px, const std::array<float, 4>& color) {
      cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, px, px);
      cairo_t* cr = cairo_create(surface);
      cairo_scale(cr, px / 24.0, px / 24.0);
      cairo_set_source_rgba(cr, color[0], color[1], color[2], color[3]);
      cairo_set_line_width(cr, 2.0);
      cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
      draw(cr);
      cairo_destroy(cr);
      cairo_surface_flush(surface);
      wlr_buffer* buffer = imageBuffer(surface);
      cairo_surface_destroy(surface);
      return buffer;
    }

    void destroyNode(wlr_scene_tree*& tree) {
      if (tree != nullptr) {
        wlr_scene_node_destroy(&tree->node);
        tree = nullptr;
      }
    }

  } // namespace

  int plusRadius(double ui) { return scaledRadius(Tokens::radiusR12, ui); }

  int titleIconSize(double ui) { return static_cast<int>(std::lround(kCapsuleIcon * ui)); }

  Chrome::Chrome(wlr_scene_tree* parent, Output* output) : m_tree(wlr_scene_tree_create(parent)), m_output(output) {
    if (m_tree != nullptr) {
      m_filterGlass = std::make_unique<GlassPanel>(m_tree, glass::Role::Menu);
      m_filterGlass->setBottomLayerOnly(appearanceSettings().blur.optimized);
      m_filterGlass->setEnabled(false);
    }
  }

  Chrome::~Chrome() {
    for (const Icon& icon : {m_searchIcon, m_dangerIcon}) {
      if (icon.buffer != nullptr) {
        wlr_buffer_drop(icon.buffer);
      }
    }
    if (m_plusFill != nullptr) {
      wlr_buffer_drop(m_plusFill);
    }
  }

  void Chrome::hidePlusCard() {
    if (m_plusFace != nullptr) {
      wlr_scene_node_set_enabled(&m_plusFace->node, false);
    }
    placeLabel(m_plusGlyph, 0, 0, 0.0F);
    placeLabel(m_plusName, 0, 0, 0.0F);
  }

  void Chrome::placePlusCard(
      const ChromePlusCard& card, const std::array<float, 4>& fill, const std::array<float, 4>& ink, double scale
  ) {
    if (m_tree == nullptr) {
      return;
    }
    if (m_plusFace == nullptr) {
      m_plusFace = wlr_scene_buffer_create(m_tree, nullptr);
      if (m_plusFace == nullptr) {
        return;
      }
      m_plusFace->point_accepts_input = [](wlr_scene_buffer*, double*, double*) { return false; };
      wlr_scene_buffer_set_filter_mode(m_plusFace, WLR_SCALE_FILTER_BILINEAR);
    }
    if (m_plusFill == nullptr || fill != m_plusFillColor) {
      cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
      auto* pixel = reinterpret_cast<std::uint32_t*>(cairo_image_surface_get_data(surface));
      const auto byte = [&fill](size_t channel) {
        return static_cast<std::uint32_t>(std::lround(std::clamp(fill[channel] * fill[3], 0.0F, 1.0F) * 255.0F));
      };
      *pixel = static_cast<std::uint32_t>(std::lround(fill[3] * 255.0F)) << 24 | byte(0) << 16 | byte(1) << 8 | byte(2);
      cairo_surface_mark_dirty(surface);
      wlr_buffer* buffer = imageBuffer(surface);
      cairo_surface_destroy(surface);
      if (buffer == nullptr) {
        return;
      }
      wlr_scene_buffer_set_buffer(m_plusFace, buffer);
      if (m_plusFill != nullptr) {
        wlr_buffer_drop(m_plusFill);
      }
      m_plusFill = buffer;
      m_plusFillColor = fill;
    }
    wlr_scene_buffer_set_opacity(m_plusFace, card.opacity);
    const bool posed = card.opacity > 0.004F && wlr_scene_buffer_set_perspective(m_plusFace, &card.card);
    wlr_scene_node_set_enabled(&m_plusFace->node, posed);

    setLabel(m_plusGlyph, span(ink, "500", "+"), {.font = tokenFont(Tokens::typeLarge, m_ui)}, scale);
    const bool glyph =
        posed && m_plusGlyph.tree != nullptr && m_plusGlyph.text != nullptr && card.width > 0.0F && card.height > 0.0F;
    if (m_plusGlyph.tree != nullptr) {
      wlr_scene_node_set_enabled(&m_plusGlyph.tree->node, glyph);
    }
    if (!glyph) {
      return;
    }
    // The glyph keeps its logical size on the card: its unit square mapped into the card's, about the centre.
    const float a = static_cast<float>(m_plusGlyph.textWidth) / card.width;
    const float b = static_cast<float>(m_plusGlyph.textHeight) / card.height;
    const float tx = 0.5F - 0.5F * a;
    const float ty = 0.5F - 0.5F * b;
    wlr_scene_buffer_perspective glyphPose{};
    const auto& h = card.card.homography;
    for (int row = 0; row < 3; ++row) {
      glyphPose.homography[3 * row] = a * h[3 * row];
      glyphPose.homography[3 * row + 1] = b * h[3 * row + 1];
      glyphPose.homography[3 * row + 2] = tx * h[3 * row] + ty * h[3 * row + 1] + h[3 * row + 2];
    }
    glyphPose.card_width = static_cast<float>(m_plusGlyph.textWidth);
    glyphPose.card_height = static_cast<float>(m_plusGlyph.textHeight);
    wlr_scene_node_set_position(&m_plusGlyph.tree->node, 0, 0);
    wlr_scene_buffer_set_opacity(m_plusGlyph.text, card.opacity);
    wlr_scene_node_set_enabled(&m_plusGlyph.text->node, wlr_scene_buffer_set_perspective(m_plusGlyph.text, &glyphPose));
  }

  void Chrome::Icon::fit(void (*draw)(cairo_t*), int newPx, const std::array<float, 4>& newColor) {
    if (buffer != nullptr && px == newPx && color == newColor) {
      return;
    }
    if (buffer != nullptr) {
      wlr_buffer_drop(buffer);
    }
    buffer = strokeIcon(draw, newPx, newColor);
    px = newPx;
    color = newColor;
  }

  void Chrome::raise() {
    if (m_tree != nullptr) {
      wlr_scene_node_raise_to_top(&m_tree->node);
    }
  }

  const void* Chrome::closeAt(double lx, double ly) const {
    if (m_closeKey == nullptr) {
      return nullptr;
    }
    const double r = u(kCloseSize) / 2.0;
    const double dx = lx - (m_closeBox.x + r);
    const double dy = ly - (m_closeBox.y + r);
    return dx * dx + dy * dy <= r * r ? m_closeKey : nullptr;
  }

  std::optional<size_t> Chrome::chipAt(double lx, double ly) const {
    for (const auto& [workspace, box] : m_chips) {
      if (boxHolds(box, lx, ly)) {
        return workspace;
      }
    }
    return std::nullopt;
  }

  int Chrome::rowAt(bool window, double lx, double ly) const {
    if (!menuHolds(window, lx, ly)) {
      return -1;
    }
    const auto row = std::ranges::find_if(m_openMenu->rows, [&](const wlr_box& box) { return boxHolds(box, lx, ly); });
    return row != m_openMenu->rows.end() ? static_cast<int>(row - m_openMenu->rows.begin()) : -1;
  }

  bool Chrome::menuHolds(bool window, double lx, double ly) const {
    return m_openMenu != nullptr && m_openMenu->id.window == window && boxHolds(m_openMenu->box, lx, ly);
  }

  int Chrome::menuRowAt(double lx, double ly) const { return rowAt(false, lx, ly); }

  bool Chrome::menuContains(double lx, double ly) const { return menuHolds(false, lx, ly); }

  int Chrome::windowMenuRowAt(double lx, double ly) const { return rowAt(true, lx, ly); }

  bool Chrome::windowMenuContains(double lx, double ly) const { return menuHolds(true, lx, ly); }

  bool Chrome::nameAt(double lx, double ly) const { return m_nameBox.has_value() && boxHolds(*m_nameBox, lx, ly); }

  bool Chrome::plusAt(double lx, double ly) const {
    return m_plusInteractive && m_plusBox.has_value() && boxHolds(*m_plusBox, lx, ly);
  }

  void Chrome::setLabel(
      Label& label, const std::string& markup, const LabelStyle& style, double scale, wlr_scene_tree* parent
  ) {
    label.used = true;
    std::string key = std::format(
        "{}|{}|{}|{}|{}|{}|{}|{}|{}", markup, style.font, scale, style.padX, style.width, style.height, style.wrap,
        static_cast<const void*>(style.icon), style.iconSize
    );
    const int lead = style.icon != nullptr ? style.iconSize + u(kIconGap) : 0;
    const int textMax = std::max(1, style.maxWidth - 2 * style.padX - lead);
    // One line narrower than both limits renders the same at either, so a card's animated width costs no re-render.
    const bool sameText = textMax == label.textMax || (!style.wrap && label.textWidth < std::min(textMax, label.textMax));
    if (label.tree != nullptr && key == label.key && sameText) {
      return;
    }
    if (label.tree == nullptr) {
      label.tree = wlr_scene_tree_create(parent != nullptr ? parent : m_tree);
      if (label.tree == nullptr) {
        return;
      }
      wlr_scene_node_set_enabled(&label.tree->node, false);
      label.alpha = -1.0F;
    }
    if (label.text != nullptr) {
      wlr_scene_node_destroy(&label.text->node);
      label.text = nullptr;
    }
    TextBufferResult rendered = renderTextBuffer({
        .markup = markup,
        .font = std::string(style.font),
        .maxWidth = textMax,
        .padding = 0,
        .scale = scale,
        .ellipsize = !style.wrap,
    });
    label.key = std::move(key);
    label.textMax = textMax;
    if (rendered.buffer == nullptr) {
      label.textWidth = label.textHeight = 0;
      return;
    }
    label.textWidth = rendered.logicalWidth;
    label.textHeight = rendered.logicalHeight;
    const bool capsule = style.height > 0;
    label.height = capsule ? style.height : rendered.logicalHeight;
    label.width = !capsule ? label.textWidth
                  : style.width > 0 ? style.width
                                    : std::max(lead + label.textWidth + 2 * style.padX, style.height);
    label.color = style.fill;
    if (capsule) {
      if (label.fill == nullptr) {
        label.fill = wlr_scene_rect_create(label.tree, 1, 1, std::array<float, 4>{}.data());
      }
      if (label.fill != nullptr) {
        wlr_scene_rect_set_size(label.fill, label.width, label.height);
        wlr_scene_rect_set_clipped_region(label.fill, clipped_region_get_default());
        wlr_scene_rect_set_corner_radii(label.fill, corner_radii_all(label.height / 2));
      }
    }
    label.text = addTextNode(label.tree, rendered);
    if (label.text == nullptr) {
      return;
    }
    const int left = style.width > 0 ? style.padX : (label.width - lead - label.textWidth) / 2;
    wlr_scene_node_set_position(&label.text->node, left + lead, (label.height - label.textHeight) / 2);
    if (style.icon != nullptr) {
      if (label.icon == nullptr) {
        label.icon = wlr_scene_buffer_create(label.tree, nullptr);
      }
      if (label.icon != nullptr) {
        label.iconImage.show(label.icon, style.icon);
        label.icon->point_accepts_input = [](wlr_scene_buffer*, double*, double*) { return false; };
        wlr_scene_buffer_set_dest_size(label.icon, style.iconSize, style.iconSize);
        wlr_scene_node_set_position(&label.icon->node, left, (label.height - style.iconSize) / 2);
      }
    } else if (label.icon != nullptr) {
      wlr_scene_node_destroy(&label.icon->node);
      label.icon = nullptr;
      label.iconImage.reset();
    }
    label.alpha = -1.0F; // the new buffer starts opaque
  }

  void Chrome::placeLabel(Label& label, int x, int y, float alpha) {
    if (label.tree == nullptr) {
      return;
    }
    const bool on = alpha > 0.004F && label.text != nullptr;
    if (!on) {
      wlr_scene_node_set_enabled(&label.tree->node, false);
      return;
    }
    // Placed before it is shown: a label shown first would damage where it last was (the origin for a new one).
    wlr_scene_node_set_position(&label.tree->node, x, y);
    wlr_scene_node_set_enabled(&label.tree->node, true);
    if (alpha == label.alpha) {
      return;
    }
    label.alpha = alpha;
    wlr_scene_buffer_set_opacity(label.text, alpha);
    if (label.icon != nullptr) {
      wlr_scene_buffer_set_opacity(label.icon, alpha);
    }
    if (label.fill != nullptr) {
      std::array<float, 4> fill{};
      premultiplied(fill.data(), label.color, alpha);
      wlr_scene_rect_set_color(label.fill, fill.data());
    }
  }

  void Chrome::ensureFrame(Frame& frame) {
    if (frame.tree != nullptr) {
      return;
    }
    frame.tree = wlr_scene_tree_create(m_tree);
    if (frame.tree == nullptr) {
      return;
    }
    const std::array<float, 4> clear{};
    frame.fill = wlr_scene_rect_create(frame.tree, 1, 1, clear.data());
    frame.ring = wlr_scene_border_create(frame.tree, clear.data(), clear.data());
    frame.box = {};
    frame.alpha = -1.0F;
  }

  void Chrome::placeFrame(
      Frame& frame, const wlr_box& box, int radius, int ringWidth, const std::array<float, 4>& fill,
      const std::array<float, 4>& ring, float alpha
  ) {
    ensureFrame(frame);
    if (frame.tree == nullptr) {
      return;
    }
    const bool on = alpha > 0.004F && box.width > 0 && box.height > 0;
    wlr_scene_node_set_enabled(&frame.tree->node, on);
    if (!on) {
      return;
    }
    wlr_scene_node_set_position(&frame.tree->node, box.x, box.y);
    if (box.width != frame.box.width
        || box.height != frame.box.height
        || radius != frame.radius
        || ringWidth != frame.ringWidth) {
      frame.box = box;
      frame.radius = radius;
      frame.ringWidth = ringWidth;
      if (frame.fill != nullptr) {
        wlr_scene_rect_set_size(frame.fill, box.width, box.height);
        wlr_scene_rect_set_clipped_region(frame.fill, clipped_region_get_default());
        wlr_scene_rect_set_corner_radii(frame.fill, corner_radii_all(radius));
      }
      if (frame.ring != nullptr) {
        applyBorderGeometry(frame.ring, makeBorderRing(box.width, box.height, radius, ringWidth, 0), ringWidth, 0);
      }
      frame.alpha = -1.0F;
    }
    frame.box.x = box.x;
    frame.box.y = box.y;
    if (alpha == frame.alpha && fill == frame.fillColor && ring == frame.ringColor) {
      return;
    }
    frame.alpha = alpha;
    frame.fillColor = fill;
    frame.ringColor = ring;
    std::array<float, 4> fillColor{};
    std::array<float, 4> ringColor{};
    premultiplied(fillColor.data(), fill, alpha);
    premultiplied(ringColor.data(), ring, alpha);
    if (frame.fill != nullptr) {
      wlr_scene_node_set_enabled(&frame.fill->node, fill[3] > 0.0F);
      wlr_scene_rect_set_color(frame.fill, fillColor.data());
    }
    if (frame.ring != nullptr) {
      wlr_scene_border_set_colors(frame.ring, ringColor.data(), ringColor.data());
    }
  }

  void Chrome::update(const ChromeFrame& frame) {
    m_ui = frame.ui;
    if (m_tree == nullptr || frame.placement == nullptr) {
      return;
    }
    const Placement& placement = *frame.placement;
    const auto& colors = colorSettings();
    // Ink and fills follow the scheme, as the glass pieces do: colors.* hold one scheme's values.
    const bool light = appearanceSettings().scheme == ColorScheme::Light;
    const Tokens::Scheme& scheme = activeScheme();
    // Name and title capsules are tint-only over the overview's cached wallpaper blur: no per-frame blur.
    const std::array<float, 4> thick = tokenColor(schemePlane(scheme.tintThick, light));
    const std::array<float, 4> thin = tokenColor(schemePlane(scheme.tintThin, light));
    const std::array<float, 4> l1 = tokenColor(scheme.label1);
    const std::array<float, 4> l2 = tokenColor(scheme.label2);
    const std::array<float, 4> l3 = tokenColor(scheme.label3);
    const double scale = frame.scale;
    const float shown = static_cast<float>(std::clamp(frame.progress, 0.0, 1.0));
    const float late = frame.appearAlpha;
    const bool deck = frame.style == Style::Deck;
    const bool grid = frame.style == Style::Grid;
    const auto thumbInteractive = [&](CardKind kind) {
      return kind != CardKind::Thumb || ov::thumbInteractive(frame.style, frame.thumbAlpha);
    };
    const auto labelAlpha = [&](CardKind kind) {
      return frame.style == Style::Spaces && kind == CardKind::Thumb ? frame.thumbAlpha : shown;
    };
    const int ox = frame.output.x;
    const int oy = frame.output.y;
    const auto px = [](double value) { return static_cast<int>(std::lround(value)); };
    // Strip chrome (the plus, the filter) rides the last thumb's zoom travel and piece scale, so the strip moves as one.
    const auto rideStrip = [&](const Rect& settled) {
      wlr_box box{ox + px(settled.x), oy + px(settled.y), px(settled.w), px(settled.h)};
      for (auto it = placement.cards.rbegin(); it != placement.cards.rend(); ++it) {
        if (it->kind != CardKind::Thumb || it->workspace >= frame.workspaces.size() || it->rect.w <= 0) {
          continue;
        }
        const ChromeWorkspace& thumb = frame.workspaces[it->workspace];
        if (thumb.shown && thumb.card.width > 0) {
          const double sx = thumb.card.width / it->rect.w;
          const double sy = thumb.card.height / it->rect.h;
          box = {px(thumb.card.x + (settled.x - it->rect.x) * sx), px(thumb.card.y + (settled.y - it->rect.y) * sy),
                 px(settled.w * sx), px(settled.h * sy)};
        }
        break;
      }
      return box;
    };

    m_chips.clear();
    for (Label& label : m_names) {
      label.used = false;
    }
    m_names.resize(std::max(m_names.size(), frame.workspaces.size()));
    m_nameBox.reset();
    for (size_t index = 0; index < frame.workspaces.size(); ++index) {
      const ChromeWorkspace& workspace = frame.workspaces[index];
      Label& label = m_names[index];
      if (!workspace.shown) {
        continue;
      }
      // A thumb's name is plain text centred under it; a row name carries its arrangement chip. The shown workspace's
      // name turns into a text field with an accent ring while it is renamed (F2); the caret ends the text.
      const bool renaming = frame.renaming.has_value() && index == frame.current;
      const bool chip = !deck && !grid && workspace.kind != CardKind::Thumb && !workspace.arrangement.empty() && !renaming;
      const bool receded = deck && index != frame.current;
      std::string markup = renaming ? span(l1, "600", *frame.renaming) + caret(colors.accentPrimary)
          : receded                 ? span(l2, "normal", workspace.name)
                                    : span(l1, "600", workspace.name);
      if (chip) {
        markup += span(l2, "500", std::format("  ·  {}  ", workspace.arrangement))
            + chevron(l2, Tokens::typeBody.size * m_ui);
      }
      const bool capsule = chip || renaming;
      setLabel(
          label, markup,
          {.font = tokenFont(Tokens::typeBody, m_ui),
           .padX = capsule ? u(8) : 0,
           .height = capsule ? u(kNameHeight) : 0,
           .maxWidth = u(280),
           .fill = renaming ? thick : thin},
          scale
      );
      const wlr_box& card = workspace.card;
      const bool above = !deck && !grid && (workspace.kind == CardKind::Frame || frame.style == Style::TaskView);
      const int x = workspace.kind == CardKind::Thumb || deck || grid ? card.x + (card.width - label.width) / 2 : card.x;
      const int y =
          above ? card.y - label.height - u(kNameGap) : card.y + card.height + u(deck ? Tokens::spaceP16 : kNameGap);
      // Deck names come in over the card's unfold (desktop-deck.html .desk-label).
      const float alpha =
          (deck ? std::clamp((shown - 0.35F) / 0.65F, 0.0F, 1.0F) : labelAlpha(workspace.kind)) * workspace.opacity;
      placeLabel(label, x, y, alpha);
      const wlr_box box{x, y, label.width, label.height};
      if (chip && shown > 0.5F) {
        m_chips.emplace_back(index, box);
      }
      // A name that faded out beside an enlarged desktop takes no press.
      if (index == frame.current && thumbInteractive(workspace.kind) && (!grid || workspace.opacity > 0.5F)) {
        m_nameBox = box;
        placeFrame(m_nameRing, box, box.height / 2, 2, {}, colors.accentPrimary, renaming ? alpha : 0.0F);
      }
    }
    if (!m_nameBox.has_value()) {
      placeFrame(m_nameRing, {}, 0, 0, {}, {}, 0.0F);
    }
    for (Label& label : m_names) {
      if (!label.used && label.tree != nullptr) {
        wlr_scene_node_set_enabled(&label.tree->node, false);
      }
    }

    if (!frame.filter.empty()) {
      m_shownFilter = frame.filter;
    }
    const float filterAlpha = late * frame.filterAlpha;
    if (placement.filter.has_value() && filterAlpha > 0.004F) {
      // Fading out after the filter clears, the field keeps the last text instead of flashing a placeholder.
      const std::string markup = span(l1, "normal", m_shownFilter);
      m_searchIcon.fit(drawSearch, rasterPixels(u(kSearchIcon), scale), l2);
      setLabel(
          m_filter, markup,
          {.font = tokenFont(Tokens::typeBody, m_ui),
           .padX = u(14),
           .height = u(kFieldHeight),
           .maxWidth = u(kFilterWidth),
           .width = u(kFilterWidth),
           .fill = {},
           .icon = m_searchIcon.buffer,
           .iconSize = u(kSearchIcon)},
          scale
      );
      // A fixed place: the field only fades, it never rides the strip's travel.
      const int fx = ox + px(placement.filter->x);
      const int fy = oy + px(placement.filter->y);
      placeLabel(m_filter, fx, fy, filterAlpha);
      if (m_filterGlass != nullptr) {
        m_filterGlass->place({fx, fy, u(kFilterWidth), u(kFieldHeight)}, u(kFieldHeight) / 2, filterAlpha);
        m_filterGlass->setEnabled(true);
      }
    } else {
      placeLabel(m_filter, 0, 0, 0.0F);
      if (m_filterGlass != nullptr) {
        m_filterGlass->setEnabled(false);
      }
    }

    while (m_empties.size() < frame.workspaces.size()) {
      // Made before its label's lazy tree, so the glass sits under the text. It blurs the whole scene: the thumb's
      // wallpaper mirror under it is not the bottom layer.
      m_emptyGlass.push_back(std::make_unique<GlassPanel>(m_tree, glass::Role::Menu));
      m_emptyGlass.back()->setEnabled(false);
      m_empties.emplace_back();
    }
    for (size_t index = 0; index < m_empties.size(); ++index) {
      Label& label = m_empties[index];
      GlassPanel& glass = *m_emptyGlass[index];
      const ChromeWorkspace* workspace = index < frame.workspaces.size() ? &frame.workspaces[index] : nullptr;
      if (workspace == nullptr || !workspace->shown || !workspace->empty || workspace->card.width <= 0) {
        placeLabel(label, 0, 0, 0.0F);
        glass.setEnabled(false);
        continue;
      }
      setLabel(
          label, span(l2, "normal", strings::tr("compositor.overview.no-windows")),
          {.font = tokenFont(Tokens::typeFootnote, m_ui), .padX = u(10), .height = u(kNameHeight), .maxWidth = workspace->card.width},
          scale
      );
      const wlr_box& card = workspace->card;
      const int x = card.x + (card.width - label.width) / 2;
      const int y = card.y + (card.height - label.height) / 2;
      const float unfolded = deck ? std::clamp((shown - 0.4F) / 0.6F, 0.0F, 1.0F) : 1.0F;
      const float alpha =
          (workspace->kind == CardKind::Thumb ? frame.thumbAlpha : late * unfolded) * workspace->opacity;
      placeLabel(label, x, y, alpha);
      glass.place({x, y, label.width, label.height}, label.height / 2, alpha);
      glass.setEnabled(alpha > 0.004F);
    }

    const ChromeWorkspace* chosen = frame.current < frame.workspaces.size() ? &frame.workspaces[frame.current] : nullptr;
    if (frame.noMatch && chosen != nullptr && chosen->shown) {
      const wlr_box area = placement.main.has_value()
          ? wlr_box{ox + px(placement.main->x), oy + px(placement.main->y), px(placement.main->w), px(placement.main->h)}
          : chosen->card;
      setLabel(
          m_noMatch,
          span(l2, "normal", strings::tr("compositor.overview.no-match", "filter", frame.filter)),
          {.font = tokenFont(Tokens::typeBody, m_ui), .maxWidth = std::max(1, area.width - u(48))}, scale
      );
      placeLabel(m_noMatch, area.x + (area.width - m_noMatch.width) / 2, area.y + (area.height - m_noMatch.height) / 2, late);
    } else {
      placeLabel(m_noMatch, 0, 0, 0.0F);
    }

    const int usableBottom = frame.usable.y + frame.usable.height;
    const ChromeWorkspace* current =
        frame.current < frame.workspaces.size() ? &frame.workspaces[frame.current] : nullptr;

    // The shown workspace's card carries a 2 px ink ring just outside it (overview.css .ov-ws.cur; the handoff's 3 px
    // accent is the hover ring, docs/design/deviations.md).
    // A Deck card draws its own ring inside the perspective.
    if (!deck && current != nullptr && current->shown && current->card.width > 0) {
      const int width = 2;
      const wlr_box& card = current->card;
      const wlr_box box{card.x - width, card.y - width, card.width + 2 * width, card.height + 2 * width};
      placeFrame(m_current, box, current->radius + width, width, {}, l1, labelAlpha(current->kind) * current->ring);
    } else {
      placeFrame(m_current, {}, 0, 2, {}, {}, 0.0F);
    }
    const auto lifted = std::ranges::max_element(frame.workspaces, {}, &ChromeWorkspace::lift);
    if (grid && lifted != frame.workspaces.end() && lifted->lift > 0.0F && lifted->shown && &*lifted != current) {
      const int width = 2;
      const wlr_box& card = lifted->card;
      const wlr_box box{card.x - width, card.y - width, card.width + 2 * width, card.height + 2 * width};
      placeFrame(m_lifted, box, lifted->radius + width, width, {}, l1, labelAlpha(lifted->kind) * lifted->lift * 0.5F);
    } else {
      placeFrame(m_lifted, {}, 0, 2, {}, {}, 0.0F);
    }

    m_plusInteractive = ov::thumbInteractive(frame.style, frame.thumbAlpha);
    m_plusBox.reset();
    if (placement.plus.has_value()) {
      const Rect& plus = *placement.plus;
      const wlr_box box = rideStrip(plus);
      if (frame.thumbAlpha > 0.004F && frame.plusAlpha > kPlusHitAlpha && box.width > 0 && box.height > 0) {
        m_plusBox = box;
      }
      if (deck) {
        placeFrame(m_plus, {}, 0, 2, {}, {}, 0.0F);
        placeLabel(m_plusMark, 0, 0, 0.0F);
        if (frame.plusCard.has_value()) {
          placePlusCard(*frame.plusCard, tokenColor(scheme.fill1), l2, scale);
          setLabel(
              m_plusName, span(l2, "normal", strings::tr("compositor.overview.new-desktop")),
              {.font = tokenFont(Tokens::typeBody, m_ui), .maxWidth = u(280)}, scale
          );
          // Named like the workspace cards, under the card (desktop-deck.html .desk-label).
          placeLabel(
              m_plusName, frame.plusCard->flat.x + (frame.plusCard->flat.width - m_plusName.width) / 2,
              frame.plusCard->flat.y + frame.plusCard->flat.height + u(Tokens::spaceP16),
              std::clamp((shown - 0.35F) / 0.65F, 0.0F, 1.0F) * std::min(frame.thumbAlpha, frame.plusCard->opacity)
          );
        } else {
          hidePlusCard();
        }
      } else {
        hidePlusCard();
        placeFrame(m_plus, box, plusRadius(m_ui), 2, {0.5F, 0.5F, 0.5F, 0.08F}, l3, frame.thumbAlpha * frame.plusAlpha);
        setLabel(m_plusMark, span(l2, "normal", "+"), {.font = tokenFont(Tokens::typeLarge, m_ui)}, scale);
        placeLabel(
            m_plusMark, box.x + (box.width - m_plusMark.width) / 2, box.y + (box.height - m_plusMark.height) / 2,
            frame.thumbAlpha * frame.plusAlpha
        );
      }
    } else {
      hidePlusCard();
      placeFrame(m_plus, {}, 0, 2, {}, {}, 0.0F);
      placeLabel(m_plusMark, 0, 0, 0.0F);
    }

    // Window title capsules, centred under their cards, in card stacking order.
    const int capsuleFloor = usableBottom - u(kCapsuleGap);
    for (auto& [key, title] : m_titles) {
      title.label.used = false;
    }
    for (const ChromeWindow& window : frame.windows) {
      if (window.key == nullptr) {
        continue;
      }
      const auto [entry, added] = m_titles.try_emplace(window.key);
      Title& title = entry->second;
      Label& label = title.label;
      setLabel(
          label, span(l1, "600", window.title.empty() ? strings::tr("compositor.overview.untitled") : window.title),
          {.font = tokenFont(Tokens::typeFootnote, m_ui),
           .padX = u(10),
           .height = u(kCapsuleHeight),
           .maxWidth = u(kCapsuleMaxWidth),
           .fill = thick,
           .icon = window.icon,
           .iconSize = titleIconSize(m_ui)},
          scale
      );
      const int centre = window.box.x + window.box.width / 2;
      // An off-screen Strip column sits beside its card; clamped in, its capsule would cover a neighbour's.
      const bool inCard = !window.within.has_value()
          || (centre >= window.within->x && centre < window.within->x + window.within->width);
      const bool wanted = (frame.titlesAlways || window.selected || window.key == frame.hovered)
          && inCard
          && !window.dragged
          && window.box.width > u(kCapsuleMinCard)
          && window.opacity > 0.45F;
      int x = window.box.x + (window.box.width - label.width) / 2;
      if (window.within.has_value()) {
        const wlr_box& card = *window.within;
        x = std::clamp(x, card.x, std::max(card.x, card.x + card.width - label.width));
      }
      // A card reaching down to the usable bottom, or to the bottom of its workspace card, carries its capsule over its own
      // bottom edge instead.
      const int floor =
          window.within.has_value() ? window.within->y + window.within->height - u(kCapsuleGap) : capsuleFloor;
      const int y = std::min(window.box.y + window.box.height + u(kCapsuleGap), floor - label.height);
      // A card that arrives brings its title along; only a change on a card that shows fades.
      if (added) {
        title.level.snap(wanted ? 1.0 : 0.0);
      } else {
        steerLevel(title.level, wanted);
      }
      title.x = x;
      title.y = y;
      title.alpha = late;
      drawTitle(title);
      if (label.tree != nullptr) {
        wlr_scene_node_raise_to_top(&label.tree->node);
      }
    }
    for (auto it = m_titles.begin(); it != m_titles.end();) {
      if (it->second.label.used) {
        ++it;
        continue;
      }
      destroyNode(it->second.label.tree);
      it = m_titles.erase(it);
    }
    updateCloseButtons(frame);
    updateMenus(frame);
  }

  void Chrome::drawTitle(Title& title) {
    placeLabel(title.label, title.x, title.y, title.alpha * opacityOf(title.level));
  }

  void Chrome::updateCloseButtons(const ChromeFrame& frame) {
    // Centred just inside the card's top-right corner, above every capsule.
    const auto boxFor = [this](const wlr_box& card) {
      return wlr_box{
          card.x + card.width - u(kCloseInset) - u(kCloseSize) / 2, card.y + u(kCloseInset) - u(kCloseSize) / 2,
          u(kCloseSize), u(kCloseSize)
      };
    };
    const auto windowOf = [&frame](const void* key) {
      const auto window = std::ranges::find(frame.windows, key, &ChromeWindow::key);
      return window != frame.windows.end() ? &*window : nullptr;
    };
    m_closeKey = nullptr;
    const ChromeWindow* hovered = frame.hovered != nullptr ? windowOf(frame.hovered) : nullptr;
    if (hovered != nullptr
        && !hovered->dragged
        && hovered->box.width > u(kCloseMinCard)
        && hovered->opacity > 0.45F
        && frame.appearAlpha > 0.5F) {
      const Tokens::Scheme& scheme = activeScheme();
      const std::string font = tokenFont(Tokens::typeBody, m_ui);
      LabelStyle style{
          .font = font,
          .height = u(kCloseSize),
          .maxWidth = u(kCloseSize),
          .fill = tokenColor(schemePlane(scheme.tintThick, appearanceSettings().scheme == ColorScheme::Light))
      };
      CloseButton& button = m_closeButtons[hovered->key];
      setLabel(button.idle, span(tokenColor(scheme.label1), "bold", "✕"), style, frame.scale);
      style.fill = tokenColor(scheme.danger);
      setLabel(button.hot, span({1.0F, 1.0F, 1.0F, 1.0F}, "bold", "✕"), style, frame.scale);
      m_closeKey = hovered->key;
      m_closeBox = boxFor(hovered->box);
    }
    for (auto it = m_closeButtons.begin(); it != m_closeButtons.end();) {
      CloseButton& button = it->second;
      const ChromeWindow* window = windowOf(it->first);
      const bool on = it->first == m_closeKey;
      if (window == nullptr || (!on && button.level.target() == 0.0 && !button.level.animating())) {
        destroyNode(button.idle.tree);
        destroyNode(button.hot.tree);
        it = m_closeButtons.erase(it);
        continue;
      }
      steerLevel(button.level, on);
      steerLevel(button.heat, on && frame.closeHovered);
      button.box = boxFor(window->box);
      button.alpha = frame.appearAlpha;
      drawClose(button);
      for (const Label* face : {&button.idle, &button.hot}) {
        if (face->tree != nullptr) {
          wlr_scene_node_raise_to_top(&face->tree->node);
        }
      }
      ++it;
    }
  }

  void Chrome::drawClose(CloseButton& button) {
    const float alpha = button.alpha * opacityOf(button.level);
    const float heat = opacityOf(button.heat);
    placeLabel(button.idle, button.box.x, button.box.y, heat < 1.0F ? alpha : 0.0F);
    placeLabel(button.hot, button.box.x, button.box.y, alpha * heat);
  }

  std::optional<Chrome::MenuContent> Chrome::arrangementMenu(const ChromeFrame& frame) const {
    if (!frame.menu.has_value() || frame.menu->workspace >= frame.workspaces.size()) {
      return std::nullopt;
    }
    const auto chip = std::ranges::find(m_chips, frame.menu->workspace, &std::pair<size_t, wlr_box>::first);
    // A card without a chip opens it, from the window menu, at its name's place under the card.
    const wlr_box& card = frame.workspaces[frame.menu->workspace].card;
    const wlr_box anchor = chip != m_chips.end() ? chip->second : wlr_box{card.x, card.y + card.height, card.width, 0};
    MenuContent menu{
        .id = {.window = false, .x = static_cast<int>(frame.menu->workspace)},
        .hovered = frame.menu->hovered,
        .itemHeight = u(Tokens::componentMenuItemTwoLine),
        .header = strings::tr("compositor.overview.arrange.title", "name", frame.workspaces[frame.menu->workspace].name),
    };
    for (size_t row = 0; row < kMenu.size(); ++row) {
      const std::string_view key = kMenu[row].key;
      menu.items.push_back({
          .text = strings::tr(std::format("compositor.overview.arrange.{}.name", key)),
          .description = strings::tr(std::format("compositor.overview.arrange.{}.description", key)),
          .art = static_cast<int>(row),
          .current = static_cast<int>(row) == frame.menu->current,
      });
    }
    // Under the chip, above it when the output ends first.
    const int width = u(kMenuWidth);
    const int height =
        2 * u(Tokens::componentMenuPadding) + u(Tokens::componentMenuHeader) + kMenuRows * menu.itemHeight;
    const int right = frame.output.x + frame.output.width - u(kMenuMargin) - width;
    const int x = std::max(frame.output.x + u(kMenuMargin), std::min(anchor.x, right));
    const int below = anchor.y + anchor.height + u(kMenuGap);
    const bool fits = below + height <= frame.output.y + frame.output.height - u(kMenuMargin);
    menu.box = {x, fits ? below : anchor.y - u(kMenuGap) - height, width, height};
    menu.anchorX = std::clamp(anchor.x, x, x + width);
    menu.anchorY = fits ? anchor.y + anchor.height : anchor.y;
    return menu;
  }

  std::optional<Chrome::MenuContent> Chrome::windowMenu(const ChromeFrame& frame) const {
    if (!frame.windowMenu.has_value() || frame.windowMenu->rows.empty()) {
      return std::nullopt;
    }
    const ChromeWindowMenu& source = *frame.windowMenu;
    MenuContent menu{
        .id = {.window = true, .x = source.x, .y = source.y},
        .anchorX = static_cast<double>(source.x),
        .anchorY = static_cast<double>(source.y),
        .hovered = source.hovered,
        .itemHeight = u(Tokens::componentMenuItem),
        .header = {},
    };
    for (size_t row = 0; row < source.rows.size(); ++row) {
      const bool danger = source.dangerFrom >= 0 && static_cast<int>(row) >= source.dangerFrom;
      menu.items.push_back({.text = std::string(source.rows[row]), .danger = danger});
      menu.symbols = menu.symbols || danger;
    }
    // At the pointer, kept on the output.
    const int width = u(Tokens::componentMenuFixedWidth);
    const int height = 2 * u(Tokens::componentMenuPadding) + static_cast<int>(source.rows.size()) * menu.itemHeight;
    const auto keep = [this](int at, int start, int extent, int size) {
      return std::max(start + u(kMenuMargin), std::min(at, start + extent - u(kMenuMargin) - size));
    };
    menu.box = {
        keep(source.x, frame.output.x, frame.output.width, width),
        keep(source.y, frame.output.y, frame.output.height, height), width, height
    };
    return menu;
  }

  Chrome::MenuPanel& Chrome::panelFor(const MenuId& id) {
    const auto shows = [&id](const MenuPanel& panel) { return panel.grow.shown() && panel.id == id; };
    if (const auto panel = std::ranges::find_if(m_menuPanels, shows); panel != m_menuPanels.end()) {
      return *panel;
    }
    MenuPanel& panel = &m_menuPanels.front() == m_openMenu ? m_menuPanels.back() : m_menuPanels.front();
    panel.id = id;
    panel.grow.close(false);
    panel.lensLevel.snap(0.0);
    return panel;
  }

  void Chrome::updateMenus(const ChromeFrame& frame) {
    std::optional<MenuContent> content = windowMenu(frame);
    if (!content.has_value()) {
      content = arrangementMenu(frame);
    }
    MenuPanel* open = content.has_value() ? &panelFor(content->id) : nullptr;
    if (m_openMenu != nullptr && m_openMenu != open) {
      m_openMenu->grow.close();
    }
    m_openMenu = open;
    if (open != nullptr) {
      fillMenu(*open, std::move(*content), frame.scale);
      open->grow.setAnchor(open->content.anchorX, open->content.anchorY);
      open->grow.open();
    }
    for (MenuPanel& panel : m_menuPanels) {
      if (panel.tree != nullptr && &panel != m_openMenu) {
        wlr_scene_node_raise_to_top(&panel.tree->node);
        drawMenu(panel);
      }
    }
    if (m_openMenu != nullptr && m_openMenu->tree != nullptr) {
      wlr_scene_node_raise_to_top(&m_openMenu->tree->node);
      drawMenu(*m_openMenu);
    }
  }

  void Chrome::fillMenu(MenuPanel& panel, MenuContent content, double scale) {
    if (panel.tree == nullptr) {
      panel.tree = wlr_scene_tree_create(m_tree);
      panel.glass = std::make_unique<GlassPanel>(panel.tree, glass::Role::Menu);
      panel.lens = std::make_unique<SelectionLens>(panel.tree);
    }
    if (!panel.grow.shown()) {
      panel.glass->open(m_output, content.box, [this, &panel, scale] {
        if (!panel.grow.shown()) {
          return;
        }
        fillMenu(panel, panel.content, scale);
        drawMenu(panel);
        m_output->requestFrame();
      });
    }
    const Tokens::Scheme& scheme = menuScheme(*panel.glass);
    panel.box = content.box;
    panel.rows.clear();
    panel.textCount = 0;
    panel.blockCount = 0;
    panel.symbolCount = 0;
    const int pad = u(Tokens::componentMenuPadding);
    const int inset = u(Tokens::componentMenuItemInset);
    const auto addText = [&](const std::string& markup, const Tokens::Type& type, int x, int top, int height, bool wrap) {
      if (panel.textCount == panel.texts.size()) {
        panel.texts.emplace_back();
      }
      MenuPanel::Text& text = panel.texts[panel.textCount++];
      setLabel(
          text.label, markup,
          {.font = tokenFont(type, m_ui), .maxWidth = std::max(1, content.box.width - pad - inset - x), .wrap = wrap}, scale,
          panel.tree
      );
      text.x = x;
      text.y = top + (height - text.label.height) / 2;
    };
    int top = pad;
    if (!content.header.empty()) {
      const int height = u(Tokens::componentMenuHeader);
      addText(content.header, Tokens::typeCaption, pad + inset, top, height, false);
      top += height;
    }
    for (const MenuItem& item : content.items) {
      const wlr_box row{pad, top, content.box.width - 2 * pad, content.itemHeight};
      panel.rows.push_back({content.box.x + row.x, content.box.y + row.y, row.width, row.height});
      int x = pad + inset;
      if (item.art >= 0) {
        const MenuRow& drawing = kMenu[static_cast<size_t>(item.art)];
        const int artY = top + (content.itemHeight - u(kMenuArtHeight)) / 2;
        for (size_t index = 0; index < drawing.blocks; ++index) {
          if (panel.blockCount == panel.blocks.size()) {
            panel.blocks.push_back({.rect = wlr_scene_rect_create(panel.tree, 1, 1, std::array<float, 4>{}.data())});
          }
          const ArtBlock& block = drawing.art[index];
          MenuPanel::Block& piece = panel.blocks[panel.blockCount++];
          piece.box = {x + u(block.x), artY + u(block.y), u(block.w), u(block.h)};
          piece.alpha = block.alpha;
        }
        x += u(kMenuArtWidth) + inset;
      }
      if (content.symbols) {
        const int size = u(Tokens::sizeSymbol);
        if (item.danger) {
          if (panel.symbolCount == panel.symbols.size()) {
            panel.symbols.push_back({.node = wlr_scene_buffer_create(panel.tree, nullptr)});
          }
          MenuPanel::Symbol& symbol = panel.symbols[panel.symbolCount++];
          symbol.box = {x, top + (content.itemHeight - size) / 2, size, size};
          m_dangerIcon.fit(drawCircleX, rasterPixels(size, scale), tokenColor(scheme.dangerText));
          if (symbol.node != nullptr) {
            wlr_scene_buffer_set_buffer(symbol.node, m_dangerIcon.buffer);
          }
        }
        x += size + u(Tokens::spaceP8);
      }
      std::string markup = span(tokenColor(scheme.label1), item.description.empty() ? "normal" : "600", item.text);
      if (item.current) {
        markup += span(tokenColor(scheme.accentText), "bold", "  ✓");
      }
      if (!item.description.empty()) {
        markup += std::format(
            "\n<span size='small' foreground='{}'>{}</span>", rgbaHex(tokenColor(scheme.label2)),
            escapeMarkup(item.description)
        );
      }
      addText(markup, item.art >= 0 ? Tokens::typeFootnote : Tokens::typeBody, x, top, content.itemHeight, item.art >= 0);
      top += content.itemHeight;
    }
    const bool lit = content.hovered >= 0 && static_cast<size_t>(content.hovered) < panel.rows.size();
    if (lit) {
      const wlr_box& row = panel.rows[static_cast<size_t>(content.hovered)];
      // Kept relative to the box, so a menu that moves with its chip carries its lens.
      panel.lens->moveTo(
          {row.x - content.box.x, row.y - content.box.y, row.width, row.height}, panel.lensLevel.current() > 0.0
      );
    }
    steerLevel(panel.lensLevel, lit);
    panel.content = std::move(content);
  }

  void Chrome::drawMenu(MenuPanel& panel) {
    const bool shown = panel.grow.shown();
    wlr_scene_node_set_enabled(&panel.tree->node, shown);
    if (!shown) {
      return;
    }
    const float opacity = panel.grow.opacity();
    const auto placed = [&panel](const wlr_box& box) {
      return panel.grow.apply({panel.box.x + box.x, panel.box.y + box.y, box.width, box.height});
    };
    panel.glass->place(panel.grow.apply(panel.box), scaledRadius(Tokens::componentMenuRadius, m_ui), opacity);
    panel.lens->draw(
        placed(panel.lens->box()), scaledRadius(Tokens::componentMenuItemRadius, m_ui),
        opacity * opacityOf(panel.lensLevel), panel.glass->ink() == glass::Ink::Black
    );
    for (size_t index = 0; index < panel.blocks.size(); ++index) {
      const MenuPanel::Block& block = panel.blocks[index];
      if (block.rect == nullptr) {
        continue;
      }
      const bool used = index < panel.blockCount;
      wlr_scene_node_set_enabled(&block.rect->node, used);
      if (!used) {
        continue;
      }
      const wlr_box box = placed(block.box);
      std::array<float, 4> color{};
      premultiplied(color.data(), colorSettings().accentPrimary, block.alpha * opacity);
      wlr_scene_node_set_position(&block.rect->node, box.x, box.y);
      wlr_scene_rect_set_size(block.rect, box.width, box.height);
      wlr_scene_rect_set_corner_radius(block.rect, scaledRadius(kMenuArtRadius, m_ui));
      wlr_scene_rect_set_color(block.rect, color.data());
    }
    for (size_t index = 0; index < panel.symbols.size(); ++index) {
      const MenuPanel::Symbol& symbol = panel.symbols[index];
      if (symbol.node == nullptr) {
        continue;
      }
      wlr_scene_node_set_enabled(&symbol.node->node, index < panel.symbolCount);
      const wlr_box box = placed(symbol.box);
      wlr_scene_node_set_position(&symbol.node->node, box.x, box.y);
      wlr_scene_buffer_set_dest_size(symbol.node, box.width, box.height);
      wlr_scene_buffer_set_opacity(symbol.node, opacity);
    }
    for (size_t index = 0; index < panel.texts.size(); ++index) {
      MenuPanel::Text& text = panel.texts[index];
      const wlr_box box = placed({text.x, text.y, text.label.textWidth, text.label.textHeight});
      placeLabel(text.label, box.x, box.y, index < panel.textCount ? opacity : 0.0F);
      if (text.label.text != nullptr) {
        wlr_scene_buffer_set_dest_size(text.label.text, box.width, box.height);
      }
    }
  }

  bool Chrome::tick(double nowMsec) {
    for (auto& [key, title] : m_titles) {
      if (tickLevel(title.level, nowMsec)) {
        drawTitle(title);
      }
    }
    for (auto& [key, button] : m_closeButtons) {
      const bool faded = tickLevel(button.level, nowMsec);
      if (tickLevel(button.heat, nowMsec) || faded) {
        drawClose(button);
      }
    }
    for (MenuPanel& panel : m_menuPanels) {
      if (panel.tree == nullptr) {
        continue;
      }
      const bool grew = panel.grow.tick(nowMsec);
      const bool lit = tickLevel(panel.lensLevel, nowMsec);
      if (panel.lens->tick(nowMsec) || grew || lit) {
        drawMenu(panel);
      }
    }
    return animating();
  }

  bool Chrome::animating() const {
    return std::ranges::any_of(m_titles, [](const auto& entry) { return entry.second.level.animating(); })
        || std::ranges::any_of(m_closeButtons, [](const auto& entry) {
             return entry.second.level.animating() || entry.second.heat.animating();
           })
        || std::ranges::any_of(m_menuPanels, [](const MenuPanel& panel) {
             return panel.tree != nullptr
                 && (panel.grow.animating() || panel.lensLevel.animating() || panel.lens->animating());
           });
  }

} // namespace andromeda::ov
