#include "shell/shelf/shelf_edge.h"

#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/input/input_codes.h"
#include "core/ui_phase.h"
#include "platform/input_events.h"
#include "render/animation/motion_service.h"
#include "render/core/renderer.h"
#include "render/render_context.h"
#include "render/scene/accessible.h"
#include "shell/dock/dock.h"
#include "shell/panel/panel_manager.h"
#include "shell/shelf/shelf_store.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/drag_icon_surface.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <wayland-client.h>

namespace shelf {
  using Property = DskSurfaceClient::Property;
  using Curve = DskSurfaceClient::Curve;
  using namespace std::chrono_literals;

  static bool spatial() {
    return MotionService::instance().enabled() && !MotionService::instance().reduced();
  }

  Edge::Edge(Store& store, ShellWaylandConnection& connection, ConfigService& config, RenderContext& context, Dock& dock)
      : m_store(store), m_wayland(connection), m_config(config), m_context(context), m_dock(dock) {}
  Edge::~Edge() {
    if (m_moveSync != nullptr) wl_callback_destroy(m_moveSync);
    reset();
  }

  void Edge::moveTo(int top) {
    m_wantTop = top;
    if (m_moveSync != nullptr || !m_surface || top == m_top) return;
    m_top = top;
    m_surface->setMargins(m_top, m_right ? m_inset : 0, 0, m_right ? 0 : m_inset);
    static constexpr wl_callback_listener kListener{.done = &Edge::moveSynced};
    m_moveSync = wl_display_sync(m_wayland.display());
    if (m_moveSync != nullptr && wl_callback_add_listener(m_moveSync, &kListener, this) != 0) {
      wl_callback_destroy(m_moveSync);
      m_moveSync = nullptr;
    }
    if (m_moveSync == nullptr) m_shownTop = m_top;
  }

  void Edge::moveSynced(void* data, wl_callback* callback, std::uint32_t) {
    auto* edge = static_cast<Edge*>(data);
    wl_callback_destroy(callback);
    edge->m_moveSync = nullptr;
    edge->m_shownTop = edge->m_top;
    edge->moveTo(edge->m_wantTop);
  }

  float Edge::scale() const { return std::max(0.1F, m_config.config().accessibility.uiScale); }

  void Edge::reset() {
    if (!m_surface && !m_root && !m_delay.active()) return;
    m_alive = std::make_shared<int>(0);
    m_delay.stop();
    if (m_surface) {
      if (auto* dnd = m_wayland.dragAndDrop()) dnd->clearTarget(m_surface->wlSurface());
      m_surface->setSceneRoot(nullptr);
    }
    m_motion.cancelAll();
    m_morph = 0;
    m_tone = {};
    m_root.reset();
    m_card = m_slot = nullptr;
    m_caption = nullptr;
    m_dismiss = nullptr;
    m_dismissGlyph = nullptr;
    m_dismissPressed = false;
    m_face = nullptr;
    m_previews.clear();
    m_glass.reset();
    m_surface.reset();
    m_output = nullptr;
    m_growth = 0;
    m_pending = m_receipt = m_closing = m_pressed = m_moved = m_armed = m_pill = false;
    m_id = 0;
  }

  void Edge::drag(const ShellWaylandConnection::ShelfDrag& event) {
    if (!m_store.canReceive()) return;
    if (event.ended) {
      if (m_location.id == event.id) m_location = {};
      if (!m_surface || m_pill || event.id != m_id || m_receipt) return;
      // Drop and leave can precede the shell event. Keep the offer alive until the worker replies.
      if (event.dropped && (m_pending || m_armed)) m_delay.start(5s, [this] { retreat(); });
      else retreat();
      return;
    }
    if (m_surface && ((!m_pill && m_id != event.id) || (m_pill && m_closing))) reset();
    // Only an incoming drag can reveal a dismissed pill with still-held files.
    m_pillDismissed = false;
    m_location = event;
    sync();
  }

  void Edge::sync() {
    if (!m_store.enabled()) {
      m_location = {};
      return reset();
    }
    if (m_location.id && !m_pending && !m_receipt && !m_closing) {
      for (const auto& out : m_wayland.outputs()) {
        if (!m_location.output.empty() && out.output && out.done && out.hasUsableGeometry()
            && out.connectorName == m_location.output) {
          return show(out, m_location.right, false, m_location.id);
        }
      }
      if (m_surface && !m_pill) reset();
    }
    if (m_surface && !m_pill) return;
    const auto& files = m_store.files();
    if (files.entries().empty()) {
      m_pillDismissed = false;
      return reset();
    }
    if (m_pillDismissed) return reset();
    const WaylandOutput* selected = nullptr;
    for (const auto& out : m_wayland.outputs()) {
      if (!out.output || !out.done || !out.hasUsableGeometry()) continue;
      if (!selected || out.connectorName == files.output) selected = &out;
    }
    if (!selected || m_dock.visibleOn(selected->output) || m_wayland.hasFullscreenToplevel(selected->output)) {
      return reset();
    }
    show(*selected, files.right, true, 0);
  }

  void Edge::show(const WaylandOutput& out, bool right, bool pill, std::uint32_t id) {
    const float s = scale();
    const auto width = static_cast<std::uint32_t>(
        std::ceil((pill ? Tokens::componentShelfPillWidth : Tokens::componentShelfEdgeWidth) * s));
    const auto height = static_cast<std::uint32_t>(
        std::ceil((pill ? Tokens::componentShelfPillHeight : Tokens::componentShelfEdgeHeight) * s));
    const int inset = static_cast<int>(std::lround(Tokens::spaceP8 * s));
    const int left = right ? out.effectiveLogicalWidth() - inset - static_cast<int>(width) : inset;
    const int range = std::max(0, out.effectiveLogicalHeight() - static_cast<int>(height) - inset * 2);
    if (m_surface && !m_closing && m_output == out.output && right == m_right && pill == m_pill &&
        m_id == id && m_scale == s && m_left == left && range == m_range) {
      m_surface->requestLayout();
      return;
    }
    reset();
    m_scale = s;
    m_id = id;
    m_output = out.output;
    m_connector = out.connectorName;
    m_right = right;
    m_pill = pill;
    m_inset = inset;
    m_left = left;
    m_range = range;
    m_top = inset + static_cast<int>(std::lround(range * (pill ? m_store.files().position : 0.5)));
    m_surface = std::make_unique<LayerSurface>(m_wayland, LayerSurfaceConfig{
        .nameSpace = "andromeda-shelf", .layer = LayerShellLayer::Overlay,
        .anchor = LayerShellAnchor::Top | (right ? LayerShellAnchor::Right : LayerShellAnchor::Left),
        .width = width, .height = height, .exclusiveZone = -1, .marginTop = m_top,
        .marginRight = right ? inset : 0, .marginLeft = right ? 0 : inset,
        .keyboard = LayerShellKeyboard::None, .defaultWidth = width, .defaultHeight = height, .prewarmBlur = true,
    });
    m_surface->setRenderContext(&m_context);
    m_surface->setAnimationManager(&m_motion);
    m_surface->setConfigureCallback([this](auto, auto) { m_surface->requestLayout(); });
    m_surface->setPrepareFrameCallback([this](bool, bool) { prepare(); });
    m_surface->setClosedCallback([this] {
      DeferredCall::callLaterIfAlive(m_alive, [this] { reset(); sync(); });
    });
    if (!m_surface->initialize(out.output)) return reset();
    if (pill) return;
    if (auto* dnd = m_wayland.dragAndDrop()) {
      auto* surface = m_surface->wlSurface();
      dnd->setTarget(surface, {
          .motion = [this](float, float) {
            if (m_closing || m_receipt || !m_store.canReceive()) return DragAndDrop::None;
            arm(true);
            return DragAndDrop::Copy;
          },
          .leave = [this] { if (!m_receipt && !m_pending) arm(false); },
      });
      auto receiver = m_store.receiver([](float, float) { return true; }, [this, alive = std::weak_ptr(m_alive)](bool ok) {
        if (alive.expired()) return;
        if (ok) landed();
        else retreat();
      });
      receiver.released = [this] {
        m_pending = true;
        m_surface->setClickThrough(true);
      };
      dnd->setReceiver(surface, std::move(receiver));
    }
  }

  void Edge::arm(bool armed) {
    if (armed == m_armed) return;
    m_armed = armed;
    m_morph = m_motion.drive(m_morph, m_growth, armed ? 1.0F : 0.0F, Style::spring(Tokens::springMove),
        [this](float value) {
          m_growth = std::clamp(value, 0.0F, 1.0F);
          if (m_surface) m_surface->requestLayout();
        }, [this] { m_morph = 0; }, this, 0, Unit::Scale, true);
  }

  void Edge::landed() {
    if (!m_surface || m_closing) return;
    m_receipt = true;
    m_surface->setClickThrough(true);
    m_store.remember(m_connector, m_right, m_store.files().position);
    arm(false);
    m_surface->requestLayout();
    m_delay.start(std::chrono::milliseconds(Tokens::componentShelfReceiptHoldMs),[this] { retreat(); });
  }

  void Edge::retreat() {
    if (!m_surface || m_closing) return;
    if (m_location.id == m_id) m_location = {};
    m_closing = true;
    m_surface->setInputRegion({});
    if (spatial()) m_glass.animate(Property::Translate, Curve::SpringClose, {(m_right ? 1.0 : -1.0) * (m_surface->width() + m_inset)});
    const auto done = [this, alive = std::weak_ptr(m_alive)] {
      if (!alive.expired()) DeferredCall::callLaterIfAlive(m_alive, [this] { reset(); sync(); });
    };
    if (!m_glass.animate(Property::Opacity, Curve::SpringClose, {}, [done](auto) { done(); })) return done();
    // State-only close: the receipt is already at rest. Without a commit neither the animation nor its
    // completion is dispatched, and the 128-wide drop surface never gives way to the parked pill.
    wl_surface_commit(m_surface->wlSurface());
  }

  void Edge::dismissPill() {
    if (!m_pill || !m_surface || m_closing) return;
    m_pillDismissed = true;
    retreat();
  }

  bool Edge::pointer(const PointerEvent& event) {
    if (!m_pill || !m_surface || event.nativeSurface != m_surface->wlSurface()) return false;
    if (m_closing) return true;
    if (event.type == PointerEvent::Type::Button && event.button == BTN_LEFT) {
      const bool onDismiss = m_dismiss != nullptr
          && m_dismiss->containsScenePoint(static_cast<float>(event.sx), static_cast<float>(event.sy));
      if (event.pressed) {
        m_dismissPressed = onDismiss;
        if (onDismiss) {
          m_pressed = false;
          return true;
        }
        m_pressed = true;
        m_moved = false;
        m_pressY = event.sy;
        if (m_moveSync == nullptr) m_shownTop = m_top;
        m_wantTop = m_top;
      } else if (std::exchange(m_dismissPressed, false)) {
        if (onDismiss) m_dismiss->activate();
      } else if (std::exchange(m_pressed, false)) {
        if (m_moved) {
          m_store.remember(m_connector, m_right, m_range ? static_cast<double>(m_wantTop - m_inset) / m_range : 0.5);
        } else {
          const float w = static_cast<float>(m_surface->width()), h = static_cast<float>(m_surface->height());
          PanelManager::instance().togglePanel("shelf", {
              .output = m_output, .anchorX = float(m_left) + w * 0.5F, .anchorY = float(m_top) + h * 0.5F,
              .hasExplicitAnchor = true, .hasAnchorPosition = true, .sourceSurface = m_surface->wlSurface(),
              .sourceRect = {0, 0, w, h}, .sourceOutputRect = std::array<float, 4>{float(m_left), float(m_top), w, h},
          });
        }
      }
    } else if (event.type == PointerEvent::Type::Leave) {
      m_dismissPressed = false;
    } else if (m_pressed && event.type == PointerEvent::Type::Motion &&
               (m_moved || std::abs(event.sy - m_pressY) >= Style::dragStartThreshold * m_scale)) {
      m_moved = true;
      moveTo(std::clamp(m_shownTop + int(std::lround(event.sy - m_pressY)), m_inset, m_inset + m_range));
    }
    return true;
  }

  void Edge::prepare() {
    const float w = static_cast<float>(m_surface->width()), h = static_cast<float>(m_surface->height());
    if (w <= 0 || h <= 0) return;
    m_context.makeCurrent(m_surface->renderTarget());
    auto& renderer = m_surface->renderTarget().renderer();
    UiPhaseScope phase(UiPhase::Layout);
    const float s = m_scale;
    const bool first = !m_root;
    const float radius = Style::scaledRadius(Tokens::radiusR24, s);
    if (first) {
      m_root = ui::node({});
      m_root->setSize(w, h);
      m_tone = bindIslandTone(m_root, [this] { m_surface->requestLayout(); });
      m_root->addChild(ui::box({.out = &m_card, .radius = radius}));
      m_card->setAccessible({.role = AccessibleRole::Button, .name = m_pill ? "Shelf" : "Drop to hold"});
      m_card->addChild(ui::box({.out = &m_slot, .radius = Style::scaledRadius(Tokens::radiusR16, s)}));
      m_card->addChild(ui::label({.out = &m_caption, .fontSize = Tokens::typeBody.size * s,
                                  .color = colorSpecFromRole(ColorRole::Label1)}));
      if (m_pill) {
        auto dismiss = ui::inputArea({
            .out = &m_dismiss, .focusable = false,
            .onClick = [this](const InputArea::PointerData&) { dismissPill(); },
        });
        dismiss->setAccessible({.role = AccessibleRole::Button, .name = "Hide Shelf edge indicator",
                                .description = "Held files remain available in Shelf", .actionName = "Hide"});
        dismiss->addChild(ui::glyph({.out = &m_dismissGlyph, .glyph = "x", .glyphSize = Tokens::sizeSymbol * s,
                                    .color = colorSpecFromRole(ColorRole::Label2)}));
        m_card->addChild(std::move(dismiss));
      }
      m_surface->setSceneRoot(m_root.get());
    }
    const float body = m_pill ? h : std::lerp(Tokens::componentShelfSlotRest * s, h, m_growth);
    const float y = std::round((h - body) / 2);
    const float pad = Tokens::spaceP8 * s;
    m_card->setPosition(0, y);
    m_card->setSize(w, body);
    m_slot->setPosition(pad, pad);
    m_slot->setSize(w - 2 * pad, body - 2 * pad);
    m_slot->setVisible(!m_pill);
    m_slot->setFill(colorSpecFromRole(ColorRole::Accent,
        Tokens::componentShelfSlotFill + Tokens::componentShelfSlotFillGrow * m_growth));
    m_slot->setBorder(colorSpecFromRole(ColorRole::Accent,
        Tokens::componentShelfSlotBorder + Tokens::componentShelfSlotBorderGrow * m_growth), s);
    const bool filled = m_pill || m_receipt;
    if (!m_face || (filled && m_previews != m_store.fan())) {
      if (m_face) { m_motion.cancelForOwner(m_face); m_card->removeChild(m_face); }
      const float size = (filled ? Tokens::componentShelfGlyphFilled : Tokens::componentShelfGlyph) * s;
      if (filled) {
        m_previews = m_store.fan();
        m_face = m_card->addChild(DragIconSurface::fileFan(renderer, m_previews, size));
        m_motion.animateSpatial(m_receipt ? Tokens::componentShelfReceiptPop : Tokens::componentShelfPillSettle, 1.0F, Style::spring(Tokens::springMove),
            [face = m_face](float v) { face->setScale(v); }, {}, m_face);
      } else {
        m_face = m_card->addChild(ui::glyph({.glyph = "inbox", .glyphSize = size,
             .color = colorSpecFromRole(ColorRole::AccentText), .width = size, .height = size}));
      }
    }
    m_face->setPosition((w - m_face->width()) / 2, body / 2 - m_face->height() / 2 - pad);
    const auto count = std::to_string(m_store.files().entries().size());
    m_caption->setText(m_pill ? count : (filled ? count + " held" : "Drop to hold"));
    if (m_dismiss != nullptr) {
      const float side = Tokens::spaceP24 * s;
      const float left = std::max(0.0F, w - pad - side);
      const float top = std::max(0.0F, body - pad - side);
      m_dismiss->setPosition(left, top);
      m_dismiss->setSize(side, side);
      m_dismissGlyph->arrange(renderer, LayoutRect{.width = side, .height = side});
      m_caption->setMaxWidth(std::max(1.0F, left - Tokens::spaceP4 * s));
      m_caption->layout(renderer);
      m_caption->setPosition((left - m_caption->width()) / 2, top + (side - m_caption->height()) / 2);
    } else {
      m_caption->setMaxWidth(std::max(1.0F, w - pad));
      m_caption->layout(renderer);
      m_caption->setPosition((w - m_caption->width()) / 2, body / 2 + m_face->height() / 2 - pad / 2);
    }
    const InputRect bounds{0, int(y), int(w), int(std::ceil(body))};
    if (!m_closing && !m_receipt && !m_pending) m_surface->setInputRegion({bounds});
    const auto material = Style::islandGlass();
    const bool tint = m_surface->setGlassCard(GlassCard{
        .rect = GlassRect::from(bounds), .radius = radius, .material = material, .node = m_card,
        .adaptiveRoot = m_root.get()});
    m_card->setFill(tint ? clearColorSpec() : colorSpecFromRole(materialRole(), material.tint));
    m_glass.apply(*m_surface, GlassSurface::Kind::Shape);
    if (first) {
      if (spatial()) {
        m_glass.set(Property::Translate, {(m_right ? 1.0 : -1.0) * (w + pad)});
        m_glass.animate(Property::Translate, Curve::SpringOpen, {});
      }
      m_glass.set(Property::Opacity, {});
      m_glass.animate(Property::Opacity, Curve::SpringOpen, {1.0});
    }
  }
}
