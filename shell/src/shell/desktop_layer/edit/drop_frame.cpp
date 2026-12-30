#include "shell/desktop_layer/edit/drop_frame.h"

#include "design_tokens.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/node.h"
#include "shell/desktop/cards/photo_paint.h"
#include "tokens/desktop_edit.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/image.h"
#include "ui/style.h"
#include "wayland/dsk_surface_client.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace desktop_edit {

  using desktop_widgets::WidgetBox;

  void DropFrame::create(Node& parent) {
    m_fill = static_cast<Box*>(parent.addChild(ui::box({})));
    m_fill->setHitTestVisible(false);
    m_frame = static_cast<Image*>(parent.addChild(std::make_unique<Image>()));
    m_frame->setFit(ImageFit::Stretch);
    m_frame->setHitTestVisible(false);
    hide();
  }

  const Node* DropFrame::node() const noexcept { return m_frame; }

  void DropFrame::hide() {
    m_fill->setVisible(false);
    m_frame->setVisible(false);
  }

  void DropFrame::show(Renderer& renderer, const WidgetBox& box, float scale) {
    m_fill->setVisible(true);
    m_frame->setVisible(true);
    const float radius =
        std::min(Style::scaledRadius(Tokens::radiusR24, scale), std::min(box.width, box.height) * 0.5F);
    m_fill->setPosition(box.x, box.y);
    m_fill->setSize(box.width, box.height);
    m_fill->setRadius(radius);
    m_fill->setFill(Color{1.0F, 1.0F, 1.0F, 0.06F});
    m_frame->setPosition(box.x, box.y);
    m_frame->setSize(box.width, box.height);
    const float density = renderer.renderScale();
    const std::array<int, 3> key{
        static_cast<int>(box.width), static_cast<int>(box.height), static_cast<int>(density * 100.0F)
    };
    if (m_key == key) {
      return;
    }
    const float stroke = Tokens::componentDesktopEditDropStroke * scale;
    const desktop_cards::Raster frame = desktop_cards::paintDashedFrame(
        {.width = box.width, .height = box.height, .inset = stroke * 0.5F, .radius = radius, .stroke = stroke,
         .alpha = 0.7F},
        density
    );
    if (!frame.empty()) {
      m_frame->setSourceRaw(
          renderer, frame.rgba.data(), frame.rgba.size(), frame.width, frame.height, frame.width * 4,
          PixmapFormat::RGBA
      );
      m_key = key;
    }
  }

  DropFrameSurface::DropFrameSurface(WaylandConnection& wayland, RenderContext& renderContext)
      : m_wayland(wayland), m_renderContext(renderContext) {}

  DropFrameSurface::~DropFrameSurface() { hide(); }

  void DropFrameSurface::hide() {
    if (m_surface == nullptr) {
      return;
    }
    m_renderContext.makeCurrent(m_surface->renderTarget());
    m_surface->setSceneRoot(nullptr);
    m_place = {};
    m_root.reset();
    m_surface.reset();
    m_output = nullptr;
  }

  void DropFrameSurface::show(wl_output* output, const WidgetBox& box, float scale) {
    const auto width = static_cast<std::uint32_t>(std::ceil(box.width));
    const auto height = static_cast<std::uint32_t>(std::ceil(box.height));
    if (m_surface != nullptr && (m_output != output || m_box.width != box.width || m_box.height != box.height)) {
      hide();
    }
    const auto left = static_cast<std::int32_t>(std::lround(box.x));
    const auto top = static_cast<std::int32_t>(std::lround(box.y));
    if (m_surface != nullptr) {
      if (m_box.x == box.x && m_box.y == box.y) {
        return;
      }
      if (DskSurfaceClient* dsk = m_surface->dsk(); dsk != nullptr) {
        dsk->set(DskSurfaceClient::Property::Translate, {m_box.x - box.x, m_box.y - box.y, 0.0, 0.0});
        dsk->animate(
            DskSurfaceClient::Property::Translate, DskSurfaceClient::Curve::SpringSnappy, {0.0, 0.0, 0.0, 0.0}
        );
      }
      m_box = box;
      m_surface->setMargins(top, 0, 0, left);
      m_surface->noteUncommittedCommand();
      return;
    }
    m_output = output;
    m_box = box;
    m_scale = scale;
    m_surface = std::make_unique<LayerSurface>(
        m_wayland,
        LayerSurfaceConfig{
            .nameSpace = "andromeda-widget-drop",
            .layer = LayerShellLayer::Bottom,
            .anchor = LayerShellAnchor::Top | LayerShellAnchor::Left,
            .width = width,
            .height = height,
            .exclusiveZone = -1,
            .marginTop = top,
            .marginLeft = left,
            .keyboard = LayerShellKeyboard::None,
            .defaultWidth = width,
            .defaultHeight = height,
        }
    );
    m_surface->setRenderContext(&m_renderContext);
    m_surface->setAnimationManager(&m_animations);
    m_surface->setConfigureCallback([this](std::uint32_t, std::uint32_t) { m_surface->requestLayout(); });
    m_surface->setPrepareFrameCallback([this](bool, bool needsLayout) {
      m_renderContext.makeCurrent(m_surface->renderTarget());
      if (m_root == nullptr) {
        m_root = ui::node({});
        m_place.create(*m_root);
        m_surface->setSceneRoot(m_root.get());
        needsLayout = true;
      }
      if (needsLayout) {
        m_root->setSize(m_box.width, m_box.height);
        m_place.show(m_surface->renderTarget().renderer(), {0.0F, 0.0F, m_box.width, m_box.height}, m_scale);
      }
    });
    if (!m_surface->initialize(output)) {
      m_surface.reset();
      return;
    }
    m_surface->setInputRegion({});
  }

} // namespace desktop_edit
