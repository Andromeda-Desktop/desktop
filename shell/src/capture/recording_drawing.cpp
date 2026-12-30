#include "capture/recording_drawing.h"

#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "config/config_types.h"
#include "core/input/input_codes.h"
#include "core/ui_phase.h"
#include "design_tokens.h"
#include "platform/input_events.h"
#include "render/core/renderer.h"
#include "render/render_context.h"
#include "render/scene/node.h"
#include "tokens/recording.h"
#include "ui/builders.h"
#include "ui/controls/image.h"
#include "ui/palette.h"
#include "wayland/surface.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <cairo.h>
#include <cmath>
#include <cstddef>
#include <ranges>
#include <utility>

namespace {

  // Points of one piece, and how far it reaches; the next piece begins at its last point.
  constexpr std::size_t kPiecePoints = 48;
  constexpr float kPieceReach = 256.0F;
  // Movements shorter than this show nothing new.
  constexpr float kStep = 1.0F;

} // namespace

void RecordingDrawing::initialize(WaylandConnection& wayland, ConfigService* config, RenderContext* renderContext) {
  m_wayland = &wayland;
  m_config = config;
  m_renderContext = renderContext;
}

float RecordingDrawing::penWidth() const {
  const float scale = m_config != nullptr ? std::max(0.1F, accessibilitySettings(m_config->config()).uiScale) : 1.0F;
  return Tokens::componentRecordingPenWidth * scale;
}

void RecordingDrawing::show(const WaylandOutput& output, const LogicalRect& area) {
  hide();
  if (m_wayland == nullptr || m_renderContext == nullptr || area.width <= 0 || area.height <= 0) {
    return;
  }
  m_surface = std::make_unique<LayerSurface>(
      *m_wayland,
      LayerSurfaceConfig{
          .nameSpace = "andromeda-recording-drawing",
          .layer = LayerShellLayer::Overlay,
          .anchor = LayerShellAnchor::Top | LayerShellAnchor::Left,
          .width = static_cast<std::uint32_t>(area.width),
          .height = static_cast<std::uint32_t>(area.height),
          .exclusiveZone = -1,
          .marginTop = area.y - output.logicalY,
          .marginLeft = area.x - output.logicalX,
          .keyboard = LayerShellKeyboard::None,
          .defaultWidth = static_cast<std::uint32_t>(area.width),
          .defaultHeight = static_cast<std::uint32_t>(area.height),
      }
  );
  m_surface->setRenderContext(m_renderContext);
  m_surface->setConfigureCallback([this](std::uint32_t, std::uint32_t) { m_surface->requestLayout(); });
  m_surface->setPrepareFrameCallback([this](bool, bool) { prepareFrame(); });
  m_surface->setClosedCallback([this] { hide(); });
  if (!m_surface->initialize(output.output)) {
    m_surface.reset();
  }
}

void RecordingDrawing::hide() {
  m_down = false;
  m_pieces.clear();
  if (m_surface != nullptr) {
    // The pictures give their textures back to the surface's renderer.
    m_renderContext->makeCurrent(m_surface->renderTarget());
    m_surface->setSceneRoot(nullptr);
  }
  m_root.reset();
  m_surface.reset();
}

void RecordingDrawing::addPoint(Point point) {
  Piece& piece = m_pieces.back();
  const Point last = piece.points.back();
  if (std::hypot(point.x - last.x, point.y - last.y) < kStep) {
    return;
  }
  piece.points.push_back(point);
  piece.changed = true;
  const Point first = piece.points.front();
  if (piece.points.size() >= kPiecePoints || std::hypot(point.x - first.x, point.y - first.y) >= kPieceReach) {
    m_pieces.push_back(Piece{.points = {point}});
  }
  m_surface->requestLayout();
}

void RecordingDrawing::draw(Piece& piece, float scale) {
  const float pen = penWidth();
  const auto [minX, maxX] = std::ranges::minmax(piece.points | std::views::transform(&Point::x));
  const auto [minY, maxY] = std::ranges::minmax(piece.points | std::views::transform(&Point::y));
  const float left = std::floor((minX - pen) * scale) / scale;
  const float top = std::floor((minY - pen) * scale) / scale;
  const int width = static_cast<int>(std::ceil((maxX + pen - left) * scale));
  const int height = static_cast<int>(std::ceil((maxY + pen - top) * scale));

  // The pen has one color, so only how much of a pixel it covers is drawn.
  cairo_surface_t* mask = cairo_image_surface_create(CAIRO_FORMAT_A8, width, height);
  cairo_t* cr = cairo_create(mask);
  cairo_scale(cr, scale, scale);
  cairo_translate(cr, -left, -top);
  cairo_set_line_width(cr, pen);
  cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
  cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
  cairo_move_to(cr, piece.points.front().x, piece.points.front().y);
  for (const Point& point : piece.points) {
    cairo_line_to(cr, point.x, point.y);
  }
  cairo_stroke(cr);
  cairo_destroy(cr);
  cairo_surface_flush(mask);

  const Color color = colorForRole(ColorRole::Danger);
  const auto byte = [](float value) {
    return static_cast<std::uint8_t>(std::lround(std::clamp(value, 0.0F, 1.0F) * 255.0F));
  };
  const std::uint8_t* covered = cairo_image_surface_get_data(mask);
  const int stride = cairo_image_surface_get_stride(mask);
  std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      std::uint8_t* pixel = &pixels[(static_cast<std::size_t>(y) * width + x) * 4];
      pixel[0] = byte(color.r);
      pixel[1] = byte(color.g);
      pixel[2] = byte(color.b);
      pixel[3] = covered[static_cast<std::ptrdiff_t>(y) * stride + x];
    }
  }
  cairo_surface_destroy(mask);

  if (piece.image == nullptr) {
    m_root->addChild(ui::image({.out = &piece.image, .fit = ImageFit::Stretch}));
  }
  piece.image->setSourceRaw(
      m_surface->renderTarget().renderer(), pixels.data(), pixels.size(), width, height, width * 4, PixmapFormat::RGBA
  );
  piece.image->setPosition(left, top);
  piece.image->setSize(static_cast<float>(width) / scale, static_cast<float>(height) / scale);
}

void RecordingDrawing::prepareFrame() {
  if (m_surface == nullptr || m_surface->width() == 0 || m_surface->height() == 0) {
    return;
  }
  m_renderContext->makeCurrent(m_surface->renderTarget());
  UiPhaseScope layoutPhase(UiPhase::Layout);
  if (m_root == nullptr) {
    m_root = ui::node({});
    m_surface->setSceneRoot(m_root.get());
  }
  m_root->setSize(static_cast<float>(m_surface->width()), static_cast<float>(m_surface->height()));
  for (Piece& piece : m_pieces) {
    if (std::exchange(piece.changed, false)) {
      draw(piece, m_surface->renderTarget().contentScale());
    }
  }
}

bool RecordingDrawing::onPointerEvent(const PointerEvent& event) {
  if (m_surface == nullptr || event.nativeSurface != m_surface->wlSurface()) {
    return false;
  }
  const Point at{.x = static_cast<float>(event.sx), .y = static_cast<float>(event.sy)};
  switch (event.type) {
  case PointerEvent::Type::Enter:
    m_wayland->setCursorShape(event.serial, std::to_underlying(CursorShape::Crosshair));
    break;
  case PointerEvent::Type::Button:
    if (event.button == BTN_LEFT) {
      m_down = event.pressed;
      if (m_down) {
        m_pieces.push_back(Piece{.points = {at}});
        m_surface->requestLayout();
      }
    }
    break;
  case PointerEvent::Type::Motion:
    if (m_down) {
      addPoint(at);
    }
    break;
  case PointerEvent::Type::Leave:
    m_down = false;
    break;
  case PointerEvent::Type::Axis:
    break;
  }
  return true;
}
