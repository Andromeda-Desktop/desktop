#include "capture/recording_trim.h"

#include "capture/capture_exclusion.h"
#include "compositors/compositor_platform.h"
#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "config/config_types.h"
#include "core/deferred_call.h"
#include "core/input/input_codes.h"
#include "core/ui_phase.h"
#include "design_tokens.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "render/core/renderer.h"
#include "render/render_context.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/flex.h"
#include "ui/controls/image.h"
#include "ui/controls/segmented.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/surface.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <cmath>
#include <poll.h>
#include <utility>

using namespace std::chrono_literals;

namespace {

  using Property = DskSurfaceClient::Property;
  constexpr int kPictures = 8;
  // Texture pixels for each logical one, sharp on every usual screen.
  constexpr int kTextureScale = 2;
  // The whole recording is saved, so nothing is lost when the panel goes.
  constexpr auto kStays = 15s;
  constexpr std::chrono::duration<double> kShortest = 300ms;

  DskSurfaceClient::Value scalar(double v) { return {v, 0.0, 0.0, 0.0}; }

} // namespace

RecordingTrim::~RecordingTrim() {
  m_left = nullptr;
  m_alive.reset();
  hide();
}

void RecordingTrim::initialize(
    WaylandConnection& wayland, const CompositorPlatform& platform, ConfigService* config, RenderContext* renderContext,
    Save save, std::function<void()> left
) {
  m_wayland = &wayland;
  m_platform = &platform;
  m_config = config;
  m_renderContext = renderContext;
  m_save = std::move(save);
  m_left = std::move(left);
}

float RecordingTrim::uiScale() const {
  return m_config != nullptr ? std::max(0.1F, accessibilitySettings(m_config->config()).uiScale) : 1.0F;
}

float RecordingTrim::stripWidth() const {
  return (Tokens::componentRecordingTrimWidth - 2.0F * Tokens::componentRecordingTrimPadding) * uiScale();
}

void RecordingTrim::show(Recording recording) {
  hide();
  if (m_wayland == nullptr || m_renderContext == nullptr || recording.length <= 2 * kShortest) {
    return;
  }
  wl_output* output = m_platform->preferredInteractiveOutput();
  if (output == nullptr) {
    return;
  }
  m_output = output;
  m_recording = std::move(recording);
  m_from = 0.0;
  m_to = 1.0;
  m_format = recording::ExportFormat::Video;
  const float s = uiScale();
  const auto width = static_cast<std::uint32_t>(std::ceil(Tokens::componentRecordingTrimWidth * s));
  const auto height = static_cast<std::uint32_t>(std::ceil(
      (3.0F * Tokens::componentRecordingTrimPadding + Tokens::sizeControlM + Tokens::componentRecordingTrimStrip) * s
  ));
  const auto margin = static_cast<std::int32_t>(std::round(Tokens::componentRecordingTrimMargin * s));
  m_surface = std::make_unique<LayerSurface>(
      *m_wayland,
      LayerSurfaceConfig{
          .nameSpace = "andromeda-recording-trim",
          .layer = LayerShellLayer::Overlay,
          .anchor = LayerShellAnchor::Bottom | LayerShellAnchor::Right,
          .width = width,
          .height = height,
          // 0: beside a dock or bar that keeps its room.
          .exclusiveZone = 0,
          .marginRight = margin,
          .marginBottom = margin,
          .keyboard = LayerShellKeyboard::None,
          .defaultWidth = width,
          .defaultHeight = height,
          .prewarmBlur = true,
      }
  );
  m_surface->setRenderContext(m_renderContext);
  m_surface->setConfigureCallback([this](std::uint32_t, std::uint32_t) { m_surface->requestLayout(); });
  m_surface->setPrepareFrameCallback([this](bool, bool) { prepareFrame(); });
  m_surface->setClosedCallback([this] { hide(); });
  m_surface->setAnimationManager(&m_animations);
  if (!m_surface->initialize(output)) {
    m_surface.reset();
    return;
  }
  capture::excludeSurface(*m_surface);

  m_pixelWidth = static_cast<int>(std::ceil(stripWidth())) * kTextureScale;
  m_pixelHeight = static_cast<int>(std::ceil(Tokens::componentRecordingTrimStrip * s)) * kTextureScale;
  m_pixels.assign(static_cast<std::size_t>(m_pixelWidth) * static_cast<std::size_t>(m_pixelHeight) * 4, 0);
  m_reader = std::make_unique<RecordingStrip>(m_recording.file, m_recording.length, kPictures, m_pixelHeight);
  leave();
}

// Starts the wait anew; the panel stays while the pointer is on it.
void RecordingTrim::leave() {
  m_timeout.start(std::chrono::duration_cast<std::chrono::milliseconds>(kStays), [this] { close(); });
}

void RecordingTrim::close() {
  if (m_surface == nullptr || std::exchange(m_leaving, true)) {
    return;
  }
  m_timeout.stop();
  m_surface->setInputRegion({});
  const bool animated = m_glass.animate(
      Property::Opacity, DskSurfaceClient::Curve::SpringEffectsFast, scalar(0.0),
      [this](DskSurfaceClient::EndReason reason) {
        if (reason == DskSurfaceClient::EndReason::Finished) {
          DeferredCall::callLaterIfAlive(m_alive, [this] {
            if (m_leaving) {
              hide();
            }
          });
        }
      }
  );
  if (!animated) {
    hide();
  }
}

void RecordingTrim::hide() {
  if (m_surface != nullptr && !std::exchange(m_savedPart, false) && m_left) {
    m_left();
  }
  m_timeout.stop();
  m_leaving = false;
  m_grab = Grab::None;
  m_reader.reset();
  m_pixels.clear();
  m_animations.cancelAll();
  m_glassConn = {};
  m_glass.reset();
  m_inputDispatcher.setSceneRoot(nullptr);
  if (m_surface != nullptr) {
    // The film gives its textures back to the surface's renderer.
    m_renderContext->makeCurrent(m_surface->renderTarget());
    m_surface->setSceneRoot(nullptr);
  }
  m_root.reset();
  m_surface.reset();
  m_output = nullptr;
  m_card = nullptr;
  m_strip = nullptr;
  m_film = nullptr;
  m_before = m_after = m_frame = nullptr;
  m_area = nullptr;
}

// ---- the film strip
// --------------------------------------------------------------------------------------------------

float RecordingTrim::bottomTaken(wl_output* output) const noexcept {
  if (m_surface == nullptr || m_output != output) {
    return 0.0F;
  }
  return static_cast<float>(m_surface->height() + m_surface->marginBottom());
}

float RecordingTrim::rightTaken(wl_output* output) const noexcept {
  return m_surface == nullptr || m_output != output ? 0.0F
                                                    : static_cast<float>(m_surface->width() + m_surface->marginRight());
}

void RecordingTrim::doAddPollFds(std::vector<pollfd>& fds) {
  if (m_reader != nullptr) {
    fds.push_back({.fd = m_reader->pollFd(), .events = POLLIN, .revents = 0});
  }
}

void RecordingTrim::dispatch(const std::vector<pollfd>& /*fds*/, std::size_t /*startIdx*/) {
  if (m_reader == nullptr) {
    return;
  }
  for (const RecordingStrip::Picture& picture : m_reader->dispatch()) {
    // Each fills its share of the strip, cut to the middle.
    const int left = m_pixelWidth * picture.index / kPictures;
    const int width = m_pixelWidth * (picture.index + 1) / kPictures - left;
    const int skip = std::max(0, (picture.width - width) / 2);
    const int inset = std::max(0, (width - picture.width) / 2);
    const int columns = std::min(width, picture.width);
    for (int y = 0; y < std::min(m_pixelHeight, picture.height); ++y) {
      const auto from = picture.rgba.begin() + (static_cast<std::ptrdiff_t>(y) * picture.width + skip) * 4;
      std::copy_n(
          from, static_cast<std::ptrdiff_t>(columns) * 4,
          m_pixels.begin() + (static_cast<std::ptrdiff_t>(y) * m_pixelWidth + left + inset) * 4
      );
    }
    m_pixelsChanged = true;
  }
  if (m_pixelsChanged && m_surface != nullptr) {
    m_surface->requestLayout();
  }
}

double RecordingTrim::shareAt(float x) const {
  return std::clamp(static_cast<double>(x) / static_cast<double>(stripWidth()), 0.0, 1.0);
}

void RecordingTrim::drag(float x) {
  const double shortest = kShortest / std::chrono::duration<double>(m_recording.length);
  const double at = static_cast<double>(x) / static_cast<double>(stripWidth()) - m_grabOffset;
  switch (m_grab) {
  case Grab::None:
    return;
  case Grab::From:
    m_from = std::clamp(at, 0.0, m_to - shortest);
    break;
  case Grab::To:
    m_to = std::clamp(at, m_from + shortest, 1.0);
    break;
  case Grab::Both: {
    const double length = m_to - m_from;
    m_from = std::clamp(at, 0.0, 1.0 - length);
    m_to = m_from + length;
    break;
  }
  }
  m_surface->requestLayout();
}

void RecordingTrim::placeStrip() {
  const float height = Tokens::componentRecordingTrimStrip * uiScale();
  const float width = stripWidth();
  const auto from = static_cast<float>(m_from) * width;
  const auto to = static_cast<float>(m_to) * width;
  m_film->setSize(width, height);
  m_area->setPosition(0.0F, 0.0F);
  m_area->setSize(width, height);
  m_before->setPosition(0.0F, 0.0F);
  m_before->setSize(from, height);
  m_after->setPosition(to, 0.0F);
  m_after->setSize(width - to, height);
  m_frame->setPosition(from, 0.0F);
  m_frame->setSize(to - from, height);
}

// ---- the panel
// -------------------------------------------------------------------------------------------------------

void RecordingTrim::build() {
  const float s = uiScale();
  const float padding = Tokens::componentRecordingTrimPadding * s;
  const float control = Tokens::sizeControlM * s;
  m_root = ui::node({});
  m_root->addChild(
      ui::column({
          .out = &m_card,
          .align = FlexAlign::Stretch,
          .gap = padding,
          .padding = padding,
          .fill = colorSpecFromRole(materialRole(), Style::islandGlass().tint),
          .radius = Style::scaledRadius(Tokens::radiusR20, s),
      })
  );
  m_card->addChild(
      ui::row(
          {.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .height = control},
          ui::label({
              .text = i18n::tr("recording.trim.title"),
              .fontSize = Tokens::typeBody.size * s,
              .fontWeight = FontWeight::SemiBold,
              .color = colorSpecFromRole(ColorRole::Label1),
              .flexGrow = 1.0F,
          }),
          ui::segmented({
              .options =
                  std::vector<ui::SegmentedOption>{
                      {.label = i18n::tr("recording.trim.video")}, {.label = i18n::tr("recording.trim.gif")}
                  },
              .selectedIndex = 0,
              .fontSize = Tokens::typeBody.size * s,
              .scale = s,
              .equalSegmentWidths = true,
              .height = control,
              .onChange = [this](
                              std::size_t index
                          ) { m_format = index == 0 ? recording::ExportFormat::Video : recording::ExportFormat::Gif; },
          }),
          ui::button({
              .text = i18n::tr("recording.trim.save"),
              .fontSize = Tokens::typeBody.size * s,
              .controlHeight = control,
              .variant = ButtonVariant::Primary,
              .radius = control * 0.5F,
              .onClick = [this] {
                // The whole of it as a video is what there is already.
                if (m_save && (m_from > 0.0 || m_to < 1.0 || m_format == recording::ExportFormat::Gif)) {
                  const auto at = [this](double share) {
                    return std::chrono::nanoseconds(
                        static_cast<std::int64_t>(share * static_cast<double>(m_recording.length.count()))
                    );
                  };
                  m_savedPart = true;
                  m_save(m_recording.file, {.from = at(m_from), .to = at(m_to)}, m_format);
                }
                DeferredCall::callLaterIfAlive(m_alive, [this] { close(); });
              },
          })
      )
  );
  auto strip = ui::node({.width = stripWidth(), .height = Tokens::componentRecordingTrimStrip * s});
  m_strip = strip.get();
  const float radius = Style::scaledRadius(Tokens::radiusR8, s);
  strip->addChild(ui::image({.out = &m_film, .fit = ImageFit::Stretch, .radius = radius}));
  const auto dim = [&](Box** out) {
    return ui::box({.out = out, .fill = colorSpecFromRole(ColorRole::Scrim), .radius = radius});
  };
  strip->addChild(dim(&m_before));
  strip->addChild(dim(&m_after));
  strip->addChild(
      ui::box({
          .out = &m_frame,
          .fill = clearColorSpec(),
          .border = colorSpecFromRole(ColorRole::Warning),
          .borderWidth = Tokens::componentRecordingTrimFrame * s,
          .radius = radius,
      })
  );
  auto area = std::make_unique<InputArea>();
  area->setCursorShape(CursorShape::EwResize);
  area->setOnPress([this](const InputArea::PointerData& data) {
    if (data.button != BTN_LEFT) {
      return;
    }
    if (!data.pressed) {
      m_grab = Grab::None;
      return;
    }
    // An end within reach, else the part between them. A press outside brings the nearer end.
    const double at = shareAt(data.localX);
    const double reach = static_cast<double>(Tokens::componentRecordingTrimHandle * uiScale() / stripWidth());
    const double toFrom = std::abs(at - m_from);
    const double toTo = std::abs(at - m_to);
    if (toFrom > reach && toTo > reach && at > m_from && at < m_to) {
      m_grab = Grab::Both;
      m_grabOffset = at - m_from;
      return;
    }
    m_grab = toFrom < toTo ? Grab::From : Grab::To;
    const double end = m_grab == Grab::From ? m_from : m_to;
    m_grabOffset = std::abs(at - end) <= reach ? at - end : 0.0;
    drag(data.localX);
  });
  area->setOnMotion([this](const InputArea::PointerData& data) {
    if (m_grab != Grab::None) {
      drag(data.localX);
    }
  });
  m_area = static_cast<InputArea*>(strip->addChild(std::move(area)));
  m_card->addChild(std::move(strip));

  m_glassConn = bindIslandTone(m_root, [this] {
    if (m_surface != nullptr) {
      m_surface->requestLayout();
    }
  });
  m_surface->setSceneRoot(m_root.get());
  m_root->setAnimationManager(&m_animations);
  m_inputDispatcher.setSceneRoot(m_root.get());
  m_inputDispatcher.setCursorShapeCallback([this](std::uint32_t serial, CursorShape shape) {
    m_wayland->setCursorShape(serial, std::to_underlying(shape));
  });
}

void RecordingTrim::prepareFrame() {
  if (m_surface == nullptr || m_surface->width() == 0 || m_surface->height() == 0) {
    return;
  }
  m_renderContext->makeCurrent(m_surface->renderTarget());
  Renderer& renderer = m_surface->renderTarget().renderer();
  UiPhaseScope layoutPhase(UiPhase::Layout);
  const auto width = static_cast<float>(m_surface->width());
  const auto height = static_cast<float>(m_surface->height());
  const bool first = m_root == nullptr;
  if (first) {
    build();
  }
  if (std::exchange(m_pixelsChanged, false)) {
    m_film->setSourceRaw(
        renderer, m_pixels.data(), m_pixels.size(), m_pixelWidth, m_pixelHeight, m_pixelWidth * 4, PixmapFormat::RGBA
    );
  }
  m_root->setSize(width, height);
  m_card->setSize(width, height);
  m_card->layout(renderer);
  placeStrip();
  const glass::Material material = Style::islandGlass();
  const bool compositorTint = m_surface->setGlassCard(
      GlassCard{
          .rect = GlassRect::from({0, 0, static_cast<int>(width), static_cast<int>(height)}),
          .radius = Style::scaledRadius(Tokens::radiusR20, uiScale()),
          .material = material,
          .node = m_card,
          .role = glass::Role::Notice,
          .shadow = true,
          .inkRoot = m_card,
      }
  );
  m_card->setFill(compositorTint ? clearColorSpec() : colorSpecFromRole(materialRole(), material.tint));
  m_glass.apply(*m_surface, GlassSurface::Kind::Shape);
  if (first) {
    m_glass.set(Property::Scale, scalar(Tokens::motionFaceScale));
    m_glass.set(Property::Opacity, scalar(0.0));
    m_glass.animate(Property::Scale, DskSurfaceClient::Curve::SpringOpen, scalar(1.0));
    m_glass.animate(Property::Opacity, DskSurfaceClient::Curve::SpringEffects, scalar(1.0));
  }
}

bool RecordingTrim::onPointerEvent(const PointerEvent& event) {
  if (m_surface == nullptr || m_root == nullptr || event.nativeSurface != m_surface->wlSurface()) {
    return false;
  }
  const auto x = static_cast<float>(event.sx);
  const auto y = static_cast<float>(event.sy);
  switch (event.type) {
  case PointerEvent::Type::Enter:
    m_timeout.stop();
    m_inputDispatcher.pointerEnter(x, y, event.serial);
    break;
  case PointerEvent::Type::Leave:
    m_inputDispatcher.pointerLeave();
    leave();
    break;
  case PointerEvent::Type::Motion:
    m_inputDispatcher.pointerMotion(x, y, 0);
    break;
  case PointerEvent::Type::Button:
    m_inputDispatcher.pointerButton(x, y, event.button, event.pressed, event.serial, event.time, event.touch);
    break;
  case PointerEvent::Type::Axis:
    break;
  }
  if (m_surface != nullptr && (m_root->paintDirty() || m_root->layoutDirty())) {
    m_surface->requestRedraw();
  }
  return true;
}
