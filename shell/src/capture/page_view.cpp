#include "capture/page_view.h"

#include "core/deferred_call.h"
#include "core/input/cursor_shape.h"
#include "core/input/keybind_matcher.h"
#include "core/log.h"
#include "core/ui_phase.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "render/core/renderer.h"
#include "render/render_context.h"
#include "render/scene/accessible.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "tokens/capture.h"
#include "ui/builders.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/layer_surface.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>

namespace capture {
  namespace {

    constexpr Logger kLog("capture-page");

    int px(float length) { return static_cast<int>(std::lround(length)); }

    int within(int value, int low, int high) { return std::max(low, std::min(value, high)); }

    // Without glass under it a card fills itself.
    void showGlass(LayerSurface& surface, Node& root, Box& fill, float radius, glass::Role role) {
      const glass::Material material = Style::islandGlass();
      const bool tinted = surface.setGlassCard(
          GlassCard{
              .rect = {0.0F, 0.0F, root.width(), root.height()},
              .radius = std::min(radius, root.height() * 0.5F),
              .material = material,
              .node = &root,
              .role = role,
              .shadow = true,
              .inkRoot = &root,
          }
      );
      fill.setFill(tinted ? clearColorSpec() : colorSpecFromRole(materialRole(), material.tint));
      fill.setRadius(std::min(radius, root.height() * 0.5F));
    }

  } // namespace

  PageLayout pageLayout(int screenWidth, int screenHeight, const LogicalRect& area, float bottomTaken, float uiScale) {
    const int edge = px(Tokens::componentCaptureEdge);
    const int lowest =
        screenHeight - (bottomTaken > 0.0F ? px(bottomTaken + Tokens::componentCaptureDockGap * uiScale) : edge);
    const int pad = px(Tokens::componentCapturePagePanelPadding * uiScale);
    const int row = px(Tokens::componentCapturePageRowHeight * uiScale);

    PageLayout layout;
    LogicalRect& panel = layout.panel;
    panel.width = px(Tokens::componentCapturePagePanelWidth * uiScale);
    panel.height = std::min(px(Tokens::componentCapturePagePanelHeight * uiScale), lowest - edge);
    const int gap = px(Tokens::componentCapturePageGap * uiScale);
    const int right = area.x + area.width;
    if (right + gap + panel.width <= screenWidth - edge) {
      panel.x = right + gap;
    } else if (area.x - gap - panel.width >= edge) {
      panel.x = area.x - gap - panel.width;
    } else {
      panel.x = right - pad - panel.width;
    }
    panel.x = within(panel.x, edge, screenWidth - edge - panel.width);
    panel.y = within(area.y + area.height - panel.height, edge, lowest - panel.height);
    layout.image = {
        .x = pad,
        .y = pad,
        .width = panel.width - 2 * pad,
        .height = std::max(1, panel.height - 3 * pad - row),
    };

    LogicalRect& hint = layout.hint;
    hint.width = std::min(px(Tokens::componentCapturePageHintWidth * uiScale), screenWidth - 2 * edge);
    hint.height = px(Tokens::componentCaptureHintHeight * uiScale);
    hint.y = within(
        area.y + area.height - px(Tokens::componentCapturePageHintInset * uiScale) - hint.height, edge,
        lowest - hint.height
    );
    const auto centred = [&](int middle) {
      return within(middle - hint.width / 2, edge, screenWidth - edge - hint.width);
    };
    hint.x = centred(area.x + area.width / 2);
    // A panel inside the area leaves the hint the part beside it.
    if (hint.x < panel.x + panel.width
        && panel.x < hint.x + hint.width
        && hint.y < panel.y + panel.height
        && panel.y < hint.y + hint.height) {
      hint.width = std::max(1, std::min(hint.width, panel.x - 2 * edge));
      hint.x = within(centred((area.x + panel.x) / 2), edge, std::max(edge, panel.x - edge - hint.width));
    }
    return layout;
  }

  PageView::PageView(
      WaylandConnection& wayland, RenderContext& renderContext, wl_output* output, const LogicalRect& area,
      const PageLayout& layout, float uiScale, Callbacks callbacks
  )
      : m_wayland(wayland), m_renderContext(renderContext), m_area(area), m_layout(layout), m_uiScale(uiScale),
        m_callbacks(std::move(callbacks)) {
    constexpr std::uint32_t kAll =
        LayerShellAnchor::Top | LayerShellAnchor::Bottom | LayerShellAnchor::Left | LayerShellAnchor::Right;
    constexpr std::uint32_t kPlaced = LayerShellAnchor::Top | LayerShellAnchor::Left;
    LogicalRect screen{};
    for (const WaylandOutput& entry : m_wayland.outputs()) {
      if (entry.output == output) {
        screen = {.x = 0, .y = 0, .width = entry.effectiveLogicalWidth(), .height = entry.effectiveLogicalHeight()};
      }
    }
    // In this order: the panel and the hint lie over the dim.
    m_dim = open(screen, kAll);
    m_hint = open(m_layout.hint, kPlaced);
    m_panel = open(m_layout.panel, kPlaced);
    m_dim->setPrepareFrameCallback([this](bool, bool) { prepareDim(); });
    m_hint->setPrepareFrameCallback([this](bool, bool) { prepareHint(); });
    m_panel->setPrepareFrameCallback([this](bool, bool) { preparePanel(); });
    m_hint->setAnimationManager(&m_hintAnimations);
    m_panel->setAnimationManager(&m_animations);
    for (LayerSurface* surface : {m_dim.get(), m_hint.get(), m_panel.get()}) {
      if (!surface->initialize(output)) {
        kLog.warn("a surface of the growing page is missing");
        continue;
      }
      surface->setShownInCaptures(false);
    }
    // The pointer and the wheel go to the page; of the hint only its button takes them.
    m_dim->setInputRegion({});
    m_hint->setInputRegion({});
    m_focusConn = m_wayland.keyboardFocusChanged().connect([this](wl_surface* surface, bool entered) {
      if (surface != nullptr && surface == m_panel->wlSurface()) {
        m_focused = entered;
      }
    });
  }

  PageView::~PageView() {
    m_input.setSceneRoot(nullptr);
    m_hintInput.setSceneRoot(nullptr);
    m_animations.cancelAll();
    m_hintAnimations.cancelAll();
  }

  std::unique_ptr<LayerSurface> PageView::open(const LogicalRect& rect, std::uint32_t anchor) {
    const bool placed = (anchor & LayerShellAnchor::Bottom) == 0;
    auto surface = std::make_unique<LayerSurface>(
        m_wayland,
        LayerSurfaceConfig{
            .nameSpace = "andromeda-screenshot-page",
            .layer = LayerShellLayer::Overlay,
            .anchor = anchor,
            .width = placed ? static_cast<std::uint32_t>(rect.width) : 0U,
            .height = placed ? static_cast<std::uint32_t>(rect.height) : 0U,
            .exclusiveZone = -1,
            .marginTop = rect.y,
            .marginLeft = rect.x,
            // The keyboard stays with the page's window until the panel is clicked.
            .keyboard = LayerShellKeyboard::None,
            .defaultWidth = static_cast<std::uint32_t>(rect.width),
            .defaultHeight = static_cast<std::uint32_t>(rect.height),
        }
    );
    surface->setRenderContext(&m_renderContext);
    surface->setAccessibleTitle(i18n::tr("capture.whole-page.title"));
    surface->setConfigureCallback([raw = surface.get()](std::uint32_t, std::uint32_t) { raw->requestLayout(); });
    return surface;
  }

  void PageView::prepareDim() {
    const auto width = static_cast<float>(m_dim->width());
    const auto height = static_cast<float>(m_dim->height());
    if (width <= 0.0F || height <= 0.0F || !m_renderContext.makeCurrent(m_dim->renderTarget())) {
      return;
    }
    UiPhaseScope layoutPhase(UiPhase::Layout);
    if (m_dimRoot == nullptr) {
      m_dimRoot = ui::node({.width = width, .height = height});
      auto dim = std::make_unique<RectNode>();
      RoundedRectStyle style;
      // Over other people's pictures, not over themed surfaces: the same in every theme.
      style.fill = rgbaHex(Tokens::componentCaptureDim);
      style.invertFill = true;
      // The hole is the area: the line is drawn around it.
      style.logicalInset = {
          .left = static_cast<float>(m_area.x),
          .top = static_cast<float>(m_area.y),
          .right = std::max(0.0F, width - static_cast<float>(m_area.x + m_area.width)),
          .bottom = std::max(0.0F, height - static_cast<float>(m_area.y + m_area.height)),
      };
      style.border = rgbaHex(Tokens::componentCaptureLine);
      style.borderWidth = Tokens::componentCaptureOutline;
      style.borderRoundHole = true;
      dim->setStyle(style);
      dim->setPosition(0.0F, 0.0F);
      dim->setSize(width, height);
      m_dimRoot->addChild(std::move(dim));
      m_dim->setSceneRoot(m_dimRoot.get());
    }
    m_dimRoot->setSize(width, height);
  }

  void PageView::preparePanel() {
    const auto width = static_cast<float>(m_panel->width());
    const auto height = static_cast<float>(m_panel->height());
    if (width <= 0.0F || height <= 0.0F || !m_renderContext.makeCurrent(m_panel->renderTarget())) {
      return;
    }
    UiPhaseScope layoutPhase(UiPhase::Layout);
    Renderer& renderer = m_panel->renderTarget().renderer();
    const float s = m_uiScale;
    const auto imageX = static_cast<float>(m_layout.image.x);
    const auto imageY = static_cast<float>(m_layout.image.y);
    const auto imageWidth = static_cast<float>(m_layout.image.width);
    const auto imageHeight = static_cast<float>(m_layout.image.height);
    const float imageRadius = Style::scaledRadius(Tokens::componentCapturePageImageRadius, s);
    const float pad = Tokens::componentCapturePagePanelPadding * s;
    const float rowTop = imageY + imageHeight + pad;
    const float rowHeight = Tokens::componentCapturePageRowHeight * s;
    const float button = Tokens::componentCapturePageButton * s;

    if (m_panelRoot == nullptr) {
      m_panelRoot = ui::node({.width = width, .height = height});
      m_panelRoot->addChild(ui::box({.out = &m_panelFill, .width = width, .height = height}));
      auto well = ui::box({
          .fill = colorSpecFromRole(ColorRole::Fill1),
          .radius = imageRadius,
          .width = imageWidth,
          .height = imageHeight,
      });
      well->setPosition(imageX, imageY);
      m_panelRoot->addChild(std::move(well));
      auto image = ui::image({.out = &m_image, .fit = ImageFit::Stretch, .radius = imageRadius, .visible = false});
      image->setPosition(imageX, imageY);
      m_panelRoot->addChild(std::move(image));
      m_panelRoot->addChild(
          ui::label({
              .out = &m_size,
              .fontSize = Tokens::typeFootnote.size * s,
              .fontFeatures = "tnum",
              .color = colorSpecFromRole(ColorRole::Label1),
              .maxLines = 1,
          })
      );

      const std::string doneLabel = i18n::tr("capture.whole-page.done");
      auto done = ui::button({
          .text = doneLabel,
          .fontSize = Tokens::typeHeadline.size * s,
          .controlHeight = button,
          .variant = ButtonVariant::Primary,
          .minHeight = button,
          .paddingH = Tokens::componentCapturePageButtonPadding * s,
          .radius = Style::scaledRadius(button * 0.5F),
          .height = button,
          .onClick = [this] { act(m_callbacks.done); },
      });
      done->label()->setFontWeight(FontWeight::SemiBold);
      done->setAccessible({.role = AccessibleRole::Button, .name = doneLabel, .actionName = "press"});
      done->layout(renderer);
      const float doneX = width - pad - done->width();
      done->setPosition(doneX, std::round(rowTop + (rowHeight - button) * 0.5F));

      const std::string closeLabel = i18n::tr("capture.whole-page.close");
      auto close = ui::button({
          .glyph = "x",
          .glyphSize = Tokens::sizeSymbolInline * s,
          .controlHeight = button,
          .variant = ButtonVariant::Ghost,
          .tooltip = closeLabel,
          .minWidth = button,
          .minHeight = button,
          .padding = 0.0F,
          .radius = Style::scaledRadius(button * 0.5F),
          .width = button,
          .height = button,
          .onClick = [this] { act(m_callbacks.cancel); },
      });
      close->setAccessible({.role = AccessibleRole::Button, .name = closeLabel, .actionName = "press"});
      close->layout(renderer);
      close->setPosition(
          std::round(doneX - Tokens::spaceP4 * s - button), std::round(rowTop + (rowHeight - button) * 0.5F)
      );
      // In the order they are seen, which is the order Tab takes.
      m_panelRoot->addChild(std::move(close));
      m_panelRoot->addChild(std::move(done));
      m_panelRoot->setAccessible({.role = AccessibleRole::Panel, .name = i18n::tr("capture.whole-page.title")});
      m_panelRoot->setAnimationManager(&m_animations);
      m_input.setSceneRoot(m_panelRoot.get());
      m_input.setCursorShapeCallback([this](std::uint32_t serial, CursorShape shape) {
        m_wayland.setCursorShape(serial, std::to_underlying(shape));
      });
      m_panel->setSceneRoot(m_panelRoot.get());
      m_previewDirty = m_preview.height > 0;
    }

    if (std::exchange(m_previewDirty, false) && m_preview.width > 0 && m_preview.height > 0) {
      const float shown = std::min(
          imageHeight, imageWidth * static_cast<float>(m_preview.height) / static_cast<float>(m_preview.width)
      );
      m_image->setSize(imageWidth, shown);
      m_image->setVisible(true);
      m_image->setSourceRaw(
          renderer, m_preview.rgba.data(), m_preview.rgba.size(), m_preview.width, m_preview.height,
          m_preview.width * 4, PixmapFormat::RGBA
      );
    }
    if (m_width > 0) {
      // Two numbers keep their order in a right-to-left language: an isolate around them.
      m_size->setText(std::format("\u2066{} × {}\u2069", m_width, m_height));
    }
    m_size->layout(renderer);
    m_size->setPosition(
        std::round(pad + Tokens::componentCapturePageRowInset * s),
        std::round(rowTop + (rowHeight - m_size->height()) * 0.5F)
    );
    showGlass(
        *m_panel, *m_panelRoot, *m_panelFill, Style::scaledRadius(Tokens::componentCapturePagePanelRadius, s),
        glass::Role::Panel
    );
  }

  void PageView::prepareHint() {
    const auto width = static_cast<float>(m_hint->width());
    const auto height = static_cast<float>(m_hint->height());
    if (width <= 0.0F || height <= 0.0F || !m_renderContext.makeCurrent(m_hint->renderTarget())) {
      return;
    }
    UiPhaseScope layoutPhase(UiPhase::Layout);
    Renderer& renderer = m_hint->renderTarget().renderer();
    const float s = m_uiScale;
    if (m_hintRoot == nullptr) {
      m_hintRoot = ui::node({.width = width, .height = height});
      m_hintRoot->addChild(ui::box({.out = &m_hintFill, .width = width, .height = height}));
      auto row = ui::row({
          .align = FlexAlign::Center,
          .justify = FlexJustify::Center,
          .gap = Tokens::spaceP8 * s,
          .paddingH = Tokens::spaceP16 * s,
          .width = width,
          .height = height,
      });
      row->addChild(
          ui::glyph({
              .glyph = "andromeda-scroll",
              .glyphSize = Tokens::sizeSymbolInline * s,
              .color = colorSpecFromRole(ColorRole::Label1),
          })
      );
      row->addChild(
          ui::label({
              .out = &m_text,
              .fontSize = Tokens::typeFootnote.size * s,
              .color = colorSpecFromRole(ColorRole::Label1),
              .maxLines = 1,
          })
      );
      const float button = Tokens::componentCapturePageButton * s;
      auto scroll = ui::button({
          .out = &m_button,
          .fontSize = Tokens::typeFootnote.size * s,
          .controlHeight = button,
          .variant = ButtonVariant::Secondary,
          .minHeight = button,
          .paddingH = Tokens::componentCapturePageButtonPadding * s,
          .radius = Style::scaledRadius(button * 0.5F),
          .height = button,
          .onClick = [this] { act(m_callbacks.scroll); },
      });
      scroll->label()->setFontWeight(FontWeight::SemiBold);
      row->addChild(std::move(scroll));
      m_hintRoot->addChild(std::move(row));
      m_hintRoot->setAnimationManager(&m_hintAnimations);
      m_hintInput.setSceneRoot(m_hintRoot.get());
      m_hintInput.setCursorShapeCallback([this](std::uint32_t serial, CursorShape shape) {
        m_wayland.setCursorShape(serial, std::to_underlying(shape));
      });
      m_hint->setSceneRoot(m_hintRoot.get());
    }
    const bool running = m_scrolling == Scrolling::Running;
    const bool hasButton = m_scrolling != Scrolling::Unavailable && m_notice != Notice::Full;
    const char* key = running               ? "capture.whole-page.scrolling"
        : m_scrolling == Scrolling::PageEnd ? "capture.whole-page.page-end"
        : m_notice == Notice::Lost          ? "capture.whole-page.lost"
        : m_notice == Notice::Full          ? "capture.whole-page.full"
                                            : "capture.whole-page.scroll";
    const std::string text = i18n::tr(key);
    float taken = (2.0F * Tokens::spaceP16 + Tokens::spaceP8 + Tokens::sizeSymbolInline) * s;
    m_button->setVisible(hasButton);
    if (hasButton) {
      const std::string label = i18n::tr(running ? "capture.whole-page.stop" : "capture.whole-page.scroll-itself");
      m_button->setText(label);
      m_button->setAccessible({.role = AccessibleRole::Button, .name = label, .actionName = "press"});
      m_button->layout(renderer);
      taken += m_button->width() + Tokens::spaceP8 * s;
    }
    m_text->setMaxWidth(std::max(1.0F, width - taken));
    m_text->setText(text);
    m_hintRoot->setAccessible({.role = AccessibleRole::Panel, .name = text});
    m_hintRoot->layout(renderer);
    m_buttonRect = {};
    if (hasButton) {
      float x = 0.0F;
      float y = 0.0F;
      Node::absolutePosition(m_button, x, y);
      m_buttonRect = {.x = px(x), .y = px(y), .width = px(m_button->width()), .height = px(m_button->height())};
      m_hint->setInputRegion({{m_buttonRect.x, m_buttonRect.y, m_buttonRect.width, m_buttonRect.height}});
      m_buttonRect.x += m_layout.hint.x;
      m_buttonRect.y += m_layout.hint.y;
    } else {
      m_hint->setInputRegion({});
    }
    showGlass(*m_hint, *m_hintRoot, *m_hintFill, Style::scaledRadius(height * 0.5F), glass::Role::Notice);
  }

  void PageView::show(ScreencopyImage preview, int width, int height) {
    m_preview = std::move(preview);
    m_previewDirty = true;
    m_width = width;
    m_height = height;
    m_panel->requestLayout();
  }

  void PageView::setNotice(Notice notice) {
    if (std::exchange(m_notice, notice) != notice) {
      m_hint->requestLayout();
    }
  }

  void PageView::setScrolling(Scrolling scrolling) {
    if (std::exchange(m_scrolling, scrolling) != scrolling) {
      m_hint->requestLayout();
    }
  }

  page_scroller::Point PageView::scrollPoint() const {
    return page_scroller::scrollPoint(m_area, m_layout.panel, m_buttonRect);
  }

  void PageView::act(std::function<void()> action) { DeferredCall::callLaterIfAlive(m_alive, std::move(action)); }

  bool PageView::ownsSurface(const wl_surface* surface) const noexcept {
    return surface != nullptr
        && (surface == m_dim->wlSurface() || surface == m_hint->wlSurface() || surface == m_panel->wlSurface());
  }

  bool PageView::onPointerEvent(const PointerEvent& event) {
    const bool onPanel = event.surface == m_panel.get();
    if (!onPanel && event.surface != m_hint.get()) {
      return false;
    }
    InputDispatcher& input = onPanel ? m_input : m_hintInput;
    const auto sx = static_cast<float>(event.sx);
    const auto sy = static_cast<float>(event.sy);
    switch (event.type) {
    case PointerEvent::Type::Enter:
      // From here a click gives the panel the keyboard.
      if (onPanel) {
        m_panel->setKeyboardInteractivity(LayerShellKeyboard::OnDemand);
      }
      input.pointerEnter(sx, sy, event.serial);
      break;
    case PointerEvent::Type::Leave:
      input.pointerLeave();
      break;
    case PointerEvent::Type::Motion:
      input.pointerMotion(sx, sy, event.serial);
      break;
    case PointerEvent::Type::Button:
      (void)input.pointerButton(sx, sy, event.button, event.pressed, event.serial, event.time, event.touch);
      break;
    case PointerEvent::Type::Axis:
      break;
    }
    const Node* root = onPanel ? m_panelRoot.get() : m_hintRoot.get();
    if (root != nullptr && (root->paintDirty() || root->layoutDirty())) {
      (onPanel ? m_panel : m_hint)->requestRedraw();
    }
    return true;
  }

  bool PageView::onKeyboardEvent(const KeyboardEvent& event) {
    if (!m_focused || !event.pressed) {
      return false;
    }
    if (KeybindMatcher::matches(KeybindAction::Cancel, event.sym, event.modifiers)) {
      act(m_callbacks.cancel);
    } else if (KeybindMatcher::matches(KeybindAction::TabNext, event.sym, event.modifiers)) {
      (void)m_input.cycleTabFocus(false);
    } else if (KeybindMatcher::matches(KeybindAction::TabPrevious, event.sym, event.modifiers)) {
      (void)m_input.cycleTabFocus(true);
    } else if (m_input.focusedArea() != nullptr) {
      m_input.keyEvent(event.sym, event.utf32, event.modifiers, event.pressed, event.preedit);
    } else if (KeybindMatcher::matches(KeybindAction::Validate, event.sym, event.modifiers)) {
      act(m_callbacks.done);
    } else {
      return false;
    }
    m_panel->requestRedraw();
    return true;
  }

} // namespace capture
