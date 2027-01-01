#include "chrome/ssd_frame.h"

#include "core/animation_loop.h"
#include "core/color.h"
#include "design_tokens.h"
#include "settings/animation_settings.h"
#include "settings/appearance_settings.h"
#include "settings/ssd_frame_geometry.h"
#include "scene/text_buffer.h"
#include "scene/tab_label_cache.h"
#include "output/output.h"
#include "output/screens.h"
#include "scene/border_ring.h"
#include "wlr.h"

#include <algorithm>
#include <cairo.h>
#include <cmath>
#include <numbers>
#include <utility>
#include <vector>

namespace andromeda {

  namespace {
    // Frames with a hover fade running; a frame leaves the list when it rests or is destroyed.
    std::vector<SsdFrame*> g_hoverFading;
    TitleBarMotion* g_titleBarMotion = nullptr;

    void startHoverFade(SsdFrame* frame) {
      if (std::ranges::find(g_hoverFading, frame) == g_hoverFading.end()) {
        g_hoverFading.push_back(frame);
      }
    }
  } // namespace

  TitleBarMotion::TitleBarMotion(AnimationLoop& loop, const Screens& screens) : m_loop(loop), m_screens(screens) {
    g_titleBarMotion = this;
    m_loop.add(*this);
  }

  TitleBarMotion::~TitleBarMotion() {
    m_loop.remove(*this);
    g_titleBarMotion = nullptr;
  }

  bool TitleBarMotion::tickAnimations(double nowMsec) {
    // A tick can end a fade, which drops the frame from the list.
    const std::vector<SsdFrame*> frames = g_hoverFading;
    for (SsdFrame* frame : frames) {
      if (!frame->tickHover(nowMsec)) {
        std::erase(g_hoverFading, frame);
      }
    }
    return !g_hoverFading.empty();
  }

  bool TitleBarMotion::shows(const Output& output, const SsdFrame& frame) const {
    const wlr_box bar = frame.barBox();
    // A bar that has left every screen still has to end its fade, so any output may tick it.
    return output.overlaps(bar)
        || std::ranges::none_of(m_screens.all(), [&bar](const auto& other) { return other->overlaps(bar); });
  }

  void TitleBarMotion::scheduleFrames(const SsdFrame& frame) {
    for (const auto& output : m_screens.all()) {
      if (shows(*output, frame)) {
        output->requestFrame();
      }
    }
  }

  bool TitleBarMotion::hasActiveAnimations() const { return !g_hoverFading.empty(); }

  bool TitleBarMotion::animatesOn(const Output* output) const {
    return output != nullptr
        && std::ranges::any_of(g_hoverFading, [&](const SsdFrame* frame) { return shows(*output, *frame); });
  }

  namespace {
    bool rejectInput(wlr_scene_buffer*, double*, double*) { return false; }

    std::array<float, 4> rgba(std::uint32_t value) { return tokenColor(value); }

    bool lightScheme() { return appearanceSettings().scheme == ColorScheme::Light; }
    const auto& scheme() { return lightScheme() ? Tokens::schemeLight : Tokens::schemeDark; }

    struct Palette {
      std::array<float, 4> background, backgroundUnfocused, text, textUnfocused;
    };

    // Each colour the config leaves unset follows the light or dark scheme (header, label_1, inactive label_3).
    Palette palette() {
      const auto& colors = colorSettings().titleBar;
      const auto& s = scheme();
      return {
          colors.background.value_or(rgba(schemePlane(s.header, lightScheme()))),
          colors.backgroundUnfocused.value_or(rgba(schemePlane(s.header, lightScheme()))),
          colors.text.value_or(rgba(s.label1)), colors.textUnfocused.value_or(rgba(s.label3))
      };
    }

    // Empty logical px around a Windows mark in its buffer: the pixel the scene may cut falls in them.
    constexpr int kGlyphMargin = 1;
    // The square fills its box, so it is smaller than the other marks (WindowButtons kMaximizeSymbol).
    constexpr float kSquareSymbol = 10.0F;
    // On the glyphs' 24 unit grid: they have a stroke of 2, and the apps' text rendering draws it this heavy.
    constexpr double kHeaderStroke = 2.8;

    // A button glyph in `px` device pixels square. Windows marks are `mark` device pixels and fill their box; macOS marks
    // sit inside the light, which is the whole buffer.
    wlr_buffer* glyphBuffer(
        TitleBarButton button, bool mac, int px, int mark, const std::array<float, 4>& color, double lineScale
    ) {
      cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, px, px);
      cairo_t* cr = cairo_create(surface);
      cairo_set_source_rgba(cr, color[0], color[1], color[2], color[3]);
      const double line = std::max(1.0, std::round(lineScale));
      cairo_set_line_width(cr, line);
      cairo_translate(cr, (px - mark) / 2, (px - mark) / 2);
      const double lo = mac ? mark * 0.3 : line / 2.0;
      const double hi = mark - lo;
      const double mid = std::floor(mark / 2.0) + (static_cast<int>(line) % 2 == 1 ? 0.5 : 0.0);
      switch (button) {
      case TitleBarButton::Minimize:
        cairo_move_to(cr, lo, mid);
        cairo_line_to(cr, hi, mid);
        break;
      case TitleBarButton::Maximize:
        if (mac) {
          cairo_move_to(cr, lo, mid);
          cairo_line_to(cr, hi, mid);
          cairo_move_to(cr, mid, lo);
          cairo_line_to(cr, mid, hi);
        } else {
          cairo_rectangle(cr, lo, lo, hi - lo, hi - lo);
        }
        break;
      case TitleBarButton::Close:
        cairo_move_to(cr, lo, lo);
        cairo_line_to(cr, hi, hi);
        cairo_move_to(cr, hi, lo);
        cairo_line_to(cr, lo, hi);
        break;
      }
      cairo_stroke(cr);
      cairo_destroy(cr);
      cairo_surface_flush(surface);
      wlr_buffer* buffer = imageBuffer(surface);
      cairo_surface_destroy(surface);
      return buffer;
    }

    // The Andromeda marks are the Tabler glyphs of our own headers (ui/controls/window_buttons.cpp) on their 24 unit grid:
    // minus, x and square, or minimize on a maximized window.
    wlr_buffer* headerGlyphBuffer(
        TitleBarButton button, bool maximized, int px, double scale, const std::array<float, 4>& color
    ) {
      cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, px, px);
      cairo_t* cr = cairo_create(surface);
      cairo_set_source_rgba(cr, color[0], color[1], color[2], color[3]);
      // The square's sides stand on whole pixels from the centre, so they are as sharp as the line through it.
      const bool square = button == TitleBarButton::Maximize && !maximized;
      const double size = (square ? kSquareSymbol : Tokens::sizeSymbolInline) * scale;
      const double unit = square ? std::max(1.0, std::round(size * 9.0 / 24.0)) / 9.0 : size / 24.0;
      const double line = kHeaderStroke * Tokens::sizeSymbolInline * scale / 24.0;
      // An odd line stands on a pixel's centre and an even one between two, so both stay sharp.
      const double centre = std::floor(px / 2.0) + (std::lround(line) % 2 == 1 ? 0.5 : 0.0);
      cairo_translate(cr, centre - 12.0 * unit, centre - 12.0 * unit);
      cairo_scale(cr, unit, unit);
      cairo_set_line_width(cr, line / unit);
      cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
      cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
      constexpr double kQuarter = std::numbers::pi / 2.0;
      switch (button) {
      case TitleBarButton::Minimize:
        cairo_move_to(cr, 5, 12);
        cairo_line_to(cr, 19, 12);
        break;
      case TitleBarButton::Maximize:
        for (int corner = 0; corner < 4; ++corner) {
          cairo_save(cr);
          cairo_translate(cr, 12, 12);
          cairo_rotate(cr, corner * kQuarter);
          if (maximized) {
            cairo_move_to(cr, 3, 7);
            cairo_line_to(cr, 3, 5);
            cairo_arc(cr, 5, 5, 2, 2 * kQuarter, 3 * kQuarter);
            cairo_line_to(cr, 7, 3);
          } else {
            cairo_move_to(cr, -7, -9);
            cairo_line_to(cr, 7, -9);
            cairo_arc(cr, 7, -7, 2, -kQuarter, 0);
          }
          cairo_restore(cr);
        }
        break;
      case TitleBarButton::Close:
        cairo_move_to(cr, 6, 6);
        cairo_line_to(cr, 18, 18);
        cairo_move_to(cr, 18, 6);
        cairo_line_to(cr, 6, 18);
        break;
      }
      cairo_stroke(cr);
      cairo_destroy(cr);
      cairo_surface_flush(surface);
      wlr_buffer* buffer = imageBuffer(surface);
      cairo_surface_destroy(surface);
      return buffer;
    }
  } // namespace

  SsdFrame::SsdFrame(wlr_scene_tree* parent, std::shared_ptr<TabLabelCache> labels, wlr_scene_tree* inputParent)
      : m_tree(wlr_scene_tree_create(parent)),
        m_gripTree(wlr_scene_tree_create(inputParent != nullptr ? inputParent : parent)), m_labels(std::move(labels)) {
    if (inputParent != nullptr && parent->node.parent == inputParent) {
      // Client surfaces and popups keep input priority over invisible resize grips.
      wlr_scene_node_place_below(&m_gripTree->node, &parent->node);
    }
    const float clear[4]{};
    m_background = wlr_scene_rect_create(m_tree, 1, 1, clear);
    m_separator = wlr_scene_rect_create(m_tree, 1, 1, clear);
    m_hoverCell = wlr_scene_rect_create(m_tree, 1, 1, clear);
    wlr_scene_node_set_enabled(&m_hoverCell->node, false);
    m_close = wlr_scene_rect_create(m_tree, 1, 1, clear);
    m_maximize = wlr_scene_rect_create(m_tree, 1, 1, clear);
    m_minimize = wlr_scene_rect_create(m_tree, 1, 1, clear);
    for (auto*& glyph : m_glyphs) {
      glyph = wlr_scene_buffer_create(m_tree, nullptr);
      glyph->point_accepts_input = rejectInput;
      wlr_scene_node_set_enabled(&glyph->node, false);
    }
    for (auto*& grip : m_grips)
      grip = wlr_scene_rect_create(m_gripTree, 1, 1, clear);
    wlr_scene_node_set_enabled(&m_tree->node, false);
    wlr_scene_node_set_enabled(&m_gripTree->node, false);
  }

  SsdFrame::~SsdFrame() {
    std::erase(g_hoverFading, this);
    m_blur.destroy();
    wlr_scene_node_destroy(&m_gripTree->node);
    wlr_scene_node_destroy(&m_tree->node);
  }

  void SsdFrame::layout(const ViewChromeGeometry& geometry) {
    if (m_geometry == geometry)
      return;
    m_geometry = geometry;
    redraw();
  }
  void SsdFrame::setFocusLevel(float level) {
    level = std::clamp(level, 0.0F, 1.0F);
    if (m_focusLevel == level)
      return;
    const bool crossed = InkLabel::crosses(m_focusLevel);
    m_focusLevel = level;
    if (crossed && InkLabel::crosses(level)) {
      updateColors();
    } else {
      redraw();
    }
  }
  void SsdFrame::setAlpha(float alpha) { setAlphas(alpha, alpha); }
  void SsdFrame::setAlphas(float chromeAlpha, float blurAlpha) {
    chromeAlpha = std::clamp(chromeAlpha, 0.0F, 1.0F);
    blurAlpha = std::clamp(blurAlpha, 0.0F, 1.0F);
    if (m_alpha == chromeAlpha && m_blurAlpha == blurAlpha)
      return;
    m_alpha = chromeAlpha;
    m_blurAlpha = blurAlpha;
    updateColors();
  }
  void SsdFrame::reloadConfig() { redraw(); }
  void SsdFrame::setTitle(std::string_view title) {
    if (m_title == title)
      return;
    m_title = title;
    redraw();
  }
  void SsdFrame::setResizable(bool resizable) {
    if (m_resizable == resizable)
      return;
    m_resizable = resizable;
    redraw();
  }
  void SsdFrame::setMaximizeEnabled(bool enabled) {
    if (m_maximizeEnabled == enabled)
      return;
    m_maximizeEnabled = enabled;
    updateColors();
  }
  void SsdFrame::setButtons(std::span<const TitleBarButton> buttons) {
    if (std::ranges::equal(m_buttons, buttons))
      return;
    m_buttons.assign(buttons.begin(), buttons.end());
    redraw();
  }
  void SsdFrame::setMaximized(bool maximized) {
    if (m_maximized == maximized)
      return;
    m_maximized = maximized;
    updateColors();
  }
  void SsdFrame::setHovered(SsdFramePart part, bool fade) {
    if (m_hovered == part)
      return;
    m_hovered = part;
    // P3: the wash comes in on fade_out (quick) and leaves on fade (slower); between two buttons it moves at once.
    const bool animate = fade && animationSettings().enabled && !m_preview && g_titleBarMotion != nullptr;
    if (part != SsdFramePart::None) {
      m_shownHover = part;
    }
    const double target = part != SsdFramePart::None ? 1.0 : 0.0;
    if (animate && m_hoverLevel.current() != target) {
      const auto& spring = target > 0.0 ? Tokens::springFadeOut : Tokens::springFade;
      m_hoverLevel.settleSpring(target, motionSpring(spring));
      startHoverFade(this);
      g_titleBarMotion->scheduleFrames(*this);
    } else {
      m_hoverLevel.snap(target);
      if (target == 0.0) {
        m_shownHover = SsdFramePart::None;
      }
    }
    updateColors();
  }

  wlr_box SsdFrame::barBox() const {
    wlr_box box{.x = 0, .y = 0, .width = m_background->width, .height = m_background->height};
    wlr_scene_node_coords(&m_background->node, &box.x, &box.y);
    return box;
  }

  bool SsdFrame::tickHover(double nowMsec) {
    // tick() also answers true on the step that settles; the frame leaves the list only once nothing moves.
    m_hoverLevel.tick(nowMsec);
    const bool running = m_hoverLevel.animating();
    if (!running && m_hoverLevel.current() <= 0.0) {
      m_shownHover = SsdFramePart::None;
    }
    updateColors();
    return running;
  }
  void SsdFrame::setPressed(SsdFramePart part) {
    if (m_pressed == part)
      return;
    m_pressed = part;
    updateColors();
  }

  void SsdFrame::setSolid() {
    m_solid = true;
    updateColors();
  }

  void SsdFrame::setBlurOptions(const SurfaceBlurOptions& options) {
    m_blurOptions = options;
    updateBlur();
  }
  void SsdFrame::setBlurLive(bool live) {
    m_blur.setLive(live);
    updateBlur();
  }

  void SsdFrame::updateBlur() {
    const Palette tones = palette();
    const float backgroundAlpha = std::lerp(tones.backgroundUnfocused[3], tones.background[3], m_focusLevel);
    // The title bar has its own transparency, independent of the client's opaque region or alpha mask.
    const bool enabled = m_tree->node.enabled
        && !m_solid
        && m_blurOptions.enabled.value_or(false)
        && backgroundAlpha * m_alpha < 1.0F
        && backgroundAlpha >= m_blurOptions.ignoreAlpha;
    if (!enabled) {
      m_blur.hide();
      return;
    }
    m_blur.setAlpha(m_blurAlpha);
    const glass::Material material = configWindowGlass();
    m_blur.setLiquid(material.level);
    m_blur.setRim(material.rim);
    m_blur.setClarity(material.clarity);
    // Blur the backdrop below the window, excluding the window's own client content near the title bar seam.
    const wlr_box box{
        m_tree->node.x + m_background->node.x, m_tree->node.y + m_background->node.y, m_background->width,
        m_background->height
    };
    m_blur.update(
        m_tree->node.parent, nullptr, box, box, m_background->corners, nullptr,
        {.enabled = true, .optimized = m_blurOptions.optimized, .always = true}
    );
  }

  int SsdFrame::zoomed(int value) const { return static_cast<int>(std::lround(value * m_geometry.zoom)); }

  void SsdFrame::updateColors() {
    const auto& colors = colorSettings().titleBar;
    const TitleBarStyle style = appearanceSettings().titleBar.style;
    const Palette tones = palette();
    const auto& tokens = scheme();
    float color[4];
    std::array<float, 4> background = mixedColor(tones.backgroundUnfocused, tones.background, m_focusLevel);
    if (m_solid) {
      background[3] = 1.0F;
    }
    premultiplied(color, background, m_alpha);
    wlr_scene_rect_set_color(m_background, color);
    premultiplied(color, rgba(tokens.separator), m_alpha);
    wlr_scene_rect_set_color(m_separator, color);
    const auto level = static_cast<float>(std::clamp(m_hoverLevel.current(), 0.0, 1.0));
    const bool buttonHovered = level > 0.0F
        && (m_shownHover == SsdFramePart::Close
            || m_shownHover == SsdFramePart::Maximize
            || m_shownHover == SsdFramePart::Minimize);
    const auto button = [&](wlr_scene_rect* rect, std::array<float, 4> value, SsdFramePart part, bool enabled) {
      if (style == TitleBarStyle::Windows) {
        // Windows draws glyphs only; the round marks stay hidden.
        wlr_scene_node_set_enabled(&rect->node, false);
        return;
      }
      if (style == TitleBarStyle::Andromeda) {
        // The round wash behind a mark, as WindowButtons draws it.
        const bool pressed = m_pressed == part;
        value = part == SsdFramePart::Close ? rgba(tokens.danger) : rgba(pressed ? tokens.fill2 : tokens.fill1);
        const float shown = !enabled ? 0.0F : pressed ? 1.0F : m_shownHover == part ? level : 0.0F;
        premultiplied(color, value, m_alpha * shown);
        wlr_scene_rect_set_color(rect, color);
        return;
      }
      // Lights at full strength; an inactive window shows all three in fill_3.
      const float alpha = enabled ? 1.0F : 0.35F;
      value = mixedColor(rgba(tokens.fill3), value, m_focusLevel);
      if (enabled && m_pressed == part) {
        for (size_t i = 0; i < 3; ++i)
          value[i] *= 0.8F;
      }
      premultiplied(color, value, m_alpha * alpha);
      wlr_scene_rect_set_color(rect, color);
    };
    button(m_close, rgba(Tokens::componentWindowButtonsClose), SsdFramePart::Close, true);
    button(m_maximize, rgba(Tokens::componentWindowButtonsZoom), SsdFramePart::Maximize, m_maximizeEnabled);
    button(m_minimize, rgba(Tokens::componentWindowButtonsMinimize), SsdFramePart::Minimize, true);

    // Glyphs: Andromeda (label_2) and Windows (label_1) always, white on the close fill; lights only while the group is
    // hovered. Colours set in the config ink the Andromeda marks.
    const bool ownColors = colors == std::remove_cvref_t<decltype(colors)>{};
    const std::array inks{colors.minimize, colors.maximize, colors.close};
    const double scale = m_geometry.scale;
    constexpr std::array kButtons{TitleBarButton::Minimize, TitleBarButton::Maximize, TitleBarButton::Close};
    constexpr std::array kParts{SsdFramePart::Minimize, SsdFramePart::Maximize, SsdFramePart::Close};
    for (size_t i = 0; i < kButtons.size(); ++i) {
      wlr_scene_buffer* glyph = m_glyphs[static_cast<size_t>(kButtons[i])];
      if (glyph == nullptr) {
        continue;
      }
      const auto& box = m_parts.button(kButtons[i]);
      const bool shown = box.has_value() && m_geometry.titleBarHeight > 0
          && (style != TitleBarStyle::Macos || (m_focusLevel > 0.0F && buttonHovered));
      wlr_scene_node_set_enabled(&glyph->node, shown);
      if (!shown) {
        continue;
      }
      const bool enabled = kButtons[i] != TitleBarButton::Maximize || m_maximizeEnabled;
      const bool lights = style == TitleBarStyle::Macos;
      const bool header = style == TitleBarStyle::Andromeda;
      const std::array<float, 4> ink = lights ? std::array<float, 4>{0.0F, 0.0F, 0.0F, 0.6F}
          : !enabled                 ? rgba(tokens.label3)
          : (m_shownHover == SsdFramePart::Close && kParts[i] == SsdFramePart::Close && level > 0.5F)
          ? std::array<float, 4>{1, 1, 1, 1}
          : !header   ? rgba(tokens.label1)
          : ownColors ? rgba(tokens.label2)
                      : inks[i];
      // Redrawn only when its look changes; fades only change the node's opacity.
      const int margin = style == TitleBarStyle::Windows ? kGlyphMargin : 0;
      const wlr_box around{
          box->x - margin, box->y - m_geometry.titleBarHeight - margin, box->width + 2 * margin, box->height + 2 * margin
      };
      const int px = rasterPixels(around.width, scale);
      const int mark = margin == 0 ? px : static_cast<int>(std::lround(box->width * scale));
      const double lineScale = scale * appearanceSettings().uiScale;
      const GlyphKey key{.px = px, .mark = mark, .style = style, .maximized = m_maximized, .ink = ink, .lineScale = lineScale};
      if (m_glyphKeys[static_cast<size_t>(kButtons[i])] != key) {
        m_glyphKeys[static_cast<size_t>(kButtons[i])] = key;
        wlr_buffer* buffer = header
            ? headerGlyphBuffer(kButtons[i], m_maximized, px, lineScale, ink)
            : glyphBuffer(kButtons[i], lights, px, mark, ink, lineScale);
        wlr_scene_buffer_set_buffer(glyph, buffer);
        if (buffer != nullptr) {
          wlr_buffer_drop(buffer);
        }
      }
      // Light glyphs come in with the hover wash; the others always show.
      wlr_scene_buffer_set_opacity(glyph, lights ? m_alpha * level * m_focusLevel : m_alpha);
      wlr_scene_buffer_set_dest_size(glyph, std::max(1, zoomed(around.width)), std::max(1, zoomed(around.height)));
      wlr_scene_node_set_position(&glyph->node, zoomed(around.x), zoomed(around.y));
    }

    const auto hoveredCell = [&]() -> std::optional<wlr_box> {
      switch (level > 0.0F ? m_shownHover : SsdFramePart::None) {
      case SsdFramePart::Close:
        return m_parts.cells[static_cast<size_t>(TitleBarButton::Close)];
      case SsdFramePart::Maximize:
        return m_maximizeEnabled ? m_parts.cells[static_cast<size_t>(TitleBarButton::Maximize)] : std::nullopt;
      case SsdFramePart::Minimize:
        return m_parts.cells[static_cast<size_t>(TitleBarButton::Minimize)];
      default:
        return std::nullopt;
      }
    }();
    const bool cellShown = style == TitleBarStyle::Windows && hoveredCell.has_value() && m_geometry.titleBarHeight > 0;
    wlr_scene_node_set_enabled(&m_hoverCell->node, cellShown);
    if (cellShown) {
      const int h = m_geometry.titleBarHeight;
      wlr_scene_node_set_position(&m_hoverCell->node, zoomed(hoveredCell->x), zoomed(-h));
      wlr_scene_rect_set_size(
          m_hoverCell, std::max(1, zoomed(hoveredCell->x + hoveredCell->width) - zoomed(hoveredCell->x)),
          std::max(1, zoomed(h))
      );
      // A cell at the bar's end follows the window's top corner there.
      const int radius = zoomed(nestedRadius(m_geometry.cornerRadius, m_geometry.borderInset));
      wlr_scene_rect_set_corner_radii(
          m_hoverCell,
          corner_radii_new(
              hoveredCell->x <= 0 ? radius : 0,
              hoveredCell->x + hoveredCell->width >= m_geometry.contentWidth ? radius : 0, 0, 0
          )
      );
      // Close fills with danger under a white glyph; minimize and maximize with fill_2.
      premultiplied(color, rgba(m_shownHover == SsdFramePart::Close ? tokens.danger : tokens.fill2), m_alpha * level);
      wlr_scene_rect_set_color(m_hoverCell, color);
    }
    m_label.setLevel(m_focusLevel, m_alpha);
    updateBlur();
  }

  void SsdFrame::redraw() {
    const auto& g = m_geometry;
    const int h = g.titleBarHeight;
    const bool available = !g.suppressed && g.contentWidth > 0 && g.contentHeight > 0;
    const bool shown = available && h > 0;
    wlr_scene_node_set_enabled(&m_tree->node, shown);
    wlr_scene_node_set_enabled(&m_gripTree->node, available && m_resizable && !m_preview);
    if (!available) {
      updateBlur();
      return;
    }
    wlr_scene_node_set_position(&m_tree->node, zoomed(g.contentX), zoomed(g.contentY));
    wlr_scene_node_set_position(&m_gripTree->node, zoomed(g.contentX), zoomed(g.contentY));
    const auto place = [&](wlr_scene_rect* rect, const wlr_box& box) {
      wlr_scene_node_set_position(&rect->node, zoomed(box.x), zoomed(box.y));
      wlr_scene_rect_set_size(
          rect, std::max(1, zoomed(box.x + box.width) - zoomed(box.x)),
          std::max(1, zoomed(box.y + box.height) - zoomed(box.y))
      );
      rect->accepts_input = !m_preview;
    };
    const double ui = appearanceSettings().uiScale;
    const int band = g.borderInset + static_cast<int>(std::lround(kSsdResizeBand * ui));
    const std::array<wlr_box, 4> grips{{
        {-band, -h - band, g.contentWidth + 2 * band, band},
        {-band, g.contentHeight, g.contentWidth + 2 * band, band},
        {-band, -h, band, g.contentHeight + h},
        {g.contentWidth, -h, band, g.contentHeight + h},
    }};
    for (size_t i = 0; i < m_grips.size(); ++i) {
      place(m_grips[i], grips[i]);
      wlr_scene_node_set_enabled(&m_grips[i]->node, m_resizable && !m_preview);
    }
    if (!shown) {
      updateBlur();
      return;
    }
    place(m_background, {0, -h, g.contentWidth, h});
    place(m_separator, {0, -1, g.contentWidth, 1});
    const int radius = nestedRadius(g.cornerRadius, g.borderInset);
    wlr_scene_rect_set_corner_radii(m_background, corner_radii_new(zoomed(radius), zoomed(radius), 0, 0));
    const auto& style = appearanceSettings().titleBar;
    m_parts = titleBarLayout(g.contentWidth, h, style.buttonPosition, m_buttons, style.style, ui);
    const TitleBarLayout& parts = m_parts;
    const auto drawButton = [&](wlr_scene_rect* button, const std::optional<wlr_box>& slot) {
      if (!slot) {
        wlr_scene_node_set_enabled(&button->node, false);
        return;
      }
      wlr_box box = *slot;
      box.y -= h;
      place(button, box);
      const int buttonRadius =
          style.buttonCornerRadius >= 0 ? scaledChrome(style.buttonCornerRadius) : g.cornerRadius;
      wlr_scene_rect_set_corner_radius(button, std::min(zoomed(box.width) / 2, zoomed(buttonRadius)));
      wlr_scene_node_set_enabled(&button->node, box.x >= 0 && box.x + box.width <= g.contentWidth);
    };
    drawButton(m_close, parts.button(TitleBarButton::Close));
    drawButton(m_maximize, parts.button(TitleBarButton::Maximize));
    drawButton(m_minimize, parts.button(TitleBarButton::Minimize));
    const Palette tones = palette();
    const TabLabelRequest title{
        .text = m_title, .font = style.font, .maxWidth = parts.title.width, .scale = g.scale, .fontScale = ui
    };
    if (m_label.show(m_tree, *m_labels, title, tones.textUnfocused, tones.text, m_focusLevel)) {
      const int labelX = parts.centredTitle ? parts.title.x + std::max(0, (parts.title.width - m_label.width()) / 2)
                                            : parts.title.x;
      m_label.place(
          zoomed(labelX), zoomed(-h + (h - m_label.height()) / 2), zoomed(m_label.width()), zoomed(m_label.height())
      );
    }
    updateColors();
  }

  bool SsdFrame::contains(const wlr_scene_node* node) const {
    for (const wlr_scene_node* current = node; current != nullptr;
         current = current->parent != nullptr ? &current->parent->node : nullptr) {
      if (current == &m_tree->node || current == &m_gripTree->node)
        return true;
    }
    return false;
  }
  std::optional<wlr_box> SsdFrame::buttonCell(TitleBarButton button) const {
    auto cell = m_parts.cells[static_cast<size_t>(button)];
    if (cell) {
      cell->y -= m_geometry.titleBarHeight;
    }
    return cell;
  }

  SsdFramePoint SsdFrame::pointAt(double x, double y) const {
    if (m_preview || m_geometry.suppressed || (!m_tree->node.enabled && !m_gripTree->node.enabled))
      return {};
    return ssdFramePointAt(
        m_geometry.contentWidth, m_geometry.contentHeight, m_geometry.titleBarHeight, m_geometry.borderInset,
        m_resizable, appearanceSettings().titleBar.buttonPosition, m_buttons, x, y, appearanceSettings().titleBar.style,
        appearanceSettings().uiScale
    );
  }

  void SsdFrame::snapshot(wlr_scene_tree* parent) const {
    if (!m_tree->node.enabled)
      return;
    auto* tree = parent;
    m_blur.copyInto(tree);
    for (const auto* source : {m_background, m_separator, m_hoverCell, m_close, m_maximize, m_minimize}) {
      if (!source->node.enabled)
        continue;
      auto* copy = wlr_scene_rect_create(tree, source->width, source->height, source->color);
      copy->accepts_input = false;
      wlr_scene_rect_set_corner_radii(copy, source->corners);
      wlr_scene_node_set_position(&copy->node, m_tree->node.x + source->node.x, m_tree->node.y + source->node.y);
    }
    const auto copyBuffer = [&](const wlr_scene_buffer* source) {
      if (source == nullptr || source->buffer == nullptr || !source->node.enabled) {
        return;
      }
      auto* copy = wlr_scene_buffer_create(tree, source->buffer);
      copy->point_accepts_input = rejectInput;
      wlr_scene_buffer_set_dest_size(copy, source->dst_width, source->dst_height);
      wlr_scene_buffer_set_opacity(copy, source->opacity);
      wlr_scene_node_set_position(&copy->node, m_tree->node.x + source->node.x, m_tree->node.y + source->node.y);
    };
    for (const auto* label : m_label.nodes()) {
      copyBuffer(label);
    }
    for (const auto* glyph : m_glyphs) {
      copyBuffer(glyph);
    }
  }
  std::unique_ptr<ViewChromeAttachment> SsdFrame::makePreview(wlr_scene_tree* parent) const {
    auto preview = std::make_unique<SsdFrame>(parent, m_labels);
    preview->m_preview = true;
    syncPreview(*preview);
    return preview;
  }
  void SsdFrame::syncPreview(ViewChromeAttachment& preview) const {
    if (auto* frame = dynamic_cast<SsdFrame*>(&preview)) {
      frame->setTitle(m_title);
      frame->setResizable(false);
      frame->setMaximizeEnabled(m_maximizeEnabled);
      frame->setButtons(m_buttons);
      frame->setMaximized(m_maximized);
      frame->setFocusLevel(m_focusLevel);
      frame->setBlurOptions(m_blurOptions);
      frame->reloadConfig();
    }
  }
} // namespace andromeda
