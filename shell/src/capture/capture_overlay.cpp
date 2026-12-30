#include "capture/capture_overlay.h"

#include "capture/still_layout.h"
#include "core/deferred_call.h"
#include "core/input/cursor_shape.h"
#include "core/input/key_modifiers.h"
#include "core/input/key_symbols.h"
#include "core/input/keybind_matcher.h"
#include "core/log.h"
#include "core/ui_phase.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "render/animation/animation_manager.h"
#include "render/core/color.h"
#include "render/core/damage_region.h"
#include "render/core/picture_compose.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "render/render_context.h"
#include "render/scene/accessible.h"
#include "render/scene/image_node.h"
#include "render/scene/input_dispatcher.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "tokens/capture.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/layer_surface.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <linux/input-event-codes.h>
#include <numbers>
#include <utility>
#include <wayland-client-core.h>
#include <wayland-client-protocol.h>

namespace capture {
  namespace {

    using capture_selection::Mode;
    using capture_selection::Point;

    constexpr Logger kLog("capture-overlay");

    constexpr std::uint32_t kDoubleClickMs = 400;
    constexpr int kDoubleClickReach = 4;

    struct Box {
      float x = 0.0F;
      float y = 0.0F;
      float width = 0.0F;
      float height = 0.0F;
      bool operator==(const Box&) const = default;
    };

    Box localTo(const LogicalRect& rect, const LogicalRect& screen) {
      return {
          .x = static_cast<float>(rect.x - screen.x),
          .y = static_cast<float>(rect.y - screen.y),
          .width = static_cast<float>(rect.width),
          .height = static_cast<float>(rect.height),
      };
    }

    bool intersects(const LogicalRect& a, const LogicalRect& b) {
      return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height;
    }

    long long sharedArea(const LogicalRect& a, const LogicalRect& b) {
      const int width = std::min(a.x + a.width, b.x + b.width) - std::max(a.x, b.x);
      const int height = std::min(a.y + a.height, b.y + b.height) - std::max(a.y, b.y);
      return width > 0 && height > 0 ? static_cast<long long>(width) * height : 0;
    }

    // Where two dims differ whose holes are `before` and `after`: the frame between what both cover and what both leave,
    // with room for the line and the handles. The parts meet on a grid, so that snapping them to pixels of a fractional
    // scale does not overlap and join them into the whole.
    std::vector<DamageRect> changedBetween(std::optional<Box> before, std::optional<Box> after, float room) {
      if (!before && !after) {
        return {};
      }
      constexpr float kGrid = 8.0F;
      const auto down = [](float v) { return std::floor(v / kGrid) * kGrid; };
      const auto up = [](float v) { return std::ceil(v / kGrid) * kGrid; };
      const Box a = before ? *before : *after;
      const Box b = after ? *after : *before;
      const DamageRect outer{
          .x0 = down(std::min(a.x, b.x) - room),
          .y0 = down(std::min(a.y, b.y) - room),
          .x1 = up(std::max(a.x + a.width, b.x + b.width) + room),
          .y1 = up(std::max(a.y + a.height, b.y + b.height) + room),
      };
      if (!before || !after) {
        return {outer};
      }
      const DamageRect inner{
          .x0 = up(std::max(a.x, b.x) + room),
          .y0 = up(std::max(a.y, b.y) + room),
          .x1 = down(std::min(a.x + a.width, b.x + b.width) - room),
          .y1 = down(std::min(a.y + a.height, b.y + b.height) - room),
      };
      if (inner.empty()) {
        return {outer};
      }
      return {
          {outer.x0, outer.y0, outer.x1, inner.y0},
          {outer.x0, inner.y1, outer.x1, outer.y1},
          {outer.x0, inner.y0, inner.x0, inner.y1},
          {inner.x1, inner.y0, outer.x1, inner.y1},
      };
    }

    RectNode* addRect(Node& parent) {
      auto node = std::make_unique<RectNode>();
      node->setVisible(false);
      return static_cast<RectNode*>(parent.addChild(std::move(node)));
    }

    ImageNode* addImage(Node& parent) {
      auto node = std::make_unique<ImageNode>();
      node->setVisible(false);
      node->setPremultiplied(true);
      return static_cast<ImageNode*>(parent.addChild(std::move(node)));
    }

    void place(Node& node, const Box& box) {
      node.setPosition(box.x, box.y);
      node.setFrameSize(box.width, box.height);
    }

    RoundedRectStyle circle(const Color& fill, float radius, const Color& border = {}, float borderWidth = 0.0F) {
      RoundedRectStyle style;
      style.fill = fill;
      style.radius = radius;
      style.border = border;
      style.borderWidth = borderWidth;
      return style;
    }

    CursorShape resizeShape(capture_selection::Handle handle) {
      using capture_selection::Handle;
      switch (handle) {
      case Handle::Top:
      case Handle::Bottom:
        return CursorShape::NsResize;
      case Handle::Left:
      case Handle::Right:
        return CursorShape::EwResize;
      case Handle::TopLeft:
      case Handle::BottomRight:
        return CursorShape::NwseResize;
      case Handle::TopRight:
      case Handle::BottomLeft:
        return CursorShape::NeswResize;
      }
      return CursorShape::Crosshair;
    }

    Box boxOf(const Node& node) { return {node.x(), node.y(), node.width(), node.height()}; }

    bool covers(const CaptureBar& bar, const Box& box) {
      return std::ranges::any_of(std::array{bar.barRect(), bar.menuRect()}, [&box](const BarRect& r) {
        return box.x < r.x + r.width && r.x < box.x + box.width && box.y < r.y + r.height && r.y < box.y + box.height;
      });
    }

    Box shownBox(const Node& node) { return node.visible() ? boxOf(node) : Box{}; }

    // Without glass under it a card fills itself.
    void showGlass(LayerSurface& surface, const std::vector<GlassCard>& cards) {
      const bool tinted = surface.setGlassCards(cards);
      for (const GlassCard& card : cards) {
        static_cast<Flex*>(card.inkRoot)->setFill(
            tinted ? clearColorSpec() : colorSpecFromRole(materialRole(), card.material.tint)
        );
      }
    }

    Color lineColor() { return rgbaHex(Tokens::componentCaptureLine); }

    // Two numbers keep their order in a right-to-left language: an isolate (U+2066, U+2069) around them.
    std::string leftToRight(const std::string& text) { return "\u2066" + text + "\u2069"; }

    std::unique_ptr<Flex> pill(Label** label, float s) {
      auto row = ui::row({
          .align = FlexAlign::Center,
          .justify = FlexJustify::Center,
          .paddingH = Tokens::componentCapturePillPadding * s,
          .radius = Style::scaledRadius(Tokens::componentCapturePillRadius, s),
          .height = Tokens::componentCapturePillHeight * s,
          .visible = false,
      });
      row->addChild(ui::label({
          .out = label,
          .fontSize = Tokens::typeFootnote.size * s,
          .fontWeight = FontWeight::Medium,
          .fontFeatures = "tnum",
          .color = colorSpecFromRole(ColorRole::Label1),
          .maxLines = 1,
      }));
      return row;
    }

  } // namespace

  struct CaptureOverlay::Screen {
    wl_output* output = nullptr;
    std::string name;
    LogicalRect logical;
    // From the lower end of the screen to the lower edge of the bar.
    float barBottom = 0.0F;
    // Of the held picture, or of the output's mode when there is none.
    HeldView::Screen held;

    // One stretched pixel while it is plain; it gets its memory with the first selection, or once the bar is on screen.
    std::unique_ptr<LayerSurface> picture;
    bool pictureDue = false;
    // The sizes, the loupe and the hint. It gets its memory once the picture and the bar are on screen.
    std::unique_ptr<LayerSurface> hud;
    bool hudDue = false;
    // As wide as the screen and as high as the bar with its menu reaches; null without a bar.
    std::unique_ptr<LayerSurface> barStrip;
    AnimationManager pictureAnimations;
    AnimationManager hudAnimations;
    AnimationManager barAnimations;
    // Of the bar's strip.
    InputDispatcher input;
    std::unique_ptr<Node> pictureRoot;
    std::unique_ptr<Node> hudRoot;
    std::unique_ptr<Node> barRoot;
    // In barRoot: the whole screen, so that the bar and the hud share its coordinates.
    Node* barSpace = nullptr;
    // What the hud and the bar last kept clear of on each other.
    std::array<Box, 2> loupeBoxes{};
    std::array<Box, 2> barBoxes{};

    // The held picture, drawn when the screen under the overlay goes on.
    ImageNode* ground = nullptr;
    ImageNode* covered = nullptr;
    RectNode* dim = nullptr;
    // One for each line of text in the frame; those left over are hidden.
    Node* marks = nullptr;
    RectNode* ring = nullptr;
    // Around the ring of a frame over text.
    RectNode* ringShade = nullptr;
    std::array<RectNode*, 8> handles{};
    // The hole that the dim was drawn with, and its corner radius.
    std::optional<Box> drawnHole;
    float drawnRadius = 0.0F;

    Flex* hint = nullptr;
    Label* hintLabel = nullptr;
    Flex* size = nullptr;
    Label* sizeLabel = nullptr;
    Node* loupe = nullptr;
    ImageNode* loupeImage = nullptr;
    Flex* position = nullptr;
    Label* positionLabel = nullptr;
    bool menuWasOpen = false;
    bool filtered = false;
  };

  CaptureOverlay::CaptureOverlay(
      WaylandConnection& wayland, RenderContext& renderContext, Setup setup, Callbacks callbacks
  )
      : m_wayland(wayland), m_renderContext(renderContext), m_callbacks(std::move(callbacks)),
        m_hasBar(setup.bar), m_takeOnDraw(setup.takeOnDraw), m_uiScale(setup.uiScale),
        m_bottomTaken(std::move(setup.bottomTaken)), m_settings(std::move(setup.settings)), m_text(setup.text),
        m_state{.mode = setup.mode, .selection = {}},
        m_earlierArea(setup.lastArea) {
    rebuildDesktop();

    wl_output* pointed = m_wayland.lastPointerOutput();
    for (const auto& output : m_wayland.outputs()) {
      if (output.output == pointed || m_pointerOutput.empty()) {
        m_pointerOutput = output.connectorName;
      }
    }
    if (m_hasBar) {
      m_barOutput = m_pointerOutput;
      m_bar = std::make_unique<CaptureBar>(CaptureBar::Actions{
          .choose = [this](Mode mode) { choose(mode); },
          .capture = [this] { take(ConfirmAction::None); },
          .change =
              [this](const BarSettings& next) {
                if (m_done) {
                  return;
                }
                const bool preselect = next.sameArea && !m_settings.sameArea && m_earlierArea
                    && m_state.mode == Mode::Area
                    && !capture_selection::areaOf(m_state.selection);
                m_settings = next;
                if (preselect) {
                  (void)feed(capture_selection::Place{*m_earlierArea});
                }
                m_callbacks.change(next);
                refresh();
              },
          .allScreens =
              [this] {
                if (!m_done) {
                  (void)feed(capture_selection::LightAll{});
                }
              },
          .otherFolder =
              [this] {
                if (!m_done) {
                  m_done = true;
                  DeferredCall::callLaterIfAlive(m_alive, [open = m_callbacks.otherFolder] { open(); });
                }
              },
          .relayout = [this] { refresh(); },
      });
    }
    if (m_settings.sameArea && m_earlierArea && m_state.mode == Mode::Area) {
      (void)feed(capture_selection::Place{*m_earlierArea});
    }
    createSurfaces();
  }

  CaptureOverlay::~CaptureOverlay() { destroySurfaces(); }

  void CaptureOverlay::show(HeldView view) {
    m_view = std::move(view);
    std::ranges::stable_sort(m_view.windows, {}, &HeldView::Window::stacking);
    rebuildDesktop();
    m_shown = true;
    for (auto& screen : m_screens) {
      screen->held = heldOf(screen->output);
      if (screen->pictureRoot != nullptr) {
        showGround(*screen);
      }
    }
    if (m_state.mode == Mode::Text) {
      announceText();
    }
    refresh();
    bool waits = false;
    for (auto& screen : m_screens) {
      if (!screen->pictureDue && plain() && screen->picture->showPlain(rgbaHex(Tokens::componentCaptureDim))) {
        waits = true;
      } else {
        givePicture(*screen);
      }
    }
    Screen* withBar = barScreen();
    if (withBar != nullptr && withBar->barStrip != nullptr) {
      if (waits) {
        withBar->barStrip->callOnNextPresent([this] { givePictures(); });
      }
      withBar->barStrip->holdRender(false);
    } else if (waits) {
      givePictures();
    }
  }

  bool CaptureOverlay::plain() const noexcept {
    return !m_view.live && m_state.mode != Mode::Text
        && std::holds_alternative<capture_selection::Nothing>(m_state.selection);
  }

  void CaptureOverlay::givePicture(Screen& screen) {
    if (!std::exchange(screen.pictureDue, true)) {
      screen.picture->setRenderContext(&m_renderContext);
      screen.picture->requestLayout();
    }
    screen.picture->holdRender(false);
  }

  void CaptureOverlay::givePictures() {
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      for (auto& screen : m_screens) {
        givePicture(*screen);
      }
    });
  }

  // A screen's worth of memory takes its time, and nothing on the hud is needed before the first drag.
  void CaptureOverlay::giveHud(Screen& screen) {
    DeferredCall::callLaterIfAlive(m_alive, [this, name = screen.name] {
      const auto found = std::ranges::find(m_screens, name, &Screen::name);
      if (found == m_screens.end() || std::exchange((*found)->hudDue, true)) {
        return;
      }
      (*found)->hud->setRenderContext(&m_renderContext);
      (*found)->hud->requestLayout();
    });
  }

  HeldView::Screen CaptureOverlay::heldOf(wl_output* output) const {
    const auto& outputs = m_wayland.outputs();
    const auto known = std::ranges::find(outputs, output, &WaylandOutput::output);
    if (known == outputs.end()) {
      return {};
    }
    const auto held = std::ranges::find(m_view.screens, known->connectorName, &HeldView::Screen::output);
    if (held != m_view.screens.end()) {
      return *held;
    }
    return {
        .output = known->connectorName,
        .scale = known->configuredScale(),
        .width = known->width,
        .height = known->height,
        .transform = known->effectiveTransform(),
        .texture = {},
    };
  }

  void CaptureOverlay::rebuildDesktop() {
    m_desktop = {};
    for (const auto& output : m_wayland.outputs()) {
      if (output.output == nullptr || !output.hasUsableGeometry()) {
        continue;
      }
      m_desktop.screens.push_back({
          .output = output.connectorName,
          .logical = {
              .x = output.logicalX,
              .y = output.logicalY,
              .width = output.effectiveLogicalWidth(),
              .height = output.effectiveLogicalHeight(),
          },
      });
    }
    for (const HeldView::Window& window : m_view.windows) {
      m_desktop.windows.push_back({.identifier = window.identifier, .box = window.box});
    }
  }

  float CaptureOverlay::takenOf(const Screen& screen) {
    auto known = std::ranges::find(m_taken, screen.name, &Taken::output);
    if (known == m_taken.end()) {
      known = m_taken.insert(known, {.output = screen.name});
    }
    if (known->width != screen.logical.width || known->height != screen.logical.height) {
      known->width = screen.logical.width;
      known->height = screen.logical.height;
      known->bottom = m_bottomTaken ? m_bottomTaken(screen.output) : 0.0F;
    }
    return known->bottom;
  }

  void CaptureOverlay::createSurfaces() {
    for (const auto& output : m_wayland.outputs()) {
      if (output.output == nullptr || !output.hasUsableGeometry()) {
        continue;
      }
      auto screen = std::make_unique<Screen>();
      screen->output = output.output;
      screen->name = output.connectorName;
      screen->logical = {
          .x = output.logicalX,
          .y = output.logicalY,
          .width = output.effectiveLogicalWidth(),
          .height = output.effectiveLogicalHeight(),
      };
      screen->barBottom = barBottom(takenOf(*screen), m_uiScale);
      screen->held = heldOf(output.output);
      m_screens.push_back(std::move(screen));
    }

    if (m_bar != nullptr && barScreen() == nullptr && !m_screens.empty()) {
      m_barOutput = m_screens.front()->name;
    }

    // `height` is from the lower end of the screen; 0 for all of it.
    const auto open = [this](Screen& screen, LayerShellKeyboard keyboard, AnimationManager& animations, int height) {
      constexpr std::uint32_t kStrip = LayerShellAnchor::Bottom | LayerShellAnchor::Left | LayerShellAnchor::Right;
      auto surface = std::make_unique<LayerSurface>(
          m_wayland,
          LayerSurfaceConfig{
              .nameSpace = "andromeda-screenshot-region",
              .layer = LayerShellLayer::Overlay,
              .anchor = height > 0 ? kStrip : kStrip | LayerShellAnchor::Top,
              .height = static_cast<std::uint32_t>(height),
              .exclusiveZone = -1,
              .keyboard = keyboard,
              .defaultWidth = static_cast<std::uint32_t>(screen.logical.width),
              .defaultHeight = static_cast<std::uint32_t>(height > 0 ? height : screen.logical.height),
          }
      );
      surface->setAnimationManager(&animations);
      surface->setAccessibleTitle(i18n::tr("capture.name"));
      surface->setConfigureCallback([raw = surface.get()](std::uint32_t, std::uint32_t) { raw->requestLayout(); });
      return surface;
    };

    // Every picture surface before the first of the others: a still stacks the overlays in the order they were added.
    for (auto& screen : m_screens) {
      screen->picture = open(*screen, LayerShellKeyboard::Exclusive, screen->pictureAnimations, 0);
      screen->pictureDue = m_shown || !plain();
      if (screen->pictureDue) {
        screen->picture->setRenderContext(&m_renderContext);
      }
      screen->picture->holdRender(!m_shown);
      screen->picture->setPrepareFrameCallback([this, raw = screen.get()](bool, bool) { preparePicture(*raw); });
      screen->picture->callOnNextPresent([this, raw = screen.get()] { giveHud(*raw); });
      if (!screen->picture->initialize(screen->output)) {
        kLog.warn("no overlay on {}", screen->name);
        continue;
      }
      screen->picture->reserve(
          static_cast<std::uint32_t>(screen->logical.width), static_cast<std::uint32_t>(screen->logical.height)
      );
    }
    for (auto& screen : m_screens) {
      screen->hud = open(*screen, LayerShellKeyboard::None, screen->hudAnimations, 0);
      screen->hud->setPrepareFrameCallback([this, raw = screen.get()](bool, bool) { prepareHud(*raw); });
      if (!screen->hud->initialize(screen->output)) {
        kLog.warn("no overlay on {}", screen->name);
        continue;
      }
      screen->hud->setInputRegion({});
    }
    for (auto& screen : m_screens) {
      if (m_bar == nullptr) {
        break;
      }
      const int height = std::min(
          static_cast<int>(std::ceil(barReach(m_settings, screen->barBottom, m_uiScale))), screen->logical.height
      );
      screen->barStrip = open(*screen, LayerShellKeyboard::None, screen->barAnimations, height);
      screen->barStrip->setRenderContext(&m_renderContext);
      const bool hasBar = screen->name == m_barOutput;
      screen->barStrip->holdRender(!m_shown || !hasBar);
      screen->barStrip->setPrepareFrameCallback([this, raw = screen.get()](bool, bool) { prepareBar(*raw); });
      if (!screen->barStrip->initialize(screen->output)) {
        kLog.warn("no capture bar on {}", screen->name);
        continue;
      }
      screen->barStrip->setInputRegion({});
      if (hasBar) {
        screen->barStrip->reserve(
            static_cast<std::uint32_t>(screen->logical.width), static_cast<std::uint32_t>(height)
        );
      }
    }
    if (!m_shown) {
      DeferredCall::callLaterIfAlive(m_alive, [this] { takeMemory(); });
    }
  }

  // The first use of a target allocates its pixels: here, while the compositor is at work on the still.
  void CaptureOverlay::takeMemory() {
    wl_display_flush(m_wayland.display());
    for (const auto& screen : m_screens) {
      if (screen->pictureDue) {
        (void)m_renderContext.makeCurrent(screen->picture->renderTarget());
      }
      if (screen->barStrip != nullptr && screen->name == m_barOutput) {
        (void)m_renderContext.makeCurrent(screen->barStrip->renderTarget());
      }
    }
  }

  void CaptureOverlay::destroySurfaces() {
    // The bar's nodes go with their strip; a key can arrive before the next one is built.
    if (m_bar != nullptr) {
      m_bar->detach();
    }
    for (auto& screen : m_screens) {
      screen->input.setSceneRoot(nullptr);
      screen->barAnimations.cancelAll();
      screen->hudAnimations.cancelAll();
      screen->pictureAnimations.cancelAll();
    }
    m_screens.clear();
  }

  std::vector<wl_surface*> CaptureOverlay::surfaces() const {
    std::vector<wl_surface*> surfaces;
    surfaces.reserve(m_screens.size() * 3);
    for (const auto& screen : m_screens) {
      surfaces.push_back(screen->picture->wlSurface());
    }
    for (const auto& screen : m_screens) {
      surfaces.push_back(screen->hud->wlSurface());
    }
    for (const auto& screen : m_screens) {
      if (screen->barStrip != nullptr) {
        surfaces.push_back(screen->barStrip->wlSurface());
      }
    }
    return surfaces;
  }

  bool CaptureOverlay::ownsSurface(const wl_surface* surface) const noexcept {
    return surface != nullptr && std::ranges::any_of(m_screens, [surface](const auto& screen) {
      return screen->picture->wlSurface() == surface || screen->hud->wlSurface() == surface
          || (screen->barStrip != nullptr && screen->barStrip->wlSurface() == surface);
    });
  }

  bool CaptureOverlay::onOutputChange() {
    std::vector<std::pair<std::string, LogicalRect>> now;
    for (const auto& output : m_wayland.outputs()) {
      if (output.output != nullptr && output.hasUsableGeometry()) {
        now.emplace_back(
            output.connectorName,
            LogicalRect{output.logicalX, output.logicalY, output.effectiveLogicalWidth(), output.effectiveLogicalHeight()}
        );
      }
    }
    const bool same = std::ranges::equal(now, m_screens, [](const auto& output, const auto& screen) {
      const LogicalRect& a = output.second;
      const LogicalRect& b = screen->logical;
      return output.first == screen->name && a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
    });
    if (same) {
      return false;
    }
    const auto area = capture_selection::areaOf(m_state.selection);
    destroySurfaces();
    rebuildDesktop();
    m_state.selection = capture_selection::Nothing{};
    m_pressed = false;
    if (m_state.mode == Mode::Text && !m_done) {
      announceText();
    }
    if (area) {
      (void)feed(capture_selection::Place{*area});
    }
    createSurfaces();
    return true;
  }

  CaptureOverlay::Screen* CaptureOverlay::screenOf(const Surface* surface) const noexcept {
    for (const auto& screen : m_screens) {
      if (surface != nullptr
          && (screen->picture.get() == surface || screen->hud.get() == surface || screen->barStrip.get() == surface)) {
        return screen.get();
      }
    }
    return nullptr;
  }

  CaptureOverlay::Screen* CaptureOverlay::barScreen() const noexcept {
    for (const auto& screen : m_screens) {
      if (screen->name == m_barOutput) {
        return screen.get();
      }
    }
    return nullptr;
  }

  const HeldView::Window* CaptureOverlay::heldWindow(const std::string& identifier) const noexcept {
    const auto found = std::ranges::find(m_view.windows, identifier, &HeldView::Window::identifier);
    return found == m_view.windows.end() ? nullptr : &*found;
  }

  // ---- input ----

  capture_selection::Action CaptureOverlay::feed(const capture_selection::Event& event) {
    auto next = capture_selection::transition(m_state, event, m_desktop);
    const bool text = next.state.mode == Mode::Text;
    const bool textChanged = text != (m_state.mode == Mode::Text);
    m_state = std::move(next.state);
    if (const auto* placed = std::get_if<capture_selection::Placed>(&m_state.selection); placed != nullptr && !text) {
      m_sessionArea = placed->area;
    }
    if (textChanged) {
      announceText();
    }
    if (text && m_shown && m_text != nullptr) {
      m_text->follow(capture_selection::areaOf(m_state.selection));
    }
    refresh();
    return next.action;
  }

  void CaptureOverlay::announceText() {
    if (m_shown && m_callbacks.textMode) {
      m_callbacks.textMode(
          m_state.mode == Mode::Text ? m_desktop.screens : std::vector<capture_selection::Screen>{}
      );
    }
  }

  void CaptureOverlay::textChanged() {
    if (m_state.mode == Mode::Text) {
      refresh();
    }
  }

  void CaptureOverlay::refresh() {
    for (auto& screen : m_screens) {
      if (screen->picture == nullptr) {
        continue;
      }
      if (m_shown && !screen->pictureDue && !plain()) {
        givePicture(*screen);
      }
      updatePicture(*screen);
      // These lay text out, so they follow in their next prepare; one that changes nothing draws nothing.
      if (screen->hudDue) {
        screen->hud->requestLayout();
      }
      if (screen->barStrip != nullptr && screen->name == m_barOutput) {
        screen->barStrip->requestLayout();
      }
    }
  }

  void CaptureOverlay::take(ConfirmAction action) {
    if (m_done || capture_selection::dragging(m_state.selection)) {
      return;
    }
    if (m_state.mode == Mode::Text) {
      // Text goes to the clipboard: there is nothing to save.
      if (const auto area = capture_selection::areaOf(m_state.selection); area && action != ConfirmAction::ForceSave) {
        copyText(*area);
      }
      return;
    }
    std::optional<capture_session::Target> target;
    if (m_state.mode == Mode::Area) {
      if (const auto area = capture_selection::areaOf(m_state.selection)) {
        target = capture_session::AreaTarget{*area};
      }
    } else if (m_state.mode == Mode::Page) {
      const auto area = capture_selection::areaOf(m_state.selection);
      if (const auto page = area ? capture_selection::onOneScreen(m_desktop, *area) : std::nullopt) {
        target = capture_session::PageTarget{.output = page->output, .rect = page->rect};
        // The overlay fades out over the live screen, and the page's first picture must not have it.
        for (wl_surface* surface : surfaces()) {
          if (WaylandSurface* shown = WaylandSurface::fromWl(surface)) {
            shown->setShownInCaptures(false);
            wl_surface_commit(surface);
          }
        }
      }
    } else if (const auto* window = std::get_if<capture_selection::LitWindow>(&m_state.selection)) {
      target = capture_session::WindowTarget{window->identifier};
    } else if (const auto* screen = std::get_if<capture_selection::LitScreen>(&m_state.selection)) {
      if (screen->output) {
        target = capture_session::ScreenTarget{*screen->output};
      } else {
        target = capture_session::AllScreensTarget{};
      }
    }
    if (!target) {
      return;
    }
    m_done = true;
    const std::uint8_t delay = m_hasBar && m_state.mode != Mode::Page ? m_settings.timer : std::uint8_t{0};
    // Each answer is a copy: it may destroy the overlay that holds the original.
    DeferredCall::callLaterIfAlive(m_alive, [answer = m_callbacks.take, target = std::move(*target), action, delay] {
      answer(target, action, delay);
    });
  }

  void CaptureOverlay::copyText(const TextTarget& target) {
    m_done = true;
    DeferredCall::callLaterIfAlive(m_alive, [answer = m_callbacks.copyText, target] { answer(target); });
  }

  void CaptureOverlay::cancel(std::optional<LogicalRect> abandoned) {
    if (m_done) {
      return;
    }
    m_done = true;
    DeferredCall::callLaterIfAlive(m_alive, [answer = m_callbacks.cancel, abandoned] { answer(abandoned); });
  }

  void CaptureOverlay::choose(Mode mode) {
    if (m_done || (mode == Mode::Text && m_text == nullptr)) {
      return;
    }
    (void)feed(capture_selection::SetMode{mode});
    // The area that another mode put away comes back; an earlier screenshot's only where the setting asks for it, and
    // never for a page.
    const auto back =
        m_sessionArea ? m_sessionArea : (m_settings.sameArea && mode == Mode::Area ? m_earlierArea : std::nullopt);
    if ((mode == Mode::Area || mode == Mode::Page) && back && !capture_selection::areaOf(m_state.selection)) {
      (void)feed(capture_selection::Place{*back});
    }
    // The screen with the bar is lit at once, so that Capture has something to take.
    if (const Screen* screen = barScreen(); mode == Mode::Screen && screen != nullptr
        && !std::holds_alternative<capture_selection::LitScreen>(m_state.selection)) {
      (void)feed(capture_selection::Motion{
          {screen->logical.x + screen->logical.width * 0.5, screen->logical.y + screen->logical.height * 0.5}
      });
    }
  }

  void CaptureOverlay::applyCursor(std::uint32_t serial) {
    CursorShape shape = CursorShape::Default;
    if (capture_selection::drawsArea(m_state.mode)) {
      shape = CursorShape::Crosshair;
      if (const auto* resizing = std::get_if<capture_selection::Resizing>(&m_state.selection)) {
        shape = resizeShape(resizing->handle);
      } else if (std::holds_alternative<capture_selection::Moving>(m_state.selection)) {
        shape = CursorShape::AllScroll;
      } else if (const auto* placed = std::get_if<capture_selection::Placed>(&m_state.selection)) {
        if (const auto handle = capture_selection::handleAt(placed->area, m_pointer)) {
          shape = resizeShape(*handle);
        } else if (capture_selection::contains(placed->area, m_pointer)) {
          shape = CursorShape::AllScroll;
        }
      }
    }
    m_wayland.setCursorShape(serial, std::to_underlying(shape));
  }

  void CaptureOverlay::press(Screen& screen, const PointerEvent& event) {
    screen.input.setFocus(nullptr);
    if (Screen* bar = barScreen(); bar != nullptr && m_bar != nullptr) {
      bar->input.setFocus(nullptr);
      if (m_bar->menuOpen()) {
        m_bar->closeMenu();
        return;
      }
    }
    const auto area = capture_selection::areaOf(m_state.selection);
    const bool doubleClick = capture_selection::drawsArea(m_state.mode) && area && capture_selection::contains(*area, m_pointer)
        && m_lastPressTime != 0 && event.time - m_lastPressTime <= kDoubleClickMs
        && std::abs(m_pointer.x - m_lastPressAt.x) <= kDoubleClickReach
        && std::abs(m_pointer.y - m_lastPressAt.y) <= kDoubleClickReach;
    m_lastPressTime = event.time;
    m_lastPressAt = m_pointer;
    if (doubleClick) {
      take(ConfirmAction::None);
      return;
    }
    m_pressed = true;
    (void)feed(capture_selection::Press{m_pointer});
    applyCursor(0);
  }

  void CaptureOverlay::release(const PointerEvent& event) {
    if (!m_pressed) {
      return;
    }
    m_pressed = false;
    // A new area only: one that was preselected and is moved or resized waits for Enter.
    const bool drawn = std::holds_alternative<capture_selection::Drawing>(m_state.selection);
    const auto action = feed(capture_selection::Release{m_pointer});
    if (action == capture_selection::Action::Take) {
      take(ConfirmAction::None);
      return;
    }
    if (action == capture_selection::Action::TakePoint && m_text != nullptr && m_text->hasText(m_pointer)) {
      copyText(m_pointer);
      return;
    }
    if (m_takeOnDraw && drawn && capture_selection::areaOf(m_state.selection)) {
      take(ConfirmAction::None);
      return;
    }
    applyCursor(event.serial);
  }

  bool CaptureOverlay::onPointerEvent(const PointerEvent& event) {
    Screen* screen = screenOf(event.surface);
    if (screen == nullptr) {
      return false;
    }
    if (m_done) {
      return true;
    }
    // The overlay is under the pointer as soon as it is shown: the first enter says which screen the pointer is on.
    if (event.type == PointerEvent::Type::Enter && !std::exchange(m_barSettled, true) && screen->name != m_barOutput
        && m_bar != nullptr) {
      moveBar(*screen);
    }
    if (event.type == PointerEvent::Type::Enter && std::exchange(m_pointerOutput, screen->name) != screen->name
        && m_state.mode == Mode::Text) {
      refresh();
    }
    const auto sx = static_cast<float>(event.sx);
    const auto sy = static_cast<float>(event.sy);

    if (event.surface == screen->barStrip.get()) {
      switch (event.type) {
      case PointerEvent::Type::Enter:
        screen->input.pointerEnter(sx, sy, event.serial);
        break;
      case PointerEvent::Type::Leave:
        screen->input.pointerLeave();
        break;
      case PointerEvent::Type::Motion:
        screen->input.pointerMotion(sx, sy, event.serial);
        break;
      case PointerEvent::Type::Button:
        (void)screen->input.pointerButton(
            sx, sy, event.button, event.pressed, event.serial, event.time, event.touch
        );
        break;
      case PointerEvent::Type::Axis:
        break;
      }
      return true;
    }

    const auto at = [&] {
      return Point{screen->logical.x + event.sx, screen->logical.y + event.sy};
    };
    switch (event.type) {
    case PointerEvent::Type::Enter:
    case PointerEvent::Type::Motion:
      m_pointer = at();
      // The pointer rests on the bar's menu or has not moved: nothing is lit anew.
      if (m_bar == nullptr || !m_bar->menuOpen()) {
        (void)feed(capture_selection::Motion{m_pointer});
      }
      applyCursor(event.serial);
      break;
    case PointerEvent::Type::Button:
      if (event.button != BTN_LEFT && !event.touch) {
        break;
      }
      m_pointer = at();
      if (event.pressed) {
        press(*screen, event);
      } else {
        release(event);
      }
      break;
    case PointerEvent::Type::Leave:
    case PointerEvent::Type::Axis:
      break;
    }
    return true;
  }

  // Both strips are made anew: one loses the bar, the other gets it.
  void CaptureOverlay::moveBar(const Screen& to) {
    Screen* from = barScreen();
    m_bar->detach();
    m_barOutput = to.name;
    for (Screen* screen : {from, barScreen()}) {
      if (screen == nullptr || screen->barStrip == nullptr) {
        continue;
      }
      screen->input.setSceneRoot(nullptr);
      screen->barStrip->setSceneRoot(nullptr);
      screen->barAnimations.cancelAll();
      // The surface writes the glass's ink on its nodes whenever the compositor names it: none may outlive them there.
      (void)screen->barStrip->setGlassCards({});
      const bool drawn = screen->barRoot != nullptr;
      screen->barRoot.reset();
      screen->barSpace = nullptr;
      screen->barBoxes = {};
      screen->menuWasOpen = false;
      screen->barStrip->setInputRegion({});
      if (screen->name == m_barOutput) {
        screen->barStrip->holdRender(false);
        screen->barStrip->requestLayout();
      } else if (drawn) {
        // An empty picture takes the place of the one with the bar.
        screen->barRoot = ui::node({
            .width = static_cast<float>(screen->barStrip->width()),
            .height = static_cast<float>(screen->barStrip->height()),
        });
        screen->barStrip->setSceneRoot(screen->barRoot.get());
        screen->barStrip->requestRedraw();
      } else {
        screen->barStrip->holdRender(true);
      }
      if (screen->hudDue) {
        screen->hud->requestLayout();
      }
    }
  }

  void CaptureOverlay::focusBar() {
    Screen* screen = barScreen();
    if (screen != nullptr && screen->input.focusedArea() == nullptr) {
      (void)screen->input.cycleTabFocus(false);
    }
  }

  bool CaptureOverlay::keyInMenu(const KeyboardEvent& event) {
    Screen* screen = barScreen();
    if (screen == nullptr) {
      return false;
    }
    const auto matches = [&](KeybindAction action) {
      return KeybindMatcher::matches(action, event.sym, event.modifiers);
    };
    if (matches(KeybindAction::Cancel)) {
      (void)m_bar->back();
    } else if (matches(KeybindAction::TabNext) || matches(KeybindAction::Down)) {
      (void)screen->input.cycleTabFocusInSubtree(m_bar->focusRoot(), false);
    } else if (matches(KeybindAction::TabPrevious) || matches(KeybindAction::Up)) {
      (void)screen->input.cycleTabFocusInSubtree(m_bar->focusRoot(), true);
    } else {
      screen->input.keyEvent(event.sym, event.utf32, event.modifiers, event.pressed, event.preedit);
    }
    return true;
  }

  // Tab goes along the bar; in window and screen mode it goes through those first.
  void CaptureOverlay::tab(bool reverse) {
    Screen* screen = m_bar != nullptr ? barScreen() : nullptr;
    const bool picks = !capture_selection::drawsArea(m_state.mode);
    if (screen != nullptr) {
      auto* first = screen->input.firstTabFocusUnder(m_bar->focusRoot());
      auto* last = screen->input.lastTabFocusUnder(m_bar->focusRoot());
      auto* focused = screen->input.focusedArea();
      if (focused != nullptr) {
        if (picks && focused == (reverse ? first : last)) {
          screen->input.setFocus(nullptr);
          m_state.selection = capture_selection::Nothing{};
          (void)feed(capture_selection::Cycle{reverse ? -1 : 1});
          return;
        }
        (void)screen->input.cycleTabFocus(reverse);
        return;
      }
      if (!picks) {
        (void)screen->input.cycleTabFocus(reverse);
        return;
      }
    }
    if (!picks) {
      return;
    }
    // The end of the windows or screens: on to the bar.
    const auto before = m_state.selection;
    auto last = capture_selection::transition(
        {.mode = m_state.mode, .selection = capture_selection::Nothing{}},
        capture_selection::Cycle{reverse ? 1 : -1}, m_desktop
    );
    const auto same = [](const capture_selection::Selection& a, const capture_selection::Selection& b) {
      if (const auto* window = std::get_if<capture_selection::LitWindow>(&a)) {
        const auto* other = std::get_if<capture_selection::LitWindow>(&b);
        return other != nullptr && other->identifier == window->identifier;
      }
      const auto* lit = std::get_if<capture_selection::LitScreen>(&a);
      const auto* other = std::get_if<capture_selection::LitScreen>(&b);
      return lit != nullptr && other != nullptr && lit->output == other->output;
    };
    if (screen != nullptr && same(before, last.state.selection)) {
      auto* area = reverse ? screen->input.lastTabFocusUnder(m_bar->focusRoot())
                           : screen->input.firstTabFocusUnder(m_bar->focusRoot());
      screen->input.setKeyboardFocus(area);
      return;
    }
    (void)feed(capture_selection::Cycle{reverse ? -1 : 1});
  }

  bool CaptureOverlay::onKeyboardEvent(const KeyboardEvent& event) {
    if (!event.pressed || m_done) {
      return false;
    }
    if (m_bar != nullptr && m_bar->menuOpen()) {
      return keyInMenu(event);
    }
    const auto matches = [&](KeybindAction action) {
      return KeybindMatcher::matches(action, event.sym, event.modifiers);
    };
    Screen* barOn = m_bar != nullptr ? barScreen() : nullptr;
    const bool focused = barOn != nullptr && barOn->input.focusedArea() != nullptr;

    if (matches(KeybindAction::Cancel)) {
      const auto abandoned = m_state.mode == Mode::Text || m_state.mode == Mode::Page
          ? std::nullopt
          : capture_selection::areaOf(m_state.selection);
      m_pressed = false;
      if (feed(capture_selection::Escape{}) == capture_selection::Action::Close) {
        cancel(abandoned);
      }
    } else if (matches(KeybindAction::TabNext) || matches(KeybindAction::TabPrevious)) {
      tab(matches(KeybindAction::TabPrevious));
    } else if (focused && (matches(KeybindAction::Validate) || KeySymbol::isSpace(event.sym))) {
      barOn->input.keyEvent(event.sym, event.utf32, event.modifiers, event.pressed, event.preedit);
    } else if (matches(KeybindAction::Validate)) {
      take(ConfirmAction::None);
    } else if (matches(KeybindAction::Copy)) {
      take(ConfirmAction::ForceClipboard);
    } else if (matches(KeybindAction::Save)) {
      take(ConfirmAction::ForceSave);
    } else if (matches(KeybindAction::SelectAll)) {
      (void)feed(capture_selection::Place{capture_selection::bounds(m_desktop)});
    } else if (KeySymbol::isLeft(event.sym) || KeySymbol::isRight(event.sym) || KeySymbol::isUp(event.sym)
               || KeySymbol::isDown(event.sym)) {
      if (focused) {
        barOn->input.setFocus(nullptr);
      }
      const int dx = KeySymbol::isLeft(event.sym) ? -1 : (KeySymbol::isRight(event.sym) ? 1 : 0);
      const int dy = KeySymbol::isUp(event.sym) ? -1 : (KeySymbol::isDown(event.sym) ? 1 : 0);
      if (capture_selection::drawsArea(m_state.mode)) {
        const int step = (event.modifiers & KeyMod::Shift) != 0 ? 10 : 1;
        (void)feed(capture_selection::Nudge{
            .dx = dx * step, .dy = dy * step, .resize = (event.modifiers & KeyMod::Ctrl) != 0
        });
      } else {
        (void)feed(capture_selection::Cycle{dx + dy});
      }
    } else if (m_hasBar && (event.modifiers & (KeyMod::Ctrl | KeyMod::Alt | KeyMod::Super)) == 0) {
      if (event.utf32 == U'a' || event.utf32 == U'A') {
        choose(Mode::Area);
      } else if (!m_view.windows.empty() && (event.utf32 == U'w' || event.utf32 == U'W')) {
        choose(Mode::Window);
      } else if (event.utf32 == U's' || event.utf32 == U'S') {
        choose(Mode::Screen);
      } else if (event.utf32 == U't' || event.utf32 == U'T') {
        choose(Mode::Text);
      }
    }
    return true;
  }

  // ---- drawing ----

  void CaptureOverlay::preparePicture(Screen& screen) {
    const auto width = static_cast<float>(screen.picture->width());
    const auto height = static_cast<float>(screen.picture->height());
    if (!screen.pictureDue || width <= 0.0F || height <= 0.0F) {
      return;
    }
    if (screen.pictureRoot != nullptr && screen.pictureRoot->width() == width && screen.pictureRoot->height() == height) {
      return;
    }
    // An overlay that cannot draw would be invisible and still take every click.
    if (!m_renderContext.makeCurrent(screen.picture->renderTarget())) {
      failToDraw();
      return;
    }
    UiPhaseScope layoutPhase(UiPhase::Layout);
    screen.pictureRoot = ui::node({.width = width, .height = height});
    screen.ground = addImage(*screen.pictureRoot);
    showGround(screen);
    screen.covered = addImage(*screen.pictureRoot);
    screen.dim = addRect(*screen.pictureRoot);
    screen.marks = screen.pictureRoot->addChild(ui::node({.width = width, .height = height}));
    screen.ring = addRect(*screen.pictureRoot);
    screen.ringShade = addRect(*screen.pictureRoot);
    for (RectNode*& handle : screen.handles) {
      handle = addRect(*screen.pictureRoot);
    }
    screen.drawnHole.reset();
    screen.drawnRadius = 0.0F;
    updatePicture(screen);
    screen.picture->setSceneRoot(screen.pictureRoot.get());
  }

  void CaptureOverlay::showGround(Screen& screen) {
    if (!m_view.live || !std::ranges::contains(m_view.screens, screen.name, &HeldView::Screen::output)) {
      return;
    }
    // Without its ground the overlay would show another picture than the one that is saved.
    if (screen.held.texture.value() == 0) {
      failToDraw();
      return;
    }
    screen.ground->setTextureId(screen.held.texture);
    place(*screen.ground, {0.0F, 0.0F, screen.pictureRoot->width(), screen.pictureRoot->height()});
    screen.ground->setVisible(true);
  }

  void CaptureOverlay::failToDraw() {
    if (std::exchange(m_failed, true)) {
      return;
    }
    m_done = true;
    DeferredCall::callLaterIfAlive(m_alive, [answer = m_callbacks.failure] {
      answer(i18n::tr("bar.screenshot.overlay-alloc-failed"));
    });
  }

  void CaptureOverlay::updatePicture(Screen& screen) {
    if (screen.pictureRoot == nullptr) {
      return;
    }
    const float width = screen.pictureRoot->width();
    const float height = screen.pictureRoot->height();
    const float s = m_uiScale;

    std::optional<Box> hole;
    std::optional<Box> handles;
    float radius = 0.0F;
    bool ringed = false;
    const bool text = m_state.mode == Mode::Text;
    const HeldView::Window* covered = nullptr;
    Box coveredBox;
    std::string name = i18n::tr("capture.name");

    if (const auto area = capture_selection::areaOf(m_state.selection)) {
      if (area->width > 0 && area->height > 0) {
        if (intersects(*area, screen.logical)) {
          hole = localTo(*area, screen.logical);
        }
        // An area that is taken as soon as it is drawn has nothing to adjust.
        if (!(m_takeOnDraw || text) || !std::holds_alternative<capture_selection::Drawing>(m_state.selection)) {
          handles = localTo(*area, screen.logical);
        }
        if (text) {
          radius = Style::scaledRadius(Tokens::radiusR4, s);
        }
        name = text ? hintText() : i18n::tr("capture.selection.area", "size", sizeText(*area));
      }
    } else if (const auto* lit = std::get_if<capture_selection::LitWindow>(&m_state.selection)) {
      const HeldView::Window* window = heldWindow(lit->identifier);
      if (window != nullptr && intersects(window->box, screen.logical)) {
        hole = localTo(window->box, screen.logical);
        radius = static_cast<float>(window->cornerRadius);
        // Another window over it: the held picture of the window itself goes on top of the screen's.
        const auto above = std::ranges::subrange(m_view.windows.begin() + (window - m_view.windows.data()) + 1,
                                                 m_view.windows.end());
        if (window->texture.value() != 0 && std::ranges::any_of(above, [window](const HeldView::Window& other) {
              return intersects(other.box, window->box);
            })) {
          covered = window;
          coveredBox = *hole;
        }
      }
      name = i18n::tr("capture.selection.window", "size", window != nullptr ? sizeText(window->box) : std::string{});
    } else if (const auto* whole = std::get_if<capture_selection::LitScreen>(&m_state.selection)) {
      if (!whole->output || *whole->output == screen.name) {
        hole = Box{0.0F, 0.0F, width, height};
        ringed = true;
      }
      name = whole->output ? i18n::tr("capture.selection.screen", "screen", *whole->output)
                           : i18n::tr("capture.all-screens");
    }
    screen.pictureRoot->setAccessible({.role = AccessibleRole::Panel, .name = name});

    screen.covered->setVisible(covered != nullptr);
    if (covered != nullptr) {
      screen.covered->setTextureId(covered->texture);
      screen.covered->setRadius(radius);
      place(*screen.covered, coveredBox);
    }

    RoundedRectStyle style;
    // Over the held picture, not over themed surfaces: the same in every theme.
    style.fill = rgbaHex(Tokens::componentCaptureDim);
    Box node{0.0F, 0.0F, width, height};
    if (hole) {
      // Round corners must not be cut at the edge of the screen: the dim then reaches past it.
      if (radius > 0.0F) {
        const float left = std::min(0.0F, hole->x - 1.0F);
        const float top = std::min(0.0F, hole->y - 1.0F);
        node = {
            left, top, std::max(width, hole->x + hole->width + 1.0F) - left,
            std::max(height, hole->y + hole->height + 1.0F) - top
        };
      }
      style.invertFill = true;
      style.logicalInset = {
          .left = std::max(0.0F, hole->x - node.x),
          .top = std::max(0.0F, hole->y - node.y),
          .right = std::max(0.0F, node.x + node.width - hole->x - hole->width),
          .bottom = std::max(0.0F, node.y + node.height - hole->y - hole->height),
      };
      style.radius = radius;
      // The line around text lies outside the frame, in `ring`: it must not cover a letter at the edge.
      style.border = lineColor();
      style.borderWidth = text ? 0.0F : Tokens::componentCaptureOutline;
      style.borderRoundHole = !text;
    }
    const bool samePlace = screen.dim->visible() && screen.dim->x() == node.x && screen.dim->y() == node.y
        && screen.dim->width() == node.width && screen.dim->height() == node.height;
    screen.dim->setVisible(true);
    place(*screen.dim, node);
    // The corners of a frame over text are smaller than the room that changedBetween() leaves around its edges.
    const bool smallCorners = radius == 0.0F || (text && node.x == 0.0F && node.y == 0.0F);
    if (samePlace && smallCorners && radius == screen.drawnRadius) {
      // Negative insets are clamped, so the hole is compared as the screen shows it.
      const auto changed = changedBetween(screen.drawnHole, hole, (Tokens::componentCaptureHandle + 4.0F) * s);
      screen.dim->setStyle(style, changed);
    } else {
      screen.dim->setStyle(style);
    }
    screen.drawnHole = hole;
    screen.drawnRadius = radius;

    const bool framed = text && hole.has_value();
    screen.ring->setVisible(ringed || framed);
    screen.ringShade->setVisible(framed);
    if (framed) {
      const auto around = [&](RectNode& ring, float reach, float line, const Color& color) {
        place(ring, {hole->x - reach, hole->y - reach, hole->width + 2.0F * reach, hole->height + 2.0F * reach});
        ring.setStyle(circle(clearColor(), radius + reach, color, line));
      };
      const float line = Tokens::componentCaptureTextFrame * s;
      const float shade = Tokens::componentCaptureOutline * s;
      around(*screen.ring, line, line, lineColor());
      around(*screen.ringShade, line + shade, shade, rgbaHex(Tokens::componentCaptureLineShade));
    } else if (ringed) {
      place(*screen.ring, {0.0F, 0.0F, width, height});
      screen.ring->setStyle(circle(clearColor(), 0.0F, lineColor(), Tokens::componentCaptureScreenRing * s));
    }
    updateMarks(screen);

    for (std::size_t i = 0; i < screen.handles.size(); ++i) {
      RectNode& handle = *screen.handles[i];
      handle.setVisible(handles.has_value());
      if (!handles) {
        continue;
      }
      // Clockwise from the top left corner, as capture_selection::Handle.
      constexpr std::array<std::pair<float, float>, 8> kAt{
          {{0.0F, 0.0F}, {0.5F, 0.0F}, {1.0F, 0.0F}, {1.0F, 0.5F},
           {1.0F, 1.0F}, {0.5F, 1.0F}, {0.0F, 1.0F}, {0.0F, 0.5F}}
      };
      const float size = Tokens::componentCaptureHandle * s;
      place(
          handle,
          {std::round(handles->x + handles->width * kAt[i].first - size * 0.5F),
           std::round(handles->y + handles->height * kAt[i].second - size * 0.5F), size, size}
      );
      handle.setStyle(circle(
          lineColor(), size * 0.5F, rgbaHex(Tokens::componentCaptureLineShade), Tokens::componentCaptureOutline
      ));
    }
  }

  void CaptureOverlay::updateMarks(Screen& screen) {
    std::vector<picture_text::Quad> quads;
    const auto area = capture_selection::areaOf(m_state.selection);
    if (m_state.mode == Mode::Text && m_text != nullptr && area) {
      quads = m_text->marks(screen.name, *area);
    }
    while (screen.marks->children().size() < quads.size()) {
      (void)addRect(*screen.marks);
    }
    const RoundedRectStyle style =
        circle(colorForRole(ColorRole::Accent, Tokens::componentCaptureTextMark), Style::scaledRadius(Tokens::radiusR4, m_uiScale));
    for (std::size_t i = 0; i < screen.marks->children().size(); ++i) {
      auto& mark = static_cast<RectNode&>(*screen.marks->children()[i]);
      mark.setVisible(i < quads.size());
      if (i >= quads.size()) {
        continue;
      }
      const picture_text::Turned box = picture_text::turned(quads[i], 1.0F);
      place(mark, {box.x, box.y, box.width, box.height});
      mark.setRotation(box.radians);
      mark.setStyle(style);
    }
  }

  void CaptureOverlay::prepareHud(Screen& screen) {
    const auto width = static_cast<float>(screen.hud->width());
    const auto height = static_cast<float>(screen.hud->height());
    if (!screen.hudDue || width <= 0.0F || height <= 0.0F || m_failed
        || !m_renderContext.makeCurrent(screen.hud->renderTarget())) {
      return;
    }
    Renderer& renderer = screen.hud->renderTarget().renderer();
    UiPhaseScope layoutPhase(UiPhase::Layout);
    const bool build = screen.hudRoot == nullptr || screen.hudRoot->width() != width
        || screen.hudRoot->height() != height;
    if (build) {
      buildHud(screen);
    }
    // The bar keeps clear of the loupe, and the hint and the size of the bar.
    updateLoupe(screen, renderer);
    const std::array<Box, 2> loupe{shownBox(*screen.loupe), shownBox(*screen.position)};
    if (std::exchange(screen.loupeBoxes, loupe) != loupe && m_bar != nullptr && screen.name == m_barOutput) {
      screen.barStrip->requestLayout();
    }
    updateHint(screen, renderer);
    updateSizePill(screen, renderer);
    hudGlass(screen);
    if (build) {
      screen.hud->setSceneRoot(screen.hudRoot.get());
    }
  }

  void CaptureOverlay::prepareBar(Screen& screen) {
    const auto width = static_cast<float>(screen.barStrip->width());
    const auto height = static_cast<float>(screen.barStrip->height());
    if (width <= 0.0F || height <= 0.0F || m_failed || screen.name != m_barOutput
        || !m_renderContext.makeCurrent(screen.barStrip->renderTarget())) {
      return;
    }
    UiPhaseScope layoutPhase(UiPhase::Layout);
    const bool build = screen.barRoot == nullptr || screen.barRoot->width() != width
        || screen.barRoot->height() != height;
    if (build) {
      screen.input.setSceneRoot(nullptr);
      m_bar->detach();
      screen.barRoot = ui::node({.width = width, .height = height});
      screen.barRoot->setAnimationManager(&screen.barAnimations);
      screen.input.setCursorShapeCallback([this](std::uint32_t serial, CursorShape shape) {
        m_wayland.setCursorShape(serial, std::to_underlying(shape));
      });
      const auto tall = static_cast<float>(screen.logical.height);
      screen.barSpace = screen.barRoot->addChild(ui::node({.width = width, .height = tall}));
      screen.barSpace->setPosition(0.0F, height - tall);
      m_bar->attach(*screen.barSpace, m_uiScale);
    }
    updateBar(screen, screen.barStrip->renderTarget().renderer());
    barGlass(screen);
    if (build) {
      screen.barStrip->setSceneRoot(screen.barRoot.get());
      screen.input.setSceneRoot(screen.barRoot.get());
    }
    const auto boxOfRect = [](const BarRect& rect) { return Box{rect.x, rect.y, rect.width, rect.height}; };
    const std::array<Box, 2> bar{boxOfRect(m_bar->barRect()), boxOfRect(m_bar->menuRect())};
    if (std::exchange(screen.barBoxes, bar) != bar && screen.hudDue) {
      screen.hud->requestLayout();
    }
  }

  void CaptureOverlay::buildHud(Screen& screen) {
    const float s = m_uiScale;
    screen.hudRoot = ui::node({
        .width = static_cast<float>(screen.hud->width()),
        .height = static_cast<float>(screen.hud->height()),
    });
    screen.hudRoot->setAnimationManager(&screen.hudAnimations);

    screen.size = static_cast<Flex*>(screen.hudRoot->addChild(pill(&screen.sizeLabel, s)));

    const auto words = [s](std::string text, Label** out) {
      return ui::label({
          .out = out,
          .text = std::move(text),
          .fontSize = Tokens::typeHeadline.size * s,
          .fontWeight = FontWeight::Medium,
          .fontFeatures = "tnum",
          .color = colorSpecFromRole(ColorRole::Label1),
          .maxLines = 1,
      });
    };
    auto hint = ui::row({
        .align = FlexAlign::Center,
        .gap = Tokens::spaceP8 * s,
        .paddingH = Tokens::spaceP16 * s,
        .radius = Style::scaledRadius(Tokens::componentCaptureHintHeight * 0.5F * s),
        .height = Tokens::componentCaptureHintHeight * s,
        .visible = false,
    });
    hint->addChild(ui::glyph({
        .glyph = "text-recognition",
        .glyphSize = Tokens::sizeSymbol * s,
        .color = colorSpecFromRole(ColorRole::Label1),
    }));
    hint->addChild(words({}, &screen.hintLabel));
    // Two gaps apart: what is there, then how to leave.
    hint->addChild(ui::node({.width = 0.0F, .height = 1.0F}));
    hint->addChild(ui::keycap({.text = "Esc", .scale = s}));
    hint->addChild(words(i18n::tr("common.actions.cancel"), nullptr));
    screen.hint = static_cast<Flex*>(screen.hudRoot->addChild(std::move(hint)));

    // The white ring lies around the circle, so the node is that much larger than it.
    const float side = Tokens::componentCaptureLoupe * s;
    const float ring = Tokens::componentCaptureLoupeRim * s;
    const float outside = side + 2.0F * ring;
    auto loupe = ui::node({.width = outside, .height = outside, .visible = false});
    screen.loupe = loupe.get();
    RectNode* shadow = addRect(*loupe);
    shadow->setVisible(true);
    const Tokens::Elevation& lift = Tokens::elevationE3;
    RoundedRectStyle shade = circle(rgba(0.0F, 0.0F, 0.0F, lift.contactDark), outside * 0.5F);
    setDropShadow(shade, lift.contactBlur * s, lift.contactY * s);
    place(*shadow, {0.0F, lift.contactY * s, outside, outside});
    shadow->setStyle(shade);
    RectNode* backing = addRect(*loupe);
    backing->setVisible(true);
    place(*backing, {ring, ring, side, side});
    backing->setStyle(circle(rgbaHex(Tokens::componentCaptureLoupeGround), side * 0.5F));
    screen.loupeImage = addImage(*loupe);
    place(*screen.loupeImage, {ring, ring, side, side});
    screen.loupeImage->setRadius(side * 0.5F);
    RectNode* rim = addRect(*loupe);
    rim->setVisible(true);
    place(*rim, {0.0F, 0.0F, outside, outside});
    rim->setStyle(circle(clearColor(), outside * 0.5F, lineColor(), ring));
    // The pixel under the pointer: one picture pixel, edged in black and white to show on any colour.
    const float pixel = Tokens::componentCaptureLoupeZoom * s;
    const float corner = (outside - pixel) * 0.5F;
    // Each stroke lies outside the one that it goes around.
    const float white = Tokens::componentCapturePixelFrame;
    const float black = white + Tokens::componentCaptureOutline;
    RectNode* outer = addRect(*loupe);
    outer->setVisible(true);
    place(*outer, {corner - black, corner - black, pixel + 2.0F * black, pixel + 2.0F * black});
    outer->setStyle(circle(
        clearColor(), 0.0F, rgbaHex(Tokens::componentCapturePixelShade), Tokens::componentCaptureOutline
    ));
    RectNode* frame = addRect(*loupe);
    frame->setVisible(true);
    place(*frame, {corner - white, corner - white, pixel + 2.0F * white, pixel + 2.0F * white});
    frame->setStyle(circle(clearColor(), 0.0F, lineColor(), white));
    screen.hudRoot->addChild(std::move(loupe));

    screen.position = static_cast<Flex*>(screen.hudRoot->addChild(pill(&screen.positionLabel, s)));
    screen.filtered = false;
  }

  const CaptureOverlay::Screen* CaptureOverlay::sizePillScreen(const LogicalRect& area) const noexcept {
    const Point under{area.x + area.width * 0.5, area.y + area.height - 1.0};
    const Screen* best = nullptr;
    long long most = 0;
    for (const auto& screen : m_screens) {
      if (capture_selection::contains(screen->logical, under)) {
        return screen.get();
      }
      if (const long long shared = sharedArea(area, screen->logical); shared > most) {
        most = shared;
        best = screen.get();
      }
    }
    return best;
  }

  // The size of the picture that the area gives, in its own pixels.
  std::string CaptureOverlay::sizeText(const LogicalRect& area) const {
    Scene scene;
    for (const auto& screen : m_screens) {
      scene.screens.push_back({
          .name = screen->name,
          .logical = screen->logical,
          .scale = screen->held.scale,
          .source = scene.sources.size(),
      });
      scene.sources.push_back({
          .width = screen->held.width,
          .height = screen->held.height,
          .transform = screen->held.transform,
      });
    }
    const auto planned = planPictures(scene, capture_session::AreaTarget{area});
    const int width = planned && !planned->empty() ? planned->front().layout.width : area.width;
    const int height = planned && !planned->empty() ? planned->front().layout.height : area.height;
    return leftToRight(std::to_string(width) + " × " + std::to_string(height));
  }

  std::string CaptureOverlay::hintText() const {
    const auto area = capture_selection::areaOf(m_state.selection);
    if (m_text == nullptr || !area) {
      return i18n::tr("capture.text-frame.draw");
    }
    const ScreenText::Summary found = m_text->summary(*area);
    if (found.lines > 0) {
      return i18n::trp("capture.text-frame.lines", static_cast<long>(found.lines));
    }
    return i18n::tr(found.looking ? "capture.text-frame.looking" : "capture.text-frame.none");
  }

  void CaptureOverlay::updateHint(Screen& screen, Renderer& renderer) {
    const bool shown = m_state.mode == Mode::Text && screen.name == m_pointerOutput;
    screen.hint->setVisible(shown);
    if (!shown) {
      return;
    }
    const float s = m_uiScale;
    screen.hintLabel->setText(hintText());
    screen.hint->layout(renderer);
    float bottom = screen.hudRoot->height()
        - (takenOf(screen) > 0.0F ? screen.barBottom : Tokens::componentCaptureHintBottom * s);
    if (m_bar != nullptr && screen.name == m_barOutput) {
      bottom = m_bar->barRect().y - Tokens::componentCapturePillGap * s;
    }
    const Box box{
        std::round((screen.hudRoot->width() - screen.hint->width()) * 0.5F),
        std::round(bottom - screen.hint->height()), screen.hint->width(), screen.hint->height()
    };
    screen.hint->setPosition(box.x, box.y);
    // It steps aside for a frame that reaches it, and for the open menu.
    bool covered = m_bar != nullptr && screen.name == m_barOutput && covers(*m_bar, box);
    if (const auto area = capture_selection::areaOf(m_state.selection)) {
      const Box frame = localTo(*area, screen.logical);
      covered = covered
          || (box.x < frame.x + frame.width && frame.x < box.x + box.width && box.y < frame.y + frame.height
              && frame.y < box.y + box.height);
    }
    screen.hint->setVisible(!covered);
  }

  void CaptureOverlay::updateSizePill(Screen& screen, Renderer& renderer) {
    const auto area = capture_selection::areaOf(m_state.selection);
    const bool shown = m_state.mode != Mode::Text && area && area->width > 0 && area->height > 0 && sizePillScreen(*area) == &screen;
    screen.size->setVisible(shown);
    if (!shown) {
      return;
    }
    const float s = m_uiScale;
    screen.sizeLabel->setText(sizeText(*area));
    screen.size->layout(renderer);
    const float width = screen.hudRoot->width();
    const float height = screen.hudRoot->height();
    const Box box = localTo(*area, screen.logical);
    // The pill may come closer to a side than the loupe: half as close.
    const float edge = Tokens::componentCaptureEdge * 0.5F;
    const float gap = Tokens::componentCapturePillGap * s;
    const float x = std::clamp(
        box.x + (box.width - screen.size->width()) * 0.5F, edge, std::max(edge, width - screen.size->width() - edge)
    );
    const float tall = screen.size->height();
    // Below the area; else inside it above its lower edge; else above it: the first that is on the screen and clear of
    // the bar and its menu.
    const std::array<float, 3> places{
        box.y + box.height + gap,
        std::min(box.y + box.height, height) - gap - tall,
        box.y - gap - tall,
    };
    for (const float y : places) {
      const Box at{std::round(x), std::round(y), screen.size->width(), tall};
      const bool onScreen = at.y >= edge && at.y + tall <= height - edge;
      if (onScreen && (m_bar == nullptr || screen.name != m_barOutput || !covers(*m_bar, at))) {
        screen.size->setPosition(at.x, at.y);
        return;
      }
    }
    screen.size->setVisible(false);
  }

  void CaptureOverlay::updateLoupe(Screen& screen, Renderer& renderer) {
    // A frame over text needs no exact pixel.
    const auto at = m_state.mode == Mode::Text ? std::nullopt : capture_selection::draggedPoint(m_state.selection);
    const auto holds = [&](const LogicalRect& r) {
      return at->x >= r.x && at->y >= r.y && at->x <= r.x + r.width && at->y <= r.y + r.height;
    };
    const Screen* owner = nullptr;
    if (at) {
      for (const auto& other : m_screens) {
        if (owner == nullptr && capture_selection::contains(other->logical, *at)) {
          owner = other.get();
        }
      }
      for (const auto& other : m_screens) {
        if (owner == nullptr && holds(other->logical)) {
          owner = other.get();
        }
      }
    }
    const bool shown = owner == &screen;
    const bool picture = shown && screen.held.texture.value() != 0;
    screen.loupe->setVisible(picture);
    screen.position->setVisible(shown);
    if (!shown) {
      return;
    }

    const HeldView::Screen& held = screen.held;
    const bool turned = (held.transform & 1) != 0;
    const int uprightWidth = turned ? held.height : held.width;
    const int uprightHeight = turned ? held.width : held.height;
    const Point local{at->x - screen.logical.x, at->y - screen.logical.y};
    const int pixelX = std::clamp(static_cast<int>(local.x * held.scale), 0, std::max(0, uprightWidth - 1));
    const int pixelY = std::clamp(static_cast<int>(local.y * held.scale), 0, std::max(0, uprightHeight - 1));

    if (picture && uprightWidth > 0 && uprightHeight > 0) {
      if (!std::exchange(screen.filtered, true)) {
        m_renderContext.textureManager().setFilter(held.texture, TextureFilter::Nearest);
      }
      // Half as many picture pixels either side of the middle of the one under the pointer as the circle shows.
      const double reach = Tokens::componentCaptureLoupe / Tokens::componentCaptureLoupeZoom * 0.5;
      const double u0 = (pixelX + 0.5 - reach) / uprightWidth;
      const double u1 = (pixelX + 0.5 + reach) / uprightWidth;
      const double v0 = (pixelY + 0.5 - reach) / uprightHeight;
      const double v1 = (pixelY + 0.5 + reach) / uprightHeight;
      const auto origin = picture::bufferPosition(held.transform, u0, v0);
      const auto right = picture::bufferPosition(held.transform, u1, v0);
      const auto down = picture::bufferPosition(held.transform, u0, v1);
      // A quarter-turned buffer's x runs down the screen: the node is turned a quarter to meet it.
      const std::array<double, 4> uv = turned
          ? std::array<double, 4>{origin[0], right[1], down[0] - origin[0], origin[1] - right[1]}
          : std::array<double, 4>{origin[0], origin[1], right[0] - origin[0], down[1] - origin[1]};
      screen.loupeImage->setTextureId(held.texture);
      screen.loupeImage->setUvRect({
          static_cast<float>(uv[0]), static_cast<float>(uv[1]), static_cast<float>(uv[2]), static_cast<float>(uv[3])
      });
      screen.loupeImage->setRotation(turned ? std::numbers::pi_v<float> * 0.5F : 0.0F);
      screen.loupeImage->setVisible(true);
    }

    const float s = m_uiScale;
    const float side = Tokens::componentCaptureLoupe * s;
    const float gap = Tokens::componentCapturePillGap * s;
    const float offset = Tokens::componentCaptureLoupeOffset * s;
    const float ring = Tokens::componentCaptureLoupeRim * s;
    const float edge = Tokens::componentCaptureEdge;
    const float width = screen.hudRoot->width();
    const float height = screen.hudRoot->height();
    screen.positionLabel->setText(leftToRight(std::to_string(pixelX) + ", " + std::to_string(pixelY)));
    screen.position->layout(renderer);
    const float below = screen.position->height() + gap;
    const float total = (picture ? side + below : screen.position->height());
    const float wide = picture ? side : screen.position->width();
    // Beside the pointer, never over it: to the right, or to the left where the screen ends.
    float x = static_cast<float>(local.x) + offset;
    if (x + wide > width - edge) {
      x = static_cast<float>(local.x) - offset - wide;
    }
    const float y = std::clamp(static_cast<float>(local.y) - offset, edge, std::max(edge, height - total - edge));
    screen.loupe->setPosition(std::round(x - ring), std::round(y - ring));
    screen.position->setPosition(
        std::round(x + (wide - screen.position->width()) * 0.5F), std::round(picture ? y + side + gap : y)
    );
  }

  void CaptureOverlay::updateBar(Screen& screen, Renderer& renderer) {
    const auto area = capture_selection::areaOf(m_state.selection);
    const bool canCapture = m_state.mode == Mode::Page
        ? area && capture_selection::onOneScreen(m_desktop, *area)
        : (capture_selection::drawsArea(m_state.mode)
               ? area.has_value()
               : !std::holds_alternative<capture_selection::Nothing>(m_state.selection));
    const auto* lit = std::get_if<capture_selection::LitScreen>(&m_state.selection);
    m_bar->setView({
        .mode = m_state.mode,
        .canCapture = canCapture,
        .allScreensChosen = lit != nullptr && !lit->output,
        .severalScreens = m_screens.size() > 1,
        .windows = !m_view.windows.empty(),
        .text = m_text != nullptr,
        .settings = m_settings,
    });
    // A menu that is made anew keeps the focused row.
    const auto focus = screen.input.captureTabFocus();
    const bool hadFocus = screen.input.focusedArea() != nullptr;
    m_bar->layout(renderer, screen.barSpace->width(), screen.barSpace->height(), screen.barBottom);
    screen.input.forgetDetached();
    // The bar steps aside while the loupe is where it is.
    m_bar->setVisible(true);
    const bool underLoupe = std::ranges::any_of(screen.loupeBoxes, [this](const Box& box) {
      return box.width > 0.0F && covers(*m_bar, box);
    });
    m_bar->setVisible(!underLoupe);
    if (hadFocus && screen.input.focusedArea() == nullptr) {
      screen.input.restoreTabFocus(focus);
    }
    const bool menuOpen = m_bar->menuOpen();
    if (menuOpen && !screen.menuWasOpen && InputDispatcher::focusVisible()) {
      (void)screen.input.cycleTabFocusInSubtree(m_bar->focusRoot(), false);
    }
    screen.menuWasOpen = menuOpen;

    std::vector<InputRect> region;
    for (const BarRect& rect : {m_bar->barRect(), m_bar->menuRect()}) {
      if (rect.width > 0.0F && rect.height > 0.0F) {
        region.push_back({
            static_cast<int>(std::floor(rect.x)), static_cast<int>(std::floor(rect.y + screen.barSpace->y())),
            static_cast<int>(std::ceil(rect.width)), static_cast<int>(std::ceil(rect.height)),
        });
      }
    }
    screen.barStrip->setInputRegion(region);
    screen.input.syncPointerHover();
  }

  void CaptureOverlay::barGlass(Screen& screen) {
    std::vector<GlassCard> cards;
    m_bar->glass(cards);
    for (GlassCard& card : cards) {
      card.rect.y += screen.barSpace->y();
    }
    showGlass(*screen.barStrip, cards);
  }

  void CaptureOverlay::hudGlass(Screen& screen) {
    std::vector<GlassCard> cards;
    const auto add = [&](Flex* node, float radius) {
      if (node == nullptr || !node->visible()) {
        return;
      }
      cards.push_back(GlassCard{
          .rect = {node->x(), node->y(), node->width(), node->height()},
          .radius = std::min(Style::scaledRadius(radius, m_uiScale), node->height() * 0.5F),
          .material = Style::islandGlass(),
          .node = node,
          .role = glass::Role::Tip,
          .shadow = true,
          .inkRoot = node,
      });
    };
    add(screen.hint, Tokens::componentCaptureHintHeight * 0.5F);
    add(screen.size, Tokens::componentCapturePillRadius);
    add(screen.position, Tokens::componentCapturePillRadius);
    showGlass(*screen.hud, cards);
  }

} // namespace capture
