#include "capture/capture_preview_ui.h"

#include "capture/capture_exclusion.h"
#include "compositors/compositor_platform.h"
#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "config/config_types.h"
#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/input/cursor_shape.h"
#include "core/input/keybind_matcher.h"
#include "core/ui_phase.h"
#include "design_tokens.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "protocols/uri.h"
#include "render/animation/motion_service.h"
#include "render/core/image_encoder.h"
#include "render/core/image_file_loader.h"
#include "render/core/renderer.h"
#include "render/render_context.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "tokens/capture.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/drag_and_drop.h"
#include "wayland/drag_icon_surface.h"
#include "wayland/layer_surface.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <fstream>
#include <linux/input-event-codes.h>
#include <stb/stb_image_resize2.h>
#include <utility>
#include <wayland-client-protocol.h>

namespace capture {
  namespace {

    using Property = DskSurfaceClient::Property;
    constexpr int kMaxBehindTabs = 2;
    constexpr int kPinHandleReach = 12;
    constexpr auto kPinHoverLeaveDelay = std::chrono::milliseconds(140);

    DskSurfaceClient::Value scalar(double v) { return {v, 0.0, 0.0, 0.0}; }

    std::string folderNameOf(const std::filesystem::path& path) {
      const std::filesystem::path parent = path.parent_path();
      return parent.has_filename() ? parent.filename().string() : parent.string();
    }

    bool fileExists(const std::filesystem::path& path) {
      if (path.empty()) {
        return false;
      }
      std::error_code ec;
      return std::filesystem::is_regular_file(path, ec);
    }

    std::string readFileBytes(const std::filesystem::path& path) {
      std::ifstream input(path, std::ios::binary);
      if (!input) {
        return {};
      }
      return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    }

    bool isPngFile(const std::filesystem::path& path) {
      std::string ext = path.extension().string();
      std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      return ext == ".png";
    }

    // Scales RGBA8 (non-premultiplied) to fit inside maxW x maxH, preserving aspect ratio without cropping.
    std::vector<std::uint8_t>
    scaleRgba(const std::uint8_t* src, int srcW, int srcH, int maxW, int maxH, int& outW, int& outH) {
      if (src == nullptr || srcW <= 0 || srcH <= 0 || maxW <= 0 || maxH <= 0) {
        outW = outH = 0;
        return {};
      }
      const double scale =
          std::min({1.0, static_cast<double>(maxW) / srcW, static_cast<double>(maxH) / srcH});
      outW = std::max(1, static_cast<int>(std::lround(srcW * scale)));
      outH = std::max(1, static_cast<int>(std::lround(srcH * scale)));
      if (outW == srcW && outH == srcH) {
        return std::vector<std::uint8_t>(src, src + static_cast<std::size_t>(srcW) * srcH * 4U);
      }
      std::vector<std::uint8_t> dst(static_cast<std::size_t>(outW) * outH * 4U);
      if (stbir_resize_uint8_srgb(
              src, srcW, srcH, srcW * 4, dst.data(), outW, outH, outW * 4, STBIR_RGBA
          )
          == nullptr) {
        outW = outH = 0;
        return {};
      }
      return dst;
    }

    // Resizes RGBA8 to the exact destination pixel size (for pin textures whose aspect is already matched).
    std::vector<std::uint8_t>
    resizeRgbaExact(const std::uint8_t* src, int srcW, int srcH, int dstW, int dstH) {
      if (src == nullptr || srcW <= 0 || srcH <= 0 || dstW <= 0 || dstH <= 0) {
        return {};
      }
      if (srcW == dstW && srcH == dstH) {
        return std::vector<std::uint8_t>(src, src + static_cast<std::size_t>(srcW) * srcH * 4U);
      }
      std::vector<std::uint8_t> dst(static_cast<std::size_t>(dstW) * dstH * 4U);
      if (stbir_resize_uint8_srgb(
              src, srcW, srcH, srcW * 4, dst.data(), dstW, dstH, dstW * 4, STBIR_RGBA
          )
          == nullptr) {
        return {};
      }
      return dst;
    }

    std::string bytesToString(const std::vector<std::uint8_t>& bytes) {
      return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    }

    std::string encodePictureToPng(const CapturePreviewUi::PictureSource& source) {
      if (source.png && !source.png->empty()) {
        return bytesToString(*source.png);
      }
      if (source.path && fileExists(*source.path)) {
        if (isPngFile(*source.path)) {
          return readFileBytes(*source.path);
        }
        auto loaded = loadImageFile(source.path->string());
        if (loaded && loaded->width > 0 && loaded->height > 0) {
          std::string error;
          const auto png = encodePng(loaded->rgba.data(), loaded->width, loaded->height, &error);
          return bytesToString(png);
        }
      }
      if (source.full && source.full->width > 0 && source.full->height > 0 && !source.full->rgba.empty()) {
        std::string error;
        const auto png = encodePng(source.full->rgba.data(), source.full->width, source.full->height, &error);
        return bytesToString(png);
      }
      return {};
    }

    std::optional<capture_preview::PinCorner>
    cornerAt(float x, float y, float width, float height, float reach) {
      // A small pin keeps a middle to move it by.
      const float reachX = std::min(reach, width / 3.0F);
      const float reachY = std::min(reach, height / 3.0F);
      const bool left = x <= reachX;
      const bool right = x >= width - reachX;
      const bool top = y <= reachY;
      const bool bottom = y >= height - reachY;
      if (top && left) {
        return capture_preview::PinCorner::TopLeft;
      }
      if (top && right) {
        return capture_preview::PinCorner::TopRight;
      }
      if (bottom && right) {
        return capture_preview::PinCorner::BottomRight;
      }
      if (bottom && left) {
        return capture_preview::PinCorner::BottomLeft;
      }
      return std::nullopt;
    }

    CursorShape cornerCursor(capture_preview::PinCorner corner) {
      switch (corner) {
      case capture_preview::PinCorner::TopLeft:
      case capture_preview::PinCorner::BottomRight:
        return CursorShape::NwseResize;
      case capture_preview::PinCorner::TopRight:
      case capture_preview::PinCorner::BottomLeft:
        return CursorShape::NeswResize;
      }
      return CursorShape::Default;
    }

  } // namespace

  struct CapturePreviewUi::PinView {
    capture_preview::PinId id = 0;
    // The card it was pinned from: a picture pinned before its file or its bytes exist takes them when they come.
    capture_preview::CardId card = 0;
    std::filesystem::path path;
    std::shared_ptr<const std::vector<std::uint8_t>> png;
    ScaledImage texture;
    bool textureDirty = false;
    bool texturePending = false;
    int textureReqW = 0;
    int textureReqH = 0;
    LatestRequest textureRequest;

    std::unique_ptr<LayerSurface> imageSurface;
    std::unique_ptr<Node> imageRoot;
    Image* image = nullptr;
    Box* frame = nullptr;
    AnimationManager imageAnimations;
    InputDispatcher imageInput;

    std::unique_ptr<LayerSurface> barSurface;
    GlassSurface barGlass;
    GlassInk barInk;
    std::unique_ptr<Node> barRoot;
    Flex* barCard = nullptr;
    Button* lockButton = nullptr;
    Button* copyButton = nullptr;
    Button* editButton = nullptr;
    Button* closeButton = nullptr;
    bool barBuiltLocked = false;
    float barBuiltScale = 0.0F;
    float barBuiltCornerScale = -1.0F;
    AnimationManager barAnimations;
    InputDispatcher barInput;

    bool imageHovered = false;
    bool barHovered = false;
    Timer hoverLeaveTimer;
    bool moving = false;
    std::optional<capture_preview::PinCorner> resizing;
    // Where the press was, on the surface. The compositor keeps a drag's coordinates in the place of the press, so
    // their difference is the pointer's travel however the surface moves.
    double grabX = 0.0;
    double grabY = 0.0;
    capture_preview::Point grabPlace;
    capture_preview::Size grabSize;
    int barX = 0;
    int barY = 0;
    int barW = 0;
    int barH = 0;
    std::string screenBuilt;
    // A closed event speaks for the surface it was set on only.
    LatestRequest surfaceRequest;
    LatestRequest barRequest;
  };

  CapturePreviewUi::CapturePreviewUi(
      WaylandConnection& wayland, CompositorPlatform& platform, ConfigService& config, Actions actions
  )
      : m_wayland(wayland), m_platform(platform), m_config(config), m_actions(std::move(actions)) {
    m_focusConn = m_wayland.keyboardFocusChanged().connect(
        [this](wl_surface* surface, bool entered) { onKeyboardFocus(surface, entered); }
    );
  }

  CapturePreviewUi::~CapturePreviewUi() { shutdown(); }

  void CapturePreviewUi::shutdown() {
    m_alive = std::make_shared<int>(0);
    m_deadlineTimer.stop();
    m_events.clear();
    m_focusConn = {};
    m_glassConn = {};
    m_dragIcon.reset();
    m_dragIconRoot.reset();
    destroyCardSurface();
    for (auto& [id, view] : m_pins) {
      destroyPinView(*view);
    }
    m_pins.clear();
    m_waitingPngReplies.clear();
    m_cardData.clear();
    m_fullPicture.reset();
    m_state = {};
  }

  capture_preview::TimeMs CapturePreviewUi::nowMs() noexcept {
    return static_cast<capture_preview::TimeMs>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count()
    );
  }

  float CapturePreviewUi::uiScale() const noexcept {
    return std::max(0.5F, accessibilitySettings(m_config.config()).uiScale);
  }

  bool CapturePreviewUi::reducedMotion() const noexcept {
    return !MotionService::instance().enabled() || MotionService::instance().reduced();
  }

  wl_output* CapturePreviewUi::outputForName(const std::string& name) const noexcept {
    for (const auto& out : m_wayland.outputs()) {
      if (out.output != nullptr && out.hasUsableGeometry() && out.connectorName == name) {
        return out.output;
      }
    }
    return nullptr;
  }

  wl_output* CapturePreviewUi::preferredOutput() const noexcept {
    if (wl_output* preferred = m_platform.preferredInteractiveOutput(); preferred != nullptr) {
      return preferred;
    }
    if (wl_output* last = m_wayland.lastPointerOutput(); last != nullptr) {
      return last;
    }
    for (const auto& out : m_wayland.outputs()) {
      if (out.output != nullptr && out.hasUsableGeometry()) {
        return out.output;
      }
    }
    return nullptr;
  }

  std::string CapturePreviewUi::focusedScreenName() const {
    wl_output* out = preferredOutput();
    if (out == nullptr) {
      return {};
    }
    for (const auto& entry : m_wayland.outputs()) {
      if (entry.output == out) {
        return entry.connectorName;
      }
    }
    return {};
  }

  capture_preview::Size CapturePreviewUi::screenSizeOf(const std::string& name) const noexcept {
    for (const auto& out : m_wayland.outputs()) {
      if (out.output != nullptr && out.hasUsableGeometry() && out.connectorName == name) {
        return {.width = out.effectiveLogicalWidth(), .height = out.effectiveLogicalHeight()};
      }
    }
    return {.width = 1280, .height = 720};
  }

  void CapturePreviewUi::added(
      capture_preview::CardId id, std::shared_ptr<const ScreencopyImage> image, double scale, bool copyPending,
      bool filePending, std::optional<std::string> copyError, std::string folderHint
  ) {
    if (id == 0 || image == nullptr || scale <= 0.0) {
      return;
    }
    const std::string screen = m_state.cards.empty() ? focusedScreenName() : m_state.screen;
    if (screen.empty()) {
      return;
    }
    m_fullPicture = std::make_pair(id, image);
    CardData data;
    data.id = id;
    data.folder = std::move(folderHint);
    m_cardData.insert_or_assign(id, std::move(data));

    feed(capture_preview::Added{
        .id = id,
        .size = {
            .width = std::max(1, static_cast<int>(std::lround(image->width / scale))),
            .height = std::max(1, static_cast<int>(std::lround(image->height / scale))),
        },
        .copyWanted = copyPending || copyError.has_value(),
        .fileWanted = filePending,
        .screen = screen,
        .now = nowMs(),
    });
    if (copyError.has_value()) {
      feed(capture_preview::Failed{.id = id, .leg = capture_preview::FailLeg::Copy, .reason = *copyError});
    }
    scheduleThumbnail(id, image, outputForName(m_state.screen));
    ensureCardSurface();
    if (m_cardSurface != nullptr) {
      m_cardSurface->requestLayout();
    }
  }

  void CapturePreviewUi::encoded(
      capture_preview::CardId id, bool copied, std::shared_ptr<const std::vector<std::uint8_t>> png
  ) {
    if (const auto it = m_cardData.find(id); it != m_cardData.end()) {
      if (png != nullptr && !png->empty()) {
        it->second.png = png;
      }
    }
    if (png != nullptr && !png->empty()) {
      answerPngWaiters(id, bytesToString(*png));
    }
    for (auto& [pinId, view] : m_pins) {
      if (view->card == id && png != nullptr && !png->empty()) {
        view->png = png;
      }
    }
    updatePinSources(id);
    if (copied) {
      feed(capture_preview::Copied{.id = id});
    }
    // Clipboard-only shots hold the compressed PNG instead of the full RGBA buffer.
    const auto cardIt = std::ranges::find(m_state.cards, id, &capture_preview::Card::id);
    if (cardIt != m_state.cards.end() && std::holds_alternative<capture_preview::FileOff>(cardIt->file)
        && png != nullptr && m_fullPicture && m_fullPicture->first == id) {
      m_fullPicture.reset();
    }
  }

  void CapturePreviewUi::saved(capture_preview::CardId id, const std::filesystem::path& path) {
    if (const auto it = m_cardData.find(id); it != m_cardData.end()) {
      it->second.path = path;
      it->second.folder = folderNameOf(path);
    }
    for (auto& [pinId, view] : m_pins) {
      if (view->card == id) {
        view->path = path;
      }
    }
    updatePinSources(id);
    // With no PNG from the encoder, a waiting send is answered from the file, also when its card is gone.
    if (m_waitingPngReplies.contains(id)) {
      BlockingPool::instance().run<std::string>(
          path, m_alive, [source = PictureSource{.path = path, .png = nullptr, .full = nullptr}] {
            return encodePictureToPng(source);
          },
          [this, id](std::string bytes) { answerPngWaiters(id, bytes); }
      );
    }
    feed(capture_preview::Saved{.id = id, .path = path.string()});
  }

  void CapturePreviewUi::failed(capture_preview::CardId id, capture_preview::FailLeg leg, const std::string& reason) {
    feed(capture_preview::Failed{.id = id, .leg = leg, .reason = reason});
    const auto cardIt = std::ranges::find(m_state.cards, id, &capture_preview::Card::id);
    if (leg == capture_preview::FailLeg::File || cardIt == m_state.cards.end()
        || std::holds_alternative<capture_preview::FileOff>(cardIt->file)) {
      answerPngWaiters(id, {});
    }
    // No file will come: the PNG, when there is one, is all that a card holds.
    const auto dataIt = m_cardData.find(id);
    if (leg == capture_preview::FailLeg::File && dataIt != m_cardData.end() && dataIt->second.png != nullptr
        && m_fullPicture && m_fullPicture->first == id) {
      m_fullPicture.reset();
    }
  }

  void CapturePreviewUi::updatePinSources(capture_preview::CardId card) {
    for (const capture_preview::Pin& pin : m_state.pins) {
      const auto it = m_pins.find(pin.id);
      if (it == m_pins.end() || it->second->card != card || it->second->imageSurface == nullptr) {
        continue;
      }
      requestPinTexture(pin.id, pin.size.width, pin.size.height, it->second->imageSurface->effectiveBufferScale());
    }
  }

  void CapturePreviewUi::feed(const capture_preview::Event& event) {
    m_events.push_back(event);
    if (m_feeding) {
      return;
    }
    m_feeding = true;
    while (!m_events.empty()) {
      const capture_preview::Event next = std::move(m_events.front());
      m_events.pop_front();
      capture_preview::Transition step = capture_preview::transition(std::move(m_state), next);
      m_state = std::move(step.state);
      for (const capture_preview::Effect& effect : step.effects) {
        runEffect(effect);
      }
      if (m_state.cards.empty()) {
        destroyCardSurface();
      } else if (m_cardSurface != nullptr) {
        m_cardSurface->requestLayout();
      }
    }
    m_feeding = false;
  }

  void CapturePreviewUi::runEffect(const capture_preview::Effect& effect) {
    std::visit(
        [this]<class E>(const E& e) {
          if constexpr (std::is_same_v<E, capture_preview::SetTimer>) {
            const capture_preview::TimeMs now = nowMs();
            const std::uint64_t wait = e.deadline > now ? e.deadline - now : 0;
            m_deadlineTimer.start(std::chrono::milliseconds(wait), [this] {
              feed(capture_preview::Deadline{.now = nowMs()});
            });
          } else if constexpr (std::is_same_v<E, capture_preview::CancelTimer>) {
            m_deadlineTimer.stop();
          } else if constexpr (std::is_same_v<E, capture_preview::BeginClose>) {
            beginCardClose();
          } else if constexpr (std::is_same_v<E, capture_preview::EndClose>) {
            endCardClose();
          } else if constexpr (std::is_same_v<E, capture_preview::ReleaseCard>) {
            m_cardData.erase(e.id);
            if (m_fullPicture && m_fullPicture->first == e.id) {
              m_fullPicture.reset();
            }
            if (m_shownFrontId == e.id) {
              m_shownFrontId = 0;
            }
          } else if constexpr (std::is_same_v<E, capture_preview::DropFullPicture>) {
            if (m_fullPicture && m_fullPicture->first == e.id) {
              m_fullPicture.reset();
            }
          } else if constexpr (std::is_same_v<E, capture_preview::MoveStack>) {
            releaseCardHolds();
            destroyCardSurface();
            ensureCardSurface();
          } else if constexpr (std::is_same_v<E, capture_preview::ShowPin>) {
            showPin(e.id);
          } else if constexpr (std::is_same_v<E, capture_preview::UpdatePin>) {
            const auto pinIt = std::ranges::find(m_state.pins, e.id, &capture_preview::Pin::id);
            const auto viewIt = m_pins.find(e.id);
            if (pinIt != m_state.pins.end() && viewIt != m_pins.end()) {
              syncPin(*viewIt->second, *pinIt);
            }
          } else if constexpr (std::is_same_v<E, capture_preview::ReleasePin>) {
            if (const auto it = m_pins.find(e.id); it != m_pins.end()) {
              destroyPinView(*it->second);
              m_pins.erase(it);
            }
          }
        },
        effect
    );
  }

  void CapturePreviewUi::answerPngWaiters(capture_preview::CardId id, const std::string& bytes) {
    const auto it = m_waitingPngReplies.find(id);
    if (it == m_waitingPngReplies.end()) {
      return;
    }
    auto waiters = std::move(it->second);
    m_waitingPngReplies.erase(it);
    for (const auto& reply : waiters) {
      reply(bytes);
    }
  }

  void CapturePreviewUi::resolvePngLater(capture_preview::CardId id, PngReply reply) {
    const auto cardIt = m_cardData.find(id);
    if (cardIt != m_cardData.end() && cardIt->second.png && !cardIt->second.png->empty()) {
      reply(bytesToString(*cardIt->second.png));
      return;
    }
    const auto stateIt = std::ranges::find(m_state.cards, id, &capture_preview::Card::id);
    if (stateIt != m_state.cards.end() && std::holds_alternative<capture_preview::FilePending>(stateIt->file)) {
      m_waitingPngReplies[id].push_back(std::move(reply));
      return;
    }
    if (cardIt != m_cardData.end() && stateIt != m_state.cards.end()
        && stateIt->copy.state == capture_preview::CopyState::Pending) {
      m_waitingPngReplies[id].push_back(std::move(reply));
      return;
    }
    PictureSource src = cardSource(id);
    if (!src.path && !src.png && !src.full) {
      reply({});
      return;
    }
    const std::filesystem::path file = src.path.value_or(std::filesystem::path());
    BlockingPool::instance().run<std::string>(
        file, m_alive, [src = std::move(src)] { return encodePictureToPng(src); },
        [reply = std::move(reply)](std::string bytes) { reply(bytes); }
    );
  }

  void CapturePreviewUi::scheduleThumbnail(
      capture_preview::CardId id, std::shared_ptr<const ScreencopyImage> image, wl_output* output
  ) {
    auto it = m_cardData.find(id);
    if (it == m_cardData.end() || it->second.thumbRequested || image == nullptr) {
      return;
    }
    it->second.thumbRequested = true;
    int bufScale = 1;
    if (output != nullptr) {
      for (const auto& entry : m_wayland.outputs()) {
        if (entry.output == output) {
          bufScale = std::max(1, static_cast<int>(std::ceil(entry.scale)));
          break;
        }
      }
    }
    const float s = uiScale();
    const int maxW = std::max(1, static_cast<int>(std::ceil(Tokens::componentCapturePreviewImageWidth * s))) * bufScale;
    const int maxH = std::max(1, static_cast<int>(std::ceil(Tokens::componentCapturePreviewImageHeight * s))) * bufScale;
    BlockingPool::instance().run<ScaledImage>(
        m_alive,
        [image = std::move(image), maxW, maxH] {
          ScaledImage out;
          out.rgba = scaleRgba(image->rgba.data(), image->width, image->height, maxW, maxH, out.width, out.height);
          return out;
        },
        [this, id](ScaledImage thumb) {
          const auto dataIt = m_cardData.find(id);
          if (dataIt == m_cardData.end()) {
            return;
          }
          dataIt->second.thumb = std::move(thumb);
          dataIt->second.thumbReady = true;
          dataIt->second.thumbDirty = true;
          if (m_cardSurface != nullptr && !m_state.cards.empty() && m_state.cards.front().id == id) {
            m_cardSurface->requestLayout();
          }
        }
    );
  }

  void CapturePreviewUi::hideForStill() {
    if (capture::canExcludeSurfaces() || m_hiddenForStill) {
      return;
    }
    m_hiddenForStill = true;
    // The surfaces stay mapped: an unmapped one leaves a fading copy that the picture would hold. setClickThrough
    // commits at once, so the transparency reaches the compositor before the still is asked for.
    if (m_cardSurface != nullptr) {
      m_cardFaded = m_cardGlass.setOpacity(0.0);
      m_cardSurface->setClickThrough(true);
    }
    for (auto& [id, view] : m_pins) {
      if (view->barSurface != nullptr) {
        (void)view->barGlass.setOpacity(0.0);
        view->barSurface->setClickThrough(true);
      }
    }
  }

  void CapturePreviewUi::showAfterStill() {
    if (!std::exchange(m_hiddenForStill, false)) {
      return;
    }
    if (m_cardSurface != nullptr) {
      m_cardSurface->setClickThrough(false);
      m_cardSurface->requestLayout();
    }
    for (const capture_preview::Pin& pin : m_state.pins) {
      if (const auto it = m_pins.find(pin.id); it != m_pins.end()) {
        if (it->second->barSurface != nullptr) {
          it->second->barSurface->setClickThrough(false);
        }
        syncPin(*it->second, pin);
      }
    }
  }

  void CapturePreviewUi::onSessionLocked() {
    m_cardPointerInside = false;
    feed(capture_preview::Locked{});
  }

  void CapturePreviewUi::onOutputChange() {
    std::string focused = focusedScreenName();
    capture_preview::Size focusedSize = screenSizeOf(focused);
    if (!m_state.screen.empty() && outputForName(m_state.screen) == nullptr) {
      feed(capture_preview::ScreenGone{
          .output = m_state.screen, .focusedScreen = focused, .focusedSize = focusedSize
      });
    }
    std::vector<std::string> pinScreens;
    for (const capture_preview::Pin& pin : m_state.pins) {
      if (std::ranges::find(pinScreens, pin.screen) == pinScreens.end()) {
        pinScreens.push_back(pin.screen);
      }
    }
    for (const std::string& screen : pinScreens) {
      if (outputForName(screen) == nullptr) {
        feed(capture_preview::ScreenGone{.output = screen, .focusedScreen = focused, .focusedSize = focusedSize});
      } else {
        feed(capture_preview::ScreenResized{.output = screen, .size = screenSizeOf(screen)});
      }
    }
    if (m_cardSurface != nullptr) {
      updateCardMargins();
      m_cardSurface->requestLayout();
    } else {
      ensureCardSurface();
    }
  }

  void CapturePreviewUi::onKeyboardFocus(wl_surface* surface, bool entered) {
    if (entered) {
      m_focusedSurface = surface;
    } else if (m_focusedSurface == surface) {
      m_focusedSurface = nullptr;
    }
    if (m_cardSurface != nullptr && surface == m_cardSurface->wlSurface()) {
      if (!entered) {
        feed(capture_preview::FocusOut{.now = nowMs()});
      }
      return;
    }
    if (PinView* view = pinViewOf(surface); view != nullptr && view->barSurface != nullptr
        && surface == view->barSurface->wlSurface()) {
      feed(capture_preview::PinFocus{.id = view->id, .focused = entered});
    }
  }

  // ---- preview card surface
  // -------------------------------------------------------------------------------------------

  void CapturePreviewUi::ensureCardSurface() {
    if (m_renderContext == nullptr || m_state.cards.empty()) {
      return;
    }
    if (m_cardSurface != nullptr) {
      return;
    }
    wl_output* output = outputForName(m_state.screen);
    if (output == nullptr) {
      output = preferredOutput();
    }
    if (output == nullptr) {
      return;
    }
    m_cardOutput = output;
    const float s = uiScale();
    const std::size_t behind = std::min<std::size_t>(kMaxBehindTabs, m_state.cards.size() - 1);
    const auto width = static_cast<std::uint32_t>(std::ceil(Tokens::componentCapturePreviewWidth * s));
    const auto height = static_cast<std::uint32_t>(
        std::ceil((Tokens::componentCapturePreviewHeight + static_cast<float>(behind) * Tokens::componentCapturePreviewStackStep) * s)
    );
    const CornerTaken taken = m_cornerTaken ? m_cornerTaken(output) : CornerTaken{};
    const auto marginRight = static_cast<std::int32_t>(std::lround(
        taken.right > 0.0F ? taken.right + Tokens::componentCaptureDockGap * s : Tokens::componentCapturePreviewMargin * s
    ));
    const auto marginBottom = static_cast<std::int32_t>(std::lround(
        taken.bottom > 0.0F ? taken.bottom + Tokens::componentCaptureDockGap * s : Tokens::componentCapturePreviewMargin * s
    ));
    m_cardSurface = std::make_unique<LayerSurface>(
        m_wayland,
        LayerSurfaceConfig{
            .nameSpace = "andromeda-screenshot-preview",
            .layer = LayerShellLayer::Overlay,
            .anchor = LayerShellAnchor::Bottom | LayerShellAnchor::Right,
            .width = width,
            .height = height,
            .exclusiveZone = -1,
            .marginRight = marginRight,
            .marginBottom = marginBottom,
            // The compositor focuses an on-demand surface as it maps; it becomes one when the pointer comes to it.
            .keyboard = LayerShellKeyboard::None,
            .defaultWidth = width,
            .defaultHeight = height,
            .prewarmBlur = true,
            // A notice takes its ink from what is behind it as it opens.
            .opening =
                OpeningGlass{
                    .role = glass::Role::Notice,
                    .rect = {0, static_cast<int>(height) - static_cast<int>(std::ceil(Tokens::componentCapturePreviewHeight * s)),
                             static_cast<int>(width), static_cast<int>(std::ceil(Tokens::componentCapturePreviewHeight * s))},
                },
        }
    );
    m_cardSurface->setRenderContext(m_renderContext);
    m_cardSurface->setAnimationManager(&m_cardAnimations);
    m_cardSurface->setAccessibleTitle(i18n::tr("capture.preview.title"));
    m_cardSurface->setConfigureCallback([this](std::uint32_t, std::uint32_t) { m_cardSurface->requestLayout(); });
    m_cardSurface->setPrepareFrameCallback([this](bool, bool) { prepareCardFrame(); });
    m_cardSurface->setClosedCallback([this, ticket = m_cardSurfaceRequest.begin()] {
      DeferredCall::callLaterIfAlive(m_alive, [this, ticket] {
        if (m_cardSurfaceRequest.current(ticket)) {
          releaseCardHolds();
          destroyCardSurface();
        }
      });
    });
    if (!m_cardSurface->initialize(output)) {
      m_cardSurface.reset();
      m_cardOutput = nullptr;
      return;
    }
    capture::excludeSurface(*m_cardSurface);
    m_cardAnimateOpen = true;
    m_cardFaded = false;
  }

  void CapturePreviewUi::releaseCardHolds() {
    const bool hovered = std::exchange(m_cardPointerInside, false);
    const bool focused = m_cardSurface != nullptr && m_focusedSurface == m_cardSurface->wlSurface();
    std::optional<capture_preview::CardId> closing;
    if (const auto* mode = std::get_if<capture_preview::Closing>(&m_state.mode)) {
      closing = mode->id;
    }
    if (hovered) {
      feed(capture_preview::PointerOut{.now = nowMs()});
    }
    if (focused) {
      m_focusedSurface = nullptr;
      feed(capture_preview::FocusOut{.now = nowMs()});
    }
    if (closing) {
      feed(capture_preview::CloseFinished{.id = *closing, .now = nowMs()});
    }
  }

  void CapturePreviewUi::destroyCardSurface() {
    if (m_cardSurface != nullptr && m_focusedSurface == m_cardSurface->wlSurface()) {
      m_focusedSurface = nullptr;
    }
    m_cardPointerInside = false;
    m_cardAnimations.cancelAll();
    m_glassConn = {};
    m_cardGlass.reset();
    m_cardInput.setSceneRoot(nullptr);
    if (m_cardSurface != nullptr) {
      if (m_renderContext != nullptr) {
        m_renderContext->makeCurrent(m_cardSurface->renderTarget());
      }
      (void)m_cardSurface->setGlassCards({});
      m_cardSurface->setSceneRoot(nullptr);
    }
    m_cardRoot.reset();
    m_cardSurface.reset();
    m_cardOutput = nullptr;
    m_backTabs.clear();
    m_card = nullptr;
    m_pictureWell = nullptr;
    m_picture = nullptr;
    m_pictureArea = nullptr;
    m_statusRow = nullptr;
    m_statusGlyph = nullptr;
    m_statusPrimary = nullptr;
    m_statusSecondary = nullptr;
    m_actionsRow = nullptr;
    m_copyButton = m_editButton = m_pinButton = m_closeButton = nullptr;
    m_builtBehind = 0;
    m_builtScale = 0.0F;
    m_builtCornerScale = -1.0F;
    m_shownFrontId = 0;
    m_cardPressed = false;
    m_cardFaded = false;
    m_cardAnimateOpen = false;
  }

  CornerTaken CapturePreviewUi::cornerReach(const wl_output* output) const noexcept {
    if (m_cardSurface == nullptr || m_cardOutput != output) {
      return {};
    }
    const float s = uiScale();
    const float stack = static_cast<float>(kMaxBehindTabs) * Tokens::componentCapturePreviewStackStep;
    return {
        .bottom = static_cast<float>(m_cardSurface->marginBottom()) + (Tokens::componentCapturePreviewHeight + stack) * s,
        .right = static_cast<float>(m_cardSurface->marginRight()) + Tokens::componentCapturePreviewWidth * s,
    };
  }

  void CapturePreviewUi::updateCardMargins() {
    if (m_cardSurface == nullptr || m_cardOutput == nullptr) {
      return;
    }
    const float s = uiScale();
    const CornerTaken taken = m_cornerTaken ? m_cornerTaken(m_cardOutput) : CornerTaken{};
    const auto marginRight = static_cast<std::int32_t>(std::lround(
        taken.right > 0.0F ? taken.right + Tokens::componentCaptureDockGap * s : Tokens::componentCapturePreviewMargin * s
    ));
    const auto marginBottom = static_cast<std::int32_t>(std::lround(
        taken.bottom > 0.0F ? taken.bottom + Tokens::componentCaptureDockGap * s : Tokens::componentCapturePreviewMargin * s
    ));
    m_cardSurface->setMargins(0, marginRight, marginBottom, 0);
  }

  void CapturePreviewUi::buildCardScene(float width, float height) {
    m_cardInput.setSceneRoot(nullptr);
    m_cardAnimations.cancelAll();
    if (m_cardSurface != nullptr) {
      (void)m_cardSurface->setGlassCards({});
    }
    m_backTabs.clear();
    const float s = uiScale();
    const std::size_t behind = m_state.cards.empty() ? 0 : std::min<std::size_t>(kMaxBehindTabs, m_state.cards.size() - 1);
    const float step = Tokens::componentCapturePreviewStackStep * s;
    const float cardW = Tokens::componentCapturePreviewWidth * s;
    const float cardH = Tokens::componentCapturePreviewHeight * s;
    const float cardTop = std::round(height - cardH);
    const float cardRadius = Style::scaledRadius(Tokens::componentCapturePreviewRadius, s);
    const float tabRadius = Style::scaledRadius(Tokens::radiusR16, s);

    m_cardRoot = ui::node({.width = width, .height = height});
    // Back tabs furthest-first so the nearer tab overlaps cleanly behind the front card.
    for (std::size_t i = behind; i >= 1; --i) {
      const float inset = static_cast<float>(i) * step;
      const float tabW = std::max(1.0F, cardW - 2.0F * inset);
      const float tabY = cardTop - inset;
      Box* tab = nullptr;
      m_cardRoot->addChild(ui::box({
          .out = &tab,
          .fill = colorSpecFromRole(materialRole(), Style::islandGlass().tint),
          .border = colorSpecFromRole(ColorRole::Stroke),
          .borderWidth = Style::borderWidth,
          .width = tabW,
          .height = step + tabRadius,
      }));
      tab->setRadii({tabRadius, tabRadius, 0.0F, 0.0F});
      tab->setPosition(std::round(inset), std::round(tabY));
      m_backTabs.push_back(tab);
    }

    const float pad = Tokens::componentCapturePreviewPadding * s;
    const float imgW = Tokens::componentCapturePreviewImageWidth * s;
    const float imgH = Tokens::componentCapturePreviewImageHeight * s;
    const float imgRadius = Style::scaledRadius(Tokens::componentCapturePreviewImageRadius, s);
    auto card = ui::column({
        .out = &m_card,
        .align = FlexAlign::Stretch,
        .gap = pad,
        .padding = pad,
        .fill = colorSpecFromRole(materialRole(), Style::islandGlass().tint),
        .radius = cardRadius,
        .width = cardW,
        .height = cardH,
    });
    card->setPosition(0.0F, cardTop);
    card->setAccessible({.role = AccessibleRole::Panel, .name = i18n::tr("capture.preview.title")});

    auto well = ui::box({
        .out = &m_pictureWell,
        .fill = colorSpecFromRole(ColorRole::Fill1),
        .border = colorSpecFromRole(ColorRole::Stroke),
        .borderWidth = Style::borderWidth,
        .radius = imgRadius,
        .width = imgW,
        .height = imgH,
    });
    well->addChild(ui::image({
        .out = &m_picture,
        .fit = ImageFit::Contain,
        .radius = imgRadius,
        .width = imgW,
        .height = imgH,
    }));
    auto area = ui::inputArea({
        .cursorShape = CursorShape::Pointer,
        .focusable = true,
        .width = imgW,
        .height = imgH,
    });
    area->setAccessible({.role = AccessibleRole::Button, .name = i18n::tr("capture.preview.mark-up"), .actionName = "press"});
    area->setOnKeyDown([this](const InputArea::KeyData& key) {
      if (key.pressed && !m_state.cards.empty()
          && KeybindMatcher::matches(KeybindAction::Validate, key.sym, key.modifiers)) {
        const capture_preview::CardId id = m_state.cards.front().id;
        DeferredCall::callLaterIfAlive(m_alive, [this, id] { editCard(id); });
      }
    });
    area->setOnPress([this](const InputArea::PointerData& data) {
      if (data.button != BTN_LEFT || m_state.cards.empty()) {
        return;
      }
      if (data.pressed) {
        m_cardPressed = true;
        m_pressX = data.localX;
        m_pressY = data.localY;
        m_pressSerial = data.serial;
        m_pressedCardId = m_state.cards.front().id;
      } else if (std::exchange(m_cardPressed, false) && m_pressedCardId == m_state.cards.front().id) {
        const capture_preview::CardId id = m_pressedCardId;
        DeferredCall::callLaterIfAlive(m_alive, [this, id] { editCard(id); });
      }
    });
    area->setOnMotion([this](const InputArea::PointerData& data) {
      if (!m_cardPressed || m_state.cards.empty() || m_pressedCardId != m_state.cards.front().id) {
        return;
      }
      if (std::hypot(data.localX - m_pressX, data.localY - m_pressY) >= Style::dragStartThreshold * uiScale()) {
        m_cardPressed = false;
        const capture_preview::CardId id = m_pressedCardId;
        DeferredCall::callLaterIfAlive(m_alive, [this, id] { startCardDrag(id); });
      }
    });
    m_pictureArea = static_cast<InputArea*>(well->addChild(std::move(area)));
    card->addChild(std::move(well));

    auto statusRow = ui::row({
        .out = &m_statusRow,
        .align = FlexAlign::Center,
        .gap = Tokens::spaceP8 * s,
        .height = Tokens::typeHeadline.line * s,
    });
    statusRow->setPadding(0.0F, Tokens::spaceP4 * s, 0.0F, Tokens::spaceP4 * s);
    statusRow->addChild(ui::glyph({
        .out = &m_statusGlyph,
        .glyph = "check",
        .glyphSize = Tokens::sizeSymbolInline * s,
        .color = colorSpecFromRole(ColorRole::Label1),
    }));
    statusRow->addChild(ui::label({
        .out = &m_statusPrimary,
        .fontSize = Tokens::typeHeadline.size * s,
        .fontWeight = FontWeight::SemiBold,
        .color = colorSpecFromRole(ColorRole::Label1),
        .maxLines = 1,
        .ellipsize = TextEllipsize::End,
    }));
    statusRow->addChild(ui::label({
        .out = &m_statusSecondary,
        .fontSize = Tokens::typeFootnote.size * s,
        .fontWeight = FontWeight::Medium,
        .color = colorSpecFromRole(ColorRole::Label2),
        .maxLines = 1,
        .ellipsize = TextEllipsize::End,
        .flexGrow = 1.0F,
    }));
    card->addChild(std::move(statusRow));

    const float btnSize = Tokens::componentCaptureButton * s;
    const float btnRadius = Style::scaledRadius(Tokens::componentCaptureButton * 0.5F * s);
    const auto makeAction = [&](Button** out, const char* glyph, const char* labelKey, std::function<void()> onClick) {
      const std::string label = i18n::tr(labelKey);
      auto button = ui::button({
          .out = out,
          .glyph = glyph,
          .glyphSize = Tokens::sizeSymbol * s,
          .controlHeight = btnSize,
          .variant = ButtonVariant::Ghost,
          .tooltip = label,
          .minWidth = btnSize,
          .minHeight = btnSize,
          .padding = 0.0F,
          .radius = btnRadius,
          .width = btnSize,
          .height = btnSize,
          .onClick = [this, onClick = std::move(onClick)] { DeferredCall::callLaterIfAlive(m_alive, onClick); },
      });
      button->setAccessible({.role = AccessibleRole::Button, .name = label, .actionName = "press"});
      return button;
    };
    auto actionsRow = ui::row({
        .out = &m_actionsRow,
        .align = FlexAlign::Center,
        .justify = FlexJustify::SpaceBetween,
        .width = imgW,
        .height = btnSize,
    });
    actionsRow->addChild(makeAction(&m_copyButton, "copy", "capture.preview.copy", [this] {
      if (!m_state.cards.empty()) {
        copyCard(m_state.cards.front().id);
      }
    }));
    actionsRow->addChild(makeAction(&m_editButton, "pencil", "capture.preview.mark-up", [this] {
      if (!m_state.cards.empty()) {
        editCard(m_state.cards.front().id);
      }
    }));
    actionsRow->addChild(makeAction(&m_pinButton, "pin", "capture.preview.pin", [this] {
      if (!m_state.cards.empty()) {
        pinCard(m_state.cards.front().id);
      }
    }));
    actionsRow->addChild(makeAction(&m_closeButton, "x", "capture.preview.close", [this] {
      if (!m_state.cards.empty()) {
        feed(capture_preview::Close{.id = m_state.cards.front().id, .now = nowMs()});
      }
    }));
    card->addChild(std::move(actionsRow));

    m_cardRoot->addChild(std::move(card));
    m_glassConn = bindIslandTone(m_cardRoot, [this] {
      if (m_cardSurface != nullptr) {
        m_cardSurface->requestLayout();
      }
    });
    m_cardSurface->setSceneRoot(m_cardRoot.get());
    m_cardRoot->setAnimationManager(&m_cardAnimations);
    m_cardInput.setSceneRoot(m_cardRoot.get());
    m_cardInput.setCursorShapeCallback([this](std::uint32_t serial, CursorShape shape) {
      m_wayland.setCursorShape(serial, std::to_underlying(shape));
    });
    m_builtBehind = behind;
    m_builtScale = s;
    m_builtCornerScale = Style::cornerRadiusScale();
    m_shownFrontId = 0;
  }

  void CapturePreviewUi::updateCardContent(float /*width*/, float /*height*/) {
    if (m_state.cards.empty() || m_card == nullptr) {
      return;
    }
    const capture_preview::Card& front = m_state.cards.front();
    const auto dataIt = m_cardData.find(front.id);
    Renderer& renderer = m_cardSurface->renderTarget().renderer();
    if (m_shownFrontId != front.id) {
      m_shownFrontId = front.id;
      if (dataIt != m_cardData.end() && dataIt->second.thumbReady && !dataIt->second.thumb.rgba.empty()) {
        m_picture->setSourceRaw(
            renderer, dataIt->second.thumb.rgba.data(), dataIt->second.thumb.rgba.size(), dataIt->second.thumb.width,
            dataIt->second.thumb.height, dataIt->second.thumb.width * 4, PixmapFormat::RGBA
        );
        dataIt->second.thumbDirty = false;
      } else {
        m_picture->clear(renderer);
      }
    } else if (dataIt != m_cardData.end() && std::exchange(dataIt->second.thumbDirty, false)
               && !dataIt->second.thumb.rgba.empty()) {
      m_picture->setSourceRaw(
          renderer, dataIt->second.thumb.rgba.data(), dataIt->second.thumb.rgba.size(), dataIt->second.thumb.width,
          dataIt->second.thumb.height, dataIt->second.thumb.width * 4, PixmapFormat::RGBA
      );
    }

    const std::string folder = dataIt != m_cardData.end() ? dataIt->second.folder : std::string();
    bool hasError = false;
    std::string primary;
    std::string secondary;
    switch (front.copy.state) {
    case capture_preview::CopyState::Done:
      primary = i18n::tr("capture.preview.copied");
      break;
    case capture_preview::CopyState::Pending:
      primary = i18n::tr("capture.preview.copying");
      break;
    case capture_preview::CopyState::Failed:
      primary = i18n::tr("capture.preview.not-copied");
      hasError = true;
      break;
    case capture_preview::CopyState::Off:
      break;
    }
    if (const auto* saved = std::get_if<capture_preview::FileSaved>(&front.file)) {
      const std::string where =
          i18n::tr("capture.preview.saved-in", "folder", folder.empty() ? folderNameOf(saved->path) : folder);
      if (primary.empty()) {
        primary = where;
      } else {
        secondary = where;
      }
    } else if (const auto* failed = std::get_if<capture_preview::FileFailed>(&front.file)) {
      hasError = true;
      const std::string message = failed->reason.empty()
          ? i18n::tr("capture.preview.not-saved-short")
          : i18n::tr("capture.preview.not-saved", "reason", failed->reason);
      if (primary.empty()) {
        primary = message;
      } else {
        secondary = message;
      }
    } else if (std::holds_alternative<capture_preview::FilePending>(front.file)) {
      const std::string saving = i18n::tr("capture.preview.saving");
      if (primary.empty()) {
        primary = saving;
      } else {
        secondary = saving;
      }
    }
    if (primary.empty() && front.copy.state == capture_preview::CopyState::Off
        && std::holds_alternative<capture_preview::FileGone>(front.file)) {
      primary = i18n::tr("capture.preview.not-saved-short");
      hasError = true;
    }
    m_statusGlyph->setGlyph(hasError ? "alert-triangle" : "check");
    m_statusGlyph->setColor(colorSpecFromRole(hasError ? ColorRole::DangerText : ColorRole::Label1));
    const float s = uiScale();
    const float innerW = std::max(
        1.0F,
        Tokens::componentCapturePreviewImageWidth * s - 2.0F * Tokens::spaceP4 * s - Tokens::sizeSymbolInline * s
            - Tokens::spaceP8 * s
    );
    m_statusPrimary->setMaxWidth(innerW);
    m_statusPrimary->setText(primary);
    const float primaryW =
        secondary.empty() ? innerW : static_cast<Node*>(m_statusPrimary)->measure(renderer, {}).width;
    m_statusSecondary->setMaxWidth(std::max(1.0F, innerW - primaryW - Tokens::spaceP8 * s));
    m_statusSecondary->setText(secondary);
    m_statusSecondary->setVisible(!secondary.empty());
  }

  void CapturePreviewUi::prepareCardFrame() {
    if (m_cardSurface == nullptr || m_renderContext == nullptr || m_state.cards.empty()) {
      return;
    }
    const float s = uiScale();
    const std::size_t behind = std::min<std::size_t>(kMaxBehindTabs, m_state.cards.size() - 1);
    const auto wantW = static_cast<std::uint32_t>(std::ceil(Tokens::componentCapturePreviewWidth * s));
    const auto wantH = static_cast<std::uint32_t>(
        std::ceil((Tokens::componentCapturePreviewHeight + static_cast<float>(behind) * Tokens::componentCapturePreviewStackStep) * s)
    );
    if (m_cardSurface->width() != wantW || m_cardSurface->height() != wantH) {
      m_cardSurface->requestSize(wantW, wantH);
      return;
    }
    const auto width = static_cast<float>(m_cardSurface->width());
    const auto height = static_cast<float>(m_cardSurface->height());
    if (width <= 0.0F || height <= 0.0F) {
      return;
    }
    m_renderContext->makeCurrent(m_cardSurface->renderTarget());
    Renderer& renderer = m_cardSurface->renderTarget().renderer();
    UiPhaseScope layoutPhase(UiPhase::Layout);
    if (m_cardRoot == nullptr || m_builtBehind != behind || m_builtScale != s
        || m_builtCornerScale != Style::cornerRadiusScale()) {
      buildCardScene(width, height);
    }
    updateCardContent(width, height);
    m_card->layout(renderer);

    const glass::Material material = Style::islandGlass();
    const float cardRadius = Style::scaledRadius(Tokens::componentCapturePreviewRadius, s);
    const float tabRadius = Style::scaledRadius(Tokens::radiusR16, s);
    std::vector<GlassCard> glassCards;
    for (Box* tab : m_backTabs) {
      glassCards.push_back(GlassCard{
          .rect = {tab->x(), tab->y(), tab->width(), tab->height()},
          .radius = GlassCorners{.radii = {tabRadius, tabRadius, 0.0F, 0.0F}},
          .material = material,
          .node = tab,
          .role = glass::Role::Notice,
          .shadow = false,
          .inkRoot = tab,
      });
    }
    glassCards.push_back(GlassCard{
        .rect = {m_card->x(), m_card->y(), m_card->width(), m_card->height()},
        .radius = cardRadius,
        .material = material,
        .node = m_card,
        .role = glass::Role::Notice,
        .shadow = true,
        .inkRoot = m_card,
    });
    const bool tinted = m_cardSurface->setGlassCards(glassCards);
    for (Box* tab : m_backTabs) {
      tab->setFill(tinted ? clearColorSpec() : colorSpecFromRole(materialRole(), material.tint));
    }
    m_card->setFill(tinted ? clearColorSpec() : colorSpecFromRole(materialRole(), material.tint));
    if (m_hiddenForStill) {
      m_cardSurface->setInputRegion({});
    } else {
      m_cardSurface->setInputRegion({InputRect{
          static_cast<int>(std::floor(m_card->x())), static_cast<int>(std::floor(m_card->y())),
          static_cast<int>(std::ceil(m_card->width())), static_cast<int>(std::ceil(m_card->height())),
      }});
    }
    m_cardGlass.apply(*m_cardSurface, GlassSurface::Kind::Shape);
    if (m_hiddenForStill) {
      m_cardFaded = m_cardGlass.setOpacity(0.0);
    } else if (std::exchange(m_cardAnimateOpen, false)) {
      m_cardFaded = false;
      if (reducedMotion()) {
        m_cardGlass.set(Property::Opacity, scalar(0.0));
        m_cardGlass.animate(Property::Opacity, DskSurfaceClient::Curve::SpringEffects, scalar(1.0));
      } else {
        m_cardGlass.set(Property::Scale, scalar(Tokens::motionFaceScale));
        m_cardGlass.set(Property::Opacity, scalar(0.0));
        m_cardGlass.animate(Property::Scale, DskSurfaceClient::Curve::SpringOpen, scalar(1.0));
        m_cardGlass.animate(Property::Opacity, DskSurfaceClient::Curve::SpringEffects, scalar(1.0));
      }
    } else if (m_cardFaded && !std::holds_alternative<capture_preview::Closing>(m_state.mode)) {
      m_cardFaded = false;
      m_cardGlass.set(Property::Opacity, scalar(1.0));
    }
  }

  void CapturePreviewUi::beginCardClose() {
    if (m_state.cards.empty()) {
      return;
    }
    const capture_preview::CardId id = m_state.cards.front().id;
    if (m_cardSurface == nullptr) {
      feed(capture_preview::CloseFinished{.id = id, .now = nowMs()});
      return;
    }
    m_cardSurface->setInputRegion({});
    m_cardFaded = true;
    // A replaced fade ends the close too; the state drops the event when the card is already gone.
    const bool animated = m_cardGlass.animate(
        Property::Opacity, DskSurfaceClient::Curve::SpringEffectsFast, scalar(0.0),
        [this, alive = std::weak_ptr<int>(m_alive), id](DskSurfaceClient::EndReason) {
          if (alive.expired()) {
            return;
          }
          DeferredCall::callLaterIfAlive(m_alive, [this, id] {
            feed(capture_preview::CloseFinished{.id = id, .now = nowMs()});
          });
        }
    );
    if (!animated) {
      feed(capture_preview::CloseFinished{.id = id, .now = nowMs()});
    }
  }

  void CapturePreviewUi::endCardClose() {
    // Hidden for a still, it stays so: showAfterStill() raises it.
    if (m_cardSurface == nullptr || m_hiddenForStill) {
      return;
    }
    // From where the fade is, and at once: the next frame may wait for a new size. That frame takes input again.
    m_cardFaded = !m_cardGlass.animate(Property::Opacity, DskSurfaceClient::Curve::SpringEffects, scalar(1.0));
  }

  void CapturePreviewUi::startCardDrag(capture_preview::CardId id) {
    DragAndDrop* dnd = m_wayland.dragAndDrop();
    if (dnd == nullptr || m_cardSurface == nullptr || dnd->dragging()) {
      return;
    }
    const auto stateIt = std::ranges::find(m_state.cards, id, &capture_preview::Card::id);
    if (stateIt == m_state.cards.end()) {
      return;
    }
    std::optional<std::filesystem::path> validPath;
    if (const auto* saved = std::get_if<capture_preview::FileSaved>(&stateIt->file)) {
      if (fileExists(saved->path)) {
        validPath = saved->path;
      } else {
        feed(capture_preview::FileGoneEvent{.id = id});
      }
    }
    const auto dataIt = m_cardData.find(id);
    const bool hasPixels = (dataIt != m_cardData.end() && dataIt->second.png && !dataIt->second.png->empty())
        || std::holds_alternative<capture_preview::FilePending>(stateIt->file)
        || stateIt->copy.state == capture_preview::CopyState::Pending
        || (m_fullPicture && m_fullPicture->first == id);
    std::vector<std::string> mimes;
    if (validPath) {
      mimes.emplace_back(uri::kUriListMime);
    }
    if (validPath || hasPixels) {
      mimes.emplace_back("image/png");
    }
    if (mimes.empty()) {
      return;
    }

    m_dragIcon.reset();
    m_dragIconRoot.reset();
    if (dataIt != m_cardData.end() && dataIt->second.thumbReady && !dataIt->second.thumb.rgba.empty()
        && m_renderContext != nullptr) {
      const float s = uiScale();
      const auto iconW = static_cast<std::uint32_t>(std::max(1, static_cast<int>(std::ceil(Tokens::componentCapturePreviewImageWidth * 0.5F * s))));
      const auto iconH = static_cast<std::uint32_t>(std::max(1, static_cast<int>(std::ceil(Tokens::componentCapturePreviewImageHeight * 0.5F * s))));
      const int bufScale = std::max(1, static_cast<int>(std::ceil(m_cardSurface->effectiveBufferScale())));
      auto icon = std::make_unique<DragIconSurface>(m_wayland, iconW, iconH, bufScale);
      icon->setRenderContext(m_renderContext);
      m_dragIconRoot = ui::node({.width = static_cast<float>(iconW), .height = static_cast<float>(iconH)});
      Image* preview = nullptr;
      m_dragIconRoot->addChild(ui::image({
          .out = &preview,
          .fit = ImageFit::Contain,
          .radius = Style::scaledRadius(Tokens::radiusR8, s),
          .width = static_cast<float>(iconW),
          .height = static_cast<float>(iconH),
      }));
      icon->setPrepareFrameCallback(
          [this, raw = icon.get(), preview, thumb = dataIt->second.thumb, loaded = false](bool, bool) mutable {
            if (loaded || m_renderContext == nullptr) {
              return;
            }
            loaded = true;
            m_renderContext->makeCurrent(raw->renderTarget());
            preview->setSourceRaw(
                raw->renderTarget().renderer(), thumb.rgba.data(), thumb.rgba.size(), thumb.width, thumb.height,
                thumb.width * 4, PixmapFormat::RGBA
            );
          }
      );
      icon->setSceneRoot(m_dragIconRoot.get());
      if (icon->initialize()) {
        m_dragIcon = std::move(icon);
      }
    }

    feed(capture_preview::DragStarted{.id = id});
    const bool started = dnd->startDrag(
        m_cardSurface->wlSurface(), m_pressSerial,
        {
            .mimeTypes = std::move(mimes),
            .dataLater =
                [this, alive = std::weak_ptr<int>(m_alive), id, validPath](
                    const std::string& mime, PngReply reply
                ) {
                  if (alive.expired()) {
                    reply({});
                    return;
                  }
                  if (mime == uri::kUriListMime) {
                    if (validPath && fileExists(*validPath)) {
                      reply(uri::fileUri(validPath->native()) + "\r\n");
                    } else {
                      reply({});
                    }
                    return;
                  }
                  if (mime == "image/png") {
                    resolvePngLater(id, std::move(reply));
                    return;
                  }
                  reply({});
                },
            .actions = DragAndDrop::Copy,
            .icon = m_dragIcon != nullptr ? m_dragIcon->wlSurface() : nullptr,
            .finished =
                [this, alive = std::weak_ptr<int>(m_alive), id](std::uint32_t /*action*/, bool dropped) {
                  if (alive.expired()) {
                    return;
                  }
                  DeferredCall::callLaterIfAlive(m_alive, [this, id, dropped] {
                    m_dragIcon.reset();
                    m_dragIconRoot.reset();
                    feed(capture_preview::DragEnded{.id = id, .dropped = dropped, .now = nowMs()});
                  });
                },
        }
    );
    if (!started) {
      m_dragIcon.reset();
      m_dragIconRoot.reset();
      feed(capture_preview::DragEnded{.id = id, .dropped = false, .now = nowMs()});
    }
  }

  CapturePreviewUi::PictureSource CapturePreviewUi::cardSource(capture_preview::CardId id) {
    PictureSource out;
    if (const auto it = m_cardData.find(id); it != m_cardData.end()) {
      if (fileExists(it->second.path)) {
        out.path = it->second.path;
      }
      out.png = it->second.png;
    }
    if (m_fullPicture && m_fullPicture->first == id) {
      out.full = m_fullPicture->second;
    }
    return out;
  }

  void CapturePreviewUi::copyCard(capture_preview::CardId id) {
    if (m_actions.copy) {
      m_actions.copy(cardSource(id));
    }
  }

  void CapturePreviewUi::editCard(capture_preview::CardId id) {
    if (m_actions.edit) {
      m_actions.edit(cardSource(id));
    }
  }

  void CapturePreviewUi::pinCard(capture_preview::CardId id) {
    const auto stateIt = std::ranges::find(m_state.cards, id, &capture_preview::Card::id);
    if (stateIt == m_state.cards.end()) {
      return;
    }
    PictureSource src = cardSource(id);
    if (!src.path && !src.png && !src.full) {
      return;
    }
    const std::string screen = m_state.screen.empty() ? focusedScreenName() : m_state.screen;
    const capture_preview::Size screenSize = screenSizeOf(screen);
    const float s = uiScale();
    const int targetW = std::max(1, static_cast<int>(std::lround(Tokens::componentCapturePinWidth * s)));
    const capture_preview::Size aspect = stateIt->size.width > 0 && stateIt->size.height > 0
        ? stateIt->size
        : capture_preview::Size{360, 240};
    const capture_preview::Size pinSize = capture_preview::newPinSize(targetW, aspect, screenSize);
    const capture_preview::Point place{
        .x = std::max(0, (screenSize.width - pinSize.width) / 2),
        .y = std::max(0, (screenSize.height - pinSize.height) / 2),
    };
    const capture_preview::PinId pinId = m_nextPinId++;
    auto view = std::make_unique<PinView>();
    view->id = pinId;
    view->card = id;
    if (src.path) {
      view->path = *src.path;
    }
    view->png = src.png;
    if (const auto dataIt = m_cardData.find(id); dataIt != m_cardData.end() && dataIt->second.thumbReady) {
      view->texture = dataIt->second.thumb;
      view->textureDirty = true;
    }
    m_pins.emplace(pinId, std::move(view));
    feed(capture_preview::PinAdded{
        .id = pinId,
        .screen = screen,
        .place = place,
        .size = pinSize,
        .aspect = aspect,
        .screenSize = screenSize,
    });
  }

  // ---- pinned pictures
  // -----------------------------------------------------------------------------------------------

  void CapturePreviewUi::showPin(capture_preview::PinId id) {
    const auto pinIt = std::ranges::find(m_state.pins, id, &capture_preview::Pin::id);
    const auto viewIt = m_pins.find(id);
    if (pinIt == m_state.pins.end() || viewIt == m_pins.end() || m_renderContext == nullptr) {
      return;
    }
    PinView& view = *viewIt->second;
    wl_output* output = outputForName(pinIt->screen);
    if (output == nullptr) {
      output = preferredOutput();
    }
    if (output == nullptr) {
      return;
    }
    destroyPinView(view);
    view.screenBuilt = pinIt->screen;
    view.imageSurface = std::make_unique<LayerSurface>(
        m_wayland,
        LayerSurfaceConfig{
            .nameSpace = "andromeda-screenshot-pin",
            .layer = LayerShellLayer::Overlay,
            .anchor = LayerShellAnchor::Top | LayerShellAnchor::Left,
            .width = static_cast<std::uint32_t>(std::max(1, pinIt->size.width)),
            .height = static_cast<std::uint32_t>(std::max(1, pinIt->size.height)),
            .exclusiveZone = -1,
            .marginTop = pinIt->place.y,
            .marginLeft = pinIt->place.x,
            .keyboard = LayerShellKeyboard::None,
            .defaultWidth = static_cast<std::uint32_t>(std::max(1, pinIt->size.width)),
            .defaultHeight = static_cast<std::uint32_t>(std::max(1, pinIt->size.height)),
        }
    );
    view.imageSurface->setRenderContext(m_renderContext);
    view.imageSurface->setAnimationManager(&view.imageAnimations);
    view.imageSurface->setAccessibleTitle(i18n::tr("capture.preview.pin-title"));
    view.imageSurface->setConfigureCallback([&view](std::uint32_t, std::uint32_t) {
      if (view.imageSurface != nullptr) {
        view.imageSurface->requestLayout();
      }
    });
    view.imageSurface->setPrepareFrameCallback([this, &view](bool, bool) { preparePinImage(view); });
    view.imageSurface->setClosedCallback([this, id, ticket = view.surfaceRequest.begin()] {
      DeferredCall::callLaterIfAlive(m_alive, [this, id, ticket] {
        const auto closedView = m_pins.find(id);
        const auto closedPin = std::ranges::find(m_state.pins, id, &capture_preview::Pin::id);
        if (closedView == m_pins.end() || closedPin == m_state.pins.end()
            || !closedView->second->surfaceRequest.current(ticket)) {
          return;
        }
        // A screen that went takes the surface only: the pin moves to another screen.
        if (outputForName(closedPin->screen) == nullptr) {
          destroyPinView(*closedView->second);
          closedView->second->screenBuilt.clear();
        } else {
          feed(capture_preview::PinClosed{.id = id});
        }
      });
    });
    if (!view.imageSurface->initialize(output)) {
      view.imageSurface.reset();
      return;
    }
    double scale = 1.0;
    for (const auto& entry : m_wayland.outputs()) {
      if (entry.output == output) {
        scale = entry.scale;
        break;
      }
    }
    requestPinTexture(id, pinIt->size.width, pinIt->size.height, scale);
    syncPin(view, *pinIt);
  }

  void CapturePreviewUi::destroyPinBar(PinView& view) {
    view.barInput.setSceneRoot(nullptr);
    view.barAnimations.cancelAll();
    view.barGlass.reset();
    if (view.barSurface != nullptr) {
      (void)view.barSurface->setGlassCards({});
      view.barSurface->setSceneRoot(nullptr);
    }
    view.barRoot.reset();
    view.barSurface.reset();
    view.barCard = nullptr;
    view.lockButton = view.copyButton = view.editButton = view.closeButton = nullptr;
    view.barBuiltScale = 0.0F;
    view.barBuiltCornerScale = -1.0F;
    view.barHovered = false;
  }

  void CapturePreviewUi::destroyPinView(PinView& view) {
    view.hoverLeaveTimer.stop();
    destroyPinBar(view);
    view.imageInput.setSceneRoot(nullptr);
    view.imageAnimations.cancelAll();
    if (view.imageSurface != nullptr) {
      if (m_renderContext != nullptr) {
        m_renderContext->makeCurrent(view.imageSurface->renderTarget());
      }
      (void)view.imageSurface->setGlassCards({});
      view.imageSurface->setSceneRoot(nullptr);
    }
    view.imageRoot.reset();
    view.imageSurface.reset();
    view.image = nullptr;
    view.frame = nullptr;
    view.imageHovered = false;
    view.moving = false;
    view.resizing.reset();
  }

  void CapturePreviewUi::syncPin(PinView& view, const capture_preview::Pin& pin) {
    if (view.screenBuilt != pin.screen) {
      showPin(pin.id);
      return;
    }
    if (view.imageSurface != nullptr) {
      view.imageSurface->setMargins(pin.place.y, 0, 0, pin.place.x);
      if (view.imageSurface->width() != static_cast<std::uint32_t>(pin.size.width)
          || view.imageSurface->height() != static_cast<std::uint32_t>(pin.size.height)) {
        view.imageSurface->requestSize(
            static_cast<std::uint32_t>(std::max(1, pin.size.width)),
            static_cast<std::uint32_t>(std::max(1, pin.size.height))
        );
      }
      // Commits at once: a lock changes nothing else on this surface that would draw it.
      view.imageSurface->setClickThrough(!capture_preview::pinAcceptsPointer(pin));
    }
    if (capture_preview::pinBarShown(pin)) {
      if (m_hiddenForStill && view.barSurface == nullptr) {
        return;
      }
      ensurePinBar(view, pin);
      positionPinBar(view, pin);
      if (view.barSurface != nullptr) {
        view.barSurface->requestLayout();
      }
    } else {
      destroyPinBar(view);
    }
  }

  void CapturePreviewUi::preparePinImage(PinView& view) {
    if (view.imageSurface == nullptr || m_renderContext == nullptr) {
      return;
    }
    const auto width = static_cast<float>(view.imageSurface->width());
    const auto height = static_cast<float>(view.imageSurface->height());
    if (width <= 0.0F || height <= 0.0F) {
      return;
    }
    m_renderContext->makeCurrent(view.imageSurface->renderTarget());
    Renderer& renderer = view.imageSurface->renderTarget().renderer();
    const float s = uiScale();
    const float radius = Style::scaledRadius(Tokens::radiusR12, s);
    if (view.imageRoot == nullptr) {
      view.imageRoot = ui::node({.width = width, .height = height});
      view.imageRoot->addChild(ui::image({
          .out = &view.image,
          .fit = ImageFit::Stretch,
          .radius = radius,
          .width = width,
          .height = height,
      }));
      view.imageRoot->addChild(ui::box({
          .out = &view.frame,
          .fill = clearColorSpec(),
          .border = colorSpecFromRole(ColorRole::Stroke),
          .borderWidth = Style::borderWidth,
          .radius = radius,
          .width = width,
          .height = height,
      }));
      view.imageSurface->setSceneRoot(view.imageRoot.get());
      view.imageInput.setSceneRoot(view.imageRoot.get());
      view.textureDirty = !view.texture.rgba.empty();
    }
    view.imageRoot->setSize(width, height);
    view.image->setSize(width, height);
    view.image->setRadius(radius);
    view.frame->setSize(width, height);
    view.frame->setRadius(radius);
    if (std::exchange(view.textureDirty, false) && !view.texture.rgba.empty()) {
      view.image->setSourceRaw(
          renderer, view.texture.rgba.data(), view.texture.rgba.size(), view.texture.width, view.texture.height,
          view.texture.width * 4, PixmapFormat::RGBA
      );
    }
    // Shadow only behind the opaque picture.
    (void)view.imageSurface->setGlassCard(GlassCard{
        .rect = {0.0F, 0.0F, width, height},
        .radius = radius,
        .material = Style::islandGlass(),
        .node = view.imageRoot.get(),
        .role = glass::Role::Notice,
        .shadow = true,
        .inkRoot = view.imageRoot.get(),
    });
  }

  void CapturePreviewUi::ensurePinBar(PinView& view, const capture_preview::Pin& pin) {
    if (view.barSurface != nullptr && view.barBuiltLocked == pin.locked && view.barBuiltScale == uiScale()
        && view.barBuiltCornerScale == Style::cornerRadiusScale()) {
      return;
    }
    destroyPinBar(view);
    wl_output* output = outputForName(pin.screen);
    if (output == nullptr || m_renderContext == nullptr) {
      return;
    }
    const float s = uiScale();
    const float btn = Tokens::componentCapturePinBarButton * s;
    const float pad = Tokens::componentCapturePinBarPadding * s;
    const int count = pin.locked ? 1 : 4;
    view.barW = static_cast<int>(std::ceil(pad * 2.0F + btn * static_cast<float>(count)));
    view.barH = static_cast<int>(std::ceil(pad * 2.0F + btn));
    const capture_preview::Size scr = screenSizeOf(pin.screen);
    const float gap = Tokens::componentCapturePinBarGap * s;
    view.barX = std::clamp(pin.place.x + (pin.size.width - view.barW) / 2, 0, std::max(0, scr.width - view.barW));
    view.barY = std::clamp(
        pin.place.y + pin.size.height - static_cast<int>(std::lround(gap)) - view.barH, 0,
        std::max(0, scr.height - view.barH)
    );
    view.barSurface = std::make_unique<LayerSurface>(
        m_wayland,
        LayerSurfaceConfig{
            .nameSpace = "andromeda-screenshot-pin-bar",
            .layer = LayerShellLayer::Overlay,
            .anchor = LayerShellAnchor::Top | LayerShellAnchor::Left,
            .width = static_cast<std::uint32_t>(std::max(1, view.barW)),
            .height = static_cast<std::uint32_t>(std::max(1, view.barH)),
            .exclusiveZone = -1,
            .marginTop = view.barY,
            .marginLeft = view.barX,
            .keyboard = LayerShellKeyboard::None,
            .defaultWidth = static_cast<std::uint32_t>(std::max(1, view.barW)),
            .defaultHeight = static_cast<std::uint32_t>(std::max(1, view.barH)),
            .prewarmBlur = true,
        }
    );
    view.barSurface->setRenderContext(m_renderContext);
    view.barSurface->setAnimationManager(&view.barAnimations);
    view.barSurface->setAccessibleTitle(i18n::tr("capture.preview.pin-title"));
    view.barSurface->setConfigureCallback([&view](std::uint32_t, std::uint32_t) {
      if (view.barSurface != nullptr) {
        view.barSurface->requestLayout();
      }
    });
    view.barSurface->setPrepareFrameCallback([this, &view](bool, bool) { preparePinBar(view); });
    view.barSurface->setClosedCallback([this, id = pin.id, ticket = view.barRequest.begin()] {
      DeferredCall::callLaterIfAlive(m_alive, [this, id, ticket] {
        const auto closed = m_pins.find(id);
        if (closed != m_pins.end() && closed->second->barRequest.current(ticket)) {
          destroyPinBar(*closed->second);
        }
      });
    });
    if (!view.barSurface->initialize(output)) {
      view.barSurface.reset();
      return;
    }
    capture::excludeSurface(*view.barSurface);
    view.barBuiltLocked = pin.locked;
    view.barBuiltScale = s;
    view.barBuiltCornerScale = Style::cornerRadiusScale();
  }

  void CapturePreviewUi::positionPinBar(PinView& view, const capture_preview::Pin& pin) {
    if (view.barSurface == nullptr) {
      return;
    }
    const float s = uiScale();
    const capture_preview::Size scr = screenSizeOf(pin.screen);
    const float gap = Tokens::componentCapturePinBarGap * s;
    view.barX = std::clamp(pin.place.x + (pin.size.width - view.barW) / 2, 0, std::max(0, scr.width - view.barW));
    view.barY = std::clamp(
        pin.place.y + pin.size.height - static_cast<int>(std::lround(gap)) - view.barH, 0,
        std::max(0, scr.height - view.barH)
    );
    view.barSurface->setMargins(view.barY, 0, 0, view.barX);
  }

  void CapturePreviewUi::preparePinBar(PinView& view) {
    const auto pinIt = std::ranges::find(m_state.pins, view.id, &capture_preview::Pin::id);
    if (view.barSurface == nullptr || pinIt == m_state.pins.end() || m_renderContext == nullptr) {
      return;
    }
    const capture_preview::Pin& pin = *pinIt;
    const auto width = static_cast<float>(view.barSurface->width());
    const auto height = static_cast<float>(view.barSurface->height());
    if (width <= 0.0F || height <= 0.0F) {
      return;
    }
    m_renderContext->makeCurrent(view.barSurface->renderTarget());
    Renderer& renderer = view.barSurface->renderTarget().renderer();
    UiPhaseScope layoutPhase(UiPhase::Layout);
    const float s = uiScale();
    if (view.barRoot == nullptr) {
      const float btn = Tokens::componentCapturePinBarButton * s;
      const float pad = Tokens::componentCapturePinBarPadding * s;
      const float radius = Style::scaledRadius(height * 0.5F);
      view.barRoot = ui::node({.width = width, .height = height});
      auto card = ui::row({
          .out = &view.barCard,
          .align = FlexAlign::Center,
          .gap = 0.0F,
          .padding = pad,
          .fill = colorSpecFromRole(materialRole(), Style::islandGlass().tint),
          .radius = radius,
          .width = width,
          .height = height,
      });
      const auto makeBtn = [&](Button** out, const char* glyph, const char* labelKey, std::function<void()> onClick) {
        const std::string label = i18n::tr(labelKey);
        auto b = ui::button({
            .out = out,
            .glyph = glyph,
            .glyphSize = Tokens::sizeSymbolInline * s,
            .controlHeight = btn,
            .variant = ButtonVariant::Ghost,
            .tooltip = label,
            .minWidth = btn,
            .minHeight = btn,
            .padding = 0.0F,
            .radius = Style::scaledRadius(btn * 0.5F),
            .width = btn,
            .height = btn,
            .onClick = [this, onClick = std::move(onClick)] { DeferredCall::callLaterIfAlive(m_alive, onClick); },
        });
        b->setAccessible({.role = AccessibleRole::Button, .name = label, .actionName = "press"});
        return b;
      };
      const capture_preview::PinId id = view.id;
      card->addChild(makeBtn(
          &view.lockButton, pin.locked ? "lock-open" : "lock",
          pin.locked ? "capture.preview.unlock" : "capture.preview.lock",
          [this, id] { feed(capture_preview::PinLockToggled{.id = id}); }
      ));
      if (!pin.locked) {
        card->addChild(makeBtn(&view.copyButton, "copy", "capture.preview.copy", [this, id] { copyPin(id); }));
        card->addChild(makeBtn(&view.editButton, "pencil", "capture.preview.mark-up", [this, id] { editPin(id); }));
        card->addChild(makeBtn(&view.closeButton, "x", "capture.preview.close", [this, id] {
          feed(capture_preview::PinClosed{.id = id});
        }));
      }
      view.barRoot->addChild(std::move(card));
      view.barSurface->setSceneRoot(view.barRoot.get());
      view.barRoot->setAnimationManager(&view.barAnimations);
      view.barInput.setSceneRoot(view.barRoot.get());
      view.barInput.setCursorShapeCallback([this](std::uint32_t serial, CursorShape shape) {
        m_wayland.setCursorShape(serial, std::to_underlying(shape));
      });
    }
    view.barCard->layout(renderer);
    const glass::Material material = Style::islandGlass();
    const bool tinted = view.barSurface->setGlassCard(GlassCard{
        .rect = {0.0F, 0.0F, width, height},
        .radius = std::min(Style::scaledRadius(height * 0.5F), height * 0.5F),
        .material = material,
        .node = view.barCard,
        .role = glass::Role::Notice,
        .shadow = true,
        .inkRoot = view.barCard,
    });
    view.barCard->setFill(tinted ? clearColorSpec() : colorSpecFromRole(materialRole(), material.tint));
    view.barGlass.apply(*view.barSurface, GlassSurface::Kind::Shape);
    const float wantOpacity = (pin.locked && !view.barHovered && !pin.focused) ? Tokens::componentCapturePinLockOpacity : 1.0F;
    view.barCard->setOpacity(tinted ? 1.0F : wantOpacity);
    (void)view.barGlass.setOpacity(m_hiddenForStill ? 0.0 : tinted ? wantOpacity : 1.0);
    if (m_hiddenForStill) {
      view.barSurface->setInputRegion({});
    } else {
      updatePinBarInput(view, pin);
    }
  }

  void CapturePreviewUi::updatePinBarInput(PinView& view, const capture_preview::Pin& pin) {
    if (view.barSurface == nullptr) {
      return;
    }
    if (pin.locked && view.lockButton != nullptr) {
      view.barSurface->setInputRegion({InputRect{
          static_cast<int>(std::floor(view.lockButton->x())),
          static_cast<int>(std::floor(view.lockButton->y())),
          static_cast<int>(std::ceil(view.lockButton->width())),
          static_cast<int>(std::ceil(view.lockButton->height())),
      }});
    } else {
      view.barSurface->setInputRegion({InputRect{0, 0, view.barW, view.barH}});
    }
  }

  void CapturePreviewUi::requestPinTexture(capture_preview::PinId id, int width, int height, double scale) {
    const auto it = m_pins.find(id);
    if (it == m_pins.end() || width <= 0 || height <= 0) {
      return;
    }
    PinView& view = *it->second;
    const int pxW = std::max(1, static_cast<int>(std::lround(width * std::max(1.0, scale))));
    const int pxH = std::max(1, static_cast<int>(std::lround(height * std::max(1.0, scale))));
    if (view.textureReqW == pxW && view.textureReqH == pxH) {
      return;
    }
    PictureSource src = pinSource(view);
    if (!src.path && !src.png) {
      return;
    }
    view.textureReqW = pxW;
    view.textureReqH = pxH;
    const LatestRequest::Ticket ticket = view.textureRequest.begin();
    const std::filesystem::path file = src.path.value_or(std::filesystem::path());
    BlockingPool::instance().run<ScaledImage>(
        file, m_alive,
        [src = std::move(src), pxW, pxH] {
          ScaledImage out;
          std::expected<LoadedImageFile, std::string> loaded;
          if (src.path && fileExists(*src.path)) {
            loaded = loadImageFile(src.path->string());
          } else if (src.png && !src.png->empty()) {
            loaded = loadImageData(*src.png);
          } else {
            return out;
          }
          if (!loaded || loaded->width <= 0 || loaded->height <= 0) {
            return out;
          }
          out.rgba = resizeRgbaExact(loaded->rgba.data(), loaded->width, loaded->height, pxW, pxH);
          if (!out.rgba.empty()) {
            out.width = pxW;
            out.height = pxH;
          }
          return out;
        },
        [this, id, ticket](ScaledImage image) {
          const auto pinIt = m_pins.find(id);
          if (pinIt == m_pins.end() || !pinIt->second->textureRequest.current(ticket) || image.rgba.empty()) {
            return;
          }
          pinIt->second->texture = std::move(image);
          pinIt->second->textureDirty = true;
          if (pinIt->second->imageSurface != nullptr) {
            pinIt->second->imageSurface->requestLayout();
          }
        }
    );
  }

  void CapturePreviewUi::schedulePinHoverLeave(capture_preview::PinId id) {
    const auto it = m_pins.find(id);
    if (it == m_pins.end()) {
      return;
    }
    it->second->hoverLeaveTimer.start(kPinHoverLeaveDelay, [this, id] {
      const auto viewIt = m_pins.find(id);
      if (viewIt != m_pins.end() && !viewIt->second->imageHovered && !viewIt->second->barHovered) {
        feed(capture_preview::PinHover{.id = id, .inside = false});
      }
    });
  }

  CapturePreviewUi::PinView* CapturePreviewUi::pinViewOf(const wl_surface* surface) const noexcept {
    if (surface == nullptr) {
      return nullptr;
    }
    for (const auto& [id, view] : m_pins) {
      if ((view->imageSurface != nullptr && view->imageSurface->wlSurface() == surface)
          || (view->barSurface != nullptr && view->barSurface->wlSurface() == surface)) {
        return view.get();
      }
    }
    return nullptr;
  }

  CapturePreviewUi::PictureSource CapturePreviewUi::pinSource(const PinView& view) const {
    PictureSource src;
    if (fileExists(view.path)) {
      src.path = view.path;
    }
    src.png = view.png;
    return src;
  }

  void CapturePreviewUi::copyPin(capture_preview::PinId id) {
    if (const auto it = m_pins.find(id); it != m_pins.end() && m_actions.copy) {
      m_actions.copy(pinSource(*it->second));
    }
  }

  void CapturePreviewUi::editPin(capture_preview::PinId id) {
    if (const auto it = m_pins.find(id); it != m_pins.end() && m_actions.edit) {
      m_actions.edit(pinSource(*it->second));
    }
  }

  // ---- input dispatch
  // -------------------------------------------------------------------------------------------------

  bool CapturePreviewUi::ownsSurface(const wl_surface* surface) const noexcept {
    if (surface == nullptr) {
      return false;
    }
    if (m_cardSurface != nullptr && m_cardSurface->wlSurface() == surface) {
      return true;
    }
    return pinViewOf(surface) != nullptr;
  }

  bool CapturePreviewUi::onPointerEvent(const PointerEvent& event) {
    auto* wlSurface = static_cast<wl_surface*>(event.nativeSurface);
    if (m_cardSurface != nullptr && (event.surface == m_cardSurface.get() || wlSurface == m_cardSurface->wlSurface())) {
      const auto sx = static_cast<float>(event.sx);
      const auto sy = static_cast<float>(event.sy);
      switch (event.type) {
      case PointerEvent::Type::Enter:
        m_cardPointerInside = true;
        m_cardSurface->setKeyboardInteractivity(LayerShellKeyboard::OnDemand);
        feed(capture_preview::PointerIn{});
        m_cardInput.pointerEnter(sx, sy, event.serial);
        break;
      case PointerEvent::Type::Leave:
        m_cardPointerInside = false;
        m_cardPressed = false;
        m_cardInput.pointerLeave();
        feed(capture_preview::PointerOut{.now = nowMs()});
        break;
      case PointerEvent::Type::Motion:
        m_cardInput.pointerMotion(sx, sy, event.serial);
        break;
      case PointerEvent::Type::Button:
        (void)m_cardInput.pointerButton(sx, sy, event.button, event.pressed, event.serial, event.time, event.touch);
        break;
      case PointerEvent::Type::Axis:
        break;
      }
      if (m_cardSurface != nullptr && m_cardRoot != nullptr && (m_cardRoot->paintDirty() || m_cardRoot->layoutDirty())) {
        m_cardSurface->requestRedraw();
      }
      return true;
    }

    PinView* view = pinViewOf(wlSurface);
    if (view == nullptr) {
      return false;
    }
    const auto pinIt = std::ranges::find(m_state.pins, view->id, &capture_preview::Pin::id);
    if (pinIt == m_state.pins.end()) {
      return false;
    }
    // A copy: feed() replaces the state that pinIt points into.
    const capture_preview::Pin pin = *pinIt;
    const auto sx = static_cast<float>(event.sx);
    const auto sy = static_cast<float>(event.sy);
    if (view->barSurface != nullptr && wlSurface == view->barSurface->wlSurface()) {
      switch (event.type) {
      case PointerEvent::Type::Enter:
        view->hoverLeaveTimer.stop();
        view->barHovered = true;
        view->barSurface->setKeyboardInteractivity(LayerShellKeyboard::OnDemand);
        feed(capture_preview::PinHover{.id = view->id, .inside = true});
        view->barInput.pointerEnter(sx, sy, event.serial);
        if (pin.locked) {
          view->barSurface->requestLayout();
        }
        break;
      case PointerEvent::Type::Leave:
        view->barHovered = false;
        view->barInput.pointerLeave();
        schedulePinHoverLeave(view->id);
        if (pin.locked && view->barSurface != nullptr) {
          view->barSurface->requestLayout();
        }
        break;
      case PointerEvent::Type::Motion:
        view->barInput.pointerMotion(sx, sy, event.serial);
        break;
      case PointerEvent::Type::Button:
        (void)view->barInput.pointerButton(sx, sy, event.button, event.pressed, event.serial, event.time, event.touch);
        break;
      case PointerEvent::Type::Axis:
        break;
      }
      if (view->barSurface != nullptr && view->barRoot != nullptr
          && (view->barRoot->paintDirty() || view->barRoot->layoutDirty())) {
        view->barSurface->requestRedraw();
      }
      return true;
    }

    if (view->imageSurface != nullptr && wlSurface == view->imageSurface->wlSurface()) {
      // Also a locked pin: it loses the pointer when its input region empties.
      if (event.type == PointerEvent::Type::Leave) {
        view->imageHovered = false;
        if (!view->moving && !view->resizing) {
          schedulePinHoverLeave(view->id);
        }
        return true;
      }
      if (pin.locked) {
        return true;
      }
      const float reach = static_cast<float>(kPinHandleReach) * uiScale();
      const auto width = static_cast<float>(pin.size.width);
      const auto height = static_cast<float>(pin.size.height);
      switch (event.type) {
      case PointerEvent::Type::Enter:
        view->hoverLeaveTimer.stop();
        view->imageHovered = true;
        feed(capture_preview::PinHover{.id = view->id, .inside = true});
        break;
      case PointerEvent::Type::Motion:
        if (view->moving || view->resizing) {
          dragPin(*view, pin, event.sx, event.sy);
        } else {
          const auto corner = cornerAt(sx, sy, width, height, reach);
          m_wayland.setCursorShape(
              event.serial, std::to_underlying(corner ? cornerCursor(*corner) : CursorShape::Grab)
          );
        }
        break;
      case PointerEvent::Type::Button:
        if (event.button == BTN_LEFT) {
          if (event.pressed) {
            view->grabX = event.sx;
            view->grabY = event.sy;
            view->grabPlace = pin.place;
            view->grabSize = pin.size;
            view->resizing = cornerAt(sx, sy, width, height, reach);
            view->moving = !view->resizing.has_value();
            m_wayland.setCursorShape(
                event.serial,
                std::to_underlying(view->resizing ? cornerCursor(*view->resizing) : CursorShape::Grabbing)
            );
          } else {
            dropPin(*view, event.sx, event.sy);
          }
        }
        break;
      case PointerEvent::Type::Leave:
      case PointerEvent::Type::Axis:
        break;
      }
      return true;
    }
    return false;
  }

  void CapturePreviewUi::dragPin(PinView& view, const capture_preview::Pin& pin, double sx, double sy) {
    const int dx = static_cast<int>(std::lround(sx - view.grabX));
    const int dy = static_cast<int>(std::lround(sy - view.grabY));
    if (view.moving) {
      feed(capture_preview::PinMoved{
          .id = view.id,
          .screen = pin.screen,
          .place = {.x = view.grabPlace.x + dx, .y = view.grabPlace.y + dy},
          .screenSize = screenSizeOf(pin.screen),
      });
      return;
    }
    if (!view.resizing) {
      return;
    }
    const auto corner = *view.resizing;
    const bool left = corner == capture_preview::PinCorner::TopLeft || corner == capture_preview::PinCorner::BottomLeft;
    const bool top = corner == capture_preview::PinCorner::TopLeft || corner == capture_preview::PinCorner::TopRight;
    feed(capture_preview::PinResized{
        .id = view.id,
        .corner = corner,
        .requested = {
            .width = std::max(1, view.grabSize.width + (left ? -dx : dx)),
            .height = std::max(1, view.grabSize.height + (top ? -dy : dy)),
        },
        .screenSize = screenSizeOf(pin.screen),
    });
  }

  void CapturePreviewUi::dropPin(PinView& view, double sx, double sy) {
    const auto pinIt = std::ranges::find(m_state.pins, view.id, &capture_preview::Pin::id);
    if (pinIt == m_state.pins.end() || (!view.moving && !view.resizing)) {
      return;
    }
    dragPin(view, capture_preview::Pin(*pinIt), sx, sy);
    const bool resized = view.resizing.has_value();
    view.moving = false;
    view.resizing.reset();
    const auto dropped = std::ranges::find(m_state.pins, view.id, &capture_preview::Pin::id);
    if (resized && dropped != m_state.pins.end() && view.imageSurface != nullptr) {
      requestPinTexture(view.id, dropped->size.width, dropped->size.height, view.imageSurface->effectiveBufferScale());
    }
  }

  bool CapturePreviewUi::onKeyboardEvent(const KeyboardEvent& event) {
    if (!event.pressed) {
      return false;
    }
    if (m_cardSurface != nullptr && m_focusedSurface == m_cardSurface->wlSurface() && !m_state.cards.empty()) {
      if (KeybindMatcher::matches(KeybindAction::Cancel, event.sym, event.modifiers)) {
        feed(capture_preview::Close{.id = m_state.cards.front().id, .now = nowMs()});
        return true;
      }
      if (KeybindMatcher::matches(KeybindAction::TabNext, event.sym, event.modifiers)) {
        feed(capture_preview::FocusIn{});
        (void)m_cardInput.cycleTabFocus(false);
        return true;
      }
      if (KeybindMatcher::matches(KeybindAction::TabPrevious, event.sym, event.modifiers)) {
        feed(capture_preview::FocusIn{});
        (void)m_cardInput.cycleTabFocus(true);
        return true;
      }
      if (m_cardInput.focusedArea() != nullptr) {
        m_cardInput.keyEvent(event.sym, event.utf32, event.modifiers, event.pressed, event.preedit);
        return true;
      }
    }
    for (auto& [id, view] : m_pins) {
      if (view->barSurface != nullptr && m_focusedSurface == view->barSurface->wlSurface()) {
        if (KeybindMatcher::matches(KeybindAction::TabNext, event.sym, event.modifiers)) {
          (void)view->barInput.cycleTabFocus(false);
          return true;
        }
        if (KeybindMatcher::matches(KeybindAction::TabPrevious, event.sym, event.modifiers)) {
          (void)view->barInput.cycleTabFocus(true);
          return true;
        }
        if (KeybindMatcher::matches(KeybindAction::Cancel, event.sym, event.modifiers)) {
          feed(capture_preview::PinFocus{.id = id, .focused = false});
          return true;
        }
        if (view->barInput.focusedArea() != nullptr) {
          view->barInput.keyEvent(event.sym, event.utf32, event.modifiers, event.pressed, event.preedit);
          return true;
        }
      }
    }
    return false;
  }

} // namespace capture
