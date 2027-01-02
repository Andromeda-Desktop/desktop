#include "shell/desktop/widgets/desktop_sticker_widget.h"

#include "core/log.h"
#include "core/shared_worker.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "render/scene/node.h"
#include "ui/builders.h"
#include "util/file_utils.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <expected>
#include <memory>
#include <utility>

namespace {

  constexpr Logger kLog("desktop");
  constexpr float kDefaultStickerSize = 200.0F;
  constexpr int kMaxStickerGifFrames = 512;
  constexpr std::size_t kMaxStickerGifBytes = 96ULL * 1024 * 1024;
  constexpr auto kHiddenFramesKept = std::chrono::seconds(30);

  bool endsWithIgnoreCase(const std::string& s, const char* suffix) {
    const std::size_t n = std::strlen(suffix);
    if (s.size() < n) {
      return false;
    }
    for (std::size_t i = 0; i < n; ++i) {
      const char a = static_cast<char>(std::tolower(static_cast<unsigned char>(s[s.size() - n + i])));
      const char b = static_cast<char>(std::tolower(static_cast<unsigned char>(suffix[i])));
      if (a != b) {
        return false;
      }
    }
    return true;
  }

} // namespace

// The decoder stops after the frame that reaches its byte cap, so an animation is under twice that cap and no frame of a
// whole one leaves the cache.
DesktopStickerWidget::DesktopStickerWidget(std::string imagePath, float opacity)
    : m_imagePath(std::move(imagePath)), m_opacity(std::clamp(opacity, 0.0F, 1.0F)),
      m_frames(
          "desktop.sticker-frames", {.entries = kMaxStickerGifFrames, .bytes = 2 * kMaxStickerGifBytes},
          [](const AnimatedFrame& frame) {
            return static_cast<std::size_t>(frame.handle.width) * static_cast<std::size_t>(frame.handle.height) * 4;
          },
          [this](std::size_t&, AnimatedFrame& frame) {
            if (m_renderer != nullptr) {
              m_renderer->textureManager().unload(frame.handle);
            }
          }
      ) {}

DesktopStickerWidget::~DesktopStickerWidget() { m_frames.clear(); }

void DesktopStickerWidget::create() {
  auto rootNode = ui::node({});
  rootNode->setOpacity(m_opacity);

  auto image = ui::image({
      .out = &m_image,
      .fit = ImageFit::Contain,
  });
  // The sticker takes the picture's shape.
  image->setAsyncReadyCallback([this] {
    if (!isLayingOut()) {
      requestLayout();
    }
  });
  rootNode->addChild(std::move(image));
  setRoot(std::move(rootNode));
}

bool DesktopStickerWidget::applySetting(
    const std::string& key, const WidgetSettingValue& value,
    const std::unordered_map<std::string, WidgetSettingValue>& allSettings, Renderer& renderer
) {
  if (key == "opacity") {
    if (const auto* v = std::get_if<double>(&value)) {
      m_opacity = std::clamp(static_cast<float>(*v), 0.0F, 1.0F);
      if (root() != nullptr) {
        root()->setOpacity(m_opacity);
      }
      return true;
    }
    return false;
  }
  // The host's own (PictureDepth).
  if (key == "behind") {
    return true;
  }
  return DesktopWidget::applySetting(key, value, allSettings, renderer);
}

void DesktopStickerWidget::doLayout(Renderer& renderer) {
  if (m_image == nullptr || root() == nullptr) {
    return;
  }

  if (!m_loaded && !m_imagePath.empty()) {
    m_renderer = &renderer;
    m_loaded = true;
    // An animation shows its first picture until its frames are decoded.
    m_image->load(renderer, m_imagePath);
    if (endsWithIgnoreCase(m_imagePath, ".gif")) {
      decodeAnimation();
    }
  }
  if (m_decoded.has_value()) {
    showAnimation(renderer);
  }

  const float baseSize = kDefaultStickerSize * contentScale();
  float width = baseSize;
  float height = baseSize;

  if (m_image->hasImage()) {
    const float ar = m_image->aspectRatio();
    if (ar >= 1.0F) {
      height = baseSize / ar;
    } else {
      width = baseSize * ar;
    }
  }

  m_image->setSize(width, height);
  root()->setSize(width, height);
}

void DesktopStickerWidget::decodeAnimation() {
  using Decoded = std::expected<DecodedRasterAnimation, std::string>;
  SharedWorker::instance().post<Decoded>(
      m_alive,
      [path = m_imagePath]() -> Decoded {
        const std::vector<std::uint8_t> bytes = FileUtils::readBinaryFile(path);
        if (bytes.empty()) {
          return std::unexpected("the file cannot be read");
        }
        return decodeAnimatedGif(bytes.data(), bytes.size(), kMaxStickerGifFrames, kMaxStickerGifBytes);
      },
      [this, request = m_decodeRequest.begin()](Decoded decoded) {
        if (!m_decodeRequest.current(request)) {
          return;
        }
        if (!decoded) {
          kLog.warn("sticker: failed to decode GIF \"{}\": {}", m_imagePath, decoded.error());
          return;
        }
        if (decoded->truncated) {
          kLog.warn("sticker: GIF \"{}\" truncated at {} frames (resource cap)", m_imagePath, decoded->frames.size());
        }
        // The picture that is already up is all a single frame has to show.
        if (decoded->frames.size() > 1) {
          m_decoded = std::move(*decoded);
          requestLayout();
        }
      }
  );
}

void DesktopStickerWidget::showAnimation(Renderer& renderer) {
  const DecodedRasterAnimation decoded = *std::exchange(m_decoded, std::nullopt);
  // The frames on screen stay until the new ones are up.
  std::vector<AnimatedFrame> uploaded;
  uploaded.reserve(decoded.frames.size());
  for (const auto& frame : decoded.frames) {
    TextureHandle handle =
        renderer.textureManager().loadFromRgba(frame.rgba.data(), decoded.width, decoded.height, /*mipmap=*/false);
    if (handle.id == 0) {
      kLog.warn("sticker: GPU upload failed for GIF \"{}\"", m_imagePath);
      for (auto& done : uploaded) {
        renderer.textureManager().unload(done.handle);
      }
      return;
    }
    uploaded.push_back(AnimatedFrame{handle, std::chrono::milliseconds(frame.durationMs)});
  }

  m_frames.clear();
  for (std::size_t i = 0; i < uploaded.size(); ++i) {
    m_frames.put(i, uploaded[i]);
  }
  m_currentFrame %= uploaded.size();
  showCurrentFrame(renderer);
  scheduleNextFrame();
}

void DesktopStickerWidget::showCurrentFrame(Renderer& renderer) {
  m_image->setExternalTexture(renderer, m_frames.find(m_currentFrame)->handle);
}

void DesktopStickerWidget::setShown(bool shown) {
  if (m_shown == shown) {
    return;
  }
  m_shown = shown;
  m_frameTimer.stop();
  if (m_frames.size() != 1) {
    scheduleNextFrame();
  } else if (shown) {
    decodeAnimation();
  } else {
    m_decodeRequest.cancel();
    m_decoded.reset();
  }
}

void DesktopStickerWidget::scheduleNextFrame() {
  if (m_frames.size() <= 1) {
    return;
  }
  if (!m_shown) {
    // The shown frame is the one used last, so it is the one left.
    m_frameTimer.start(kHiddenFramesKept, [this] { m_frames.trim({.entries = 1}); });
    return;
  }
  const auto delay = m_frames.find(m_currentFrame)->duration;
  m_frameTimer.start(delay, [this] { onFrameTimer(); });
}

void DesktopStickerWidget::onFrameTimer() {
  if (m_frames.size() <= 1 || m_renderer == nullptr) {
    return;
  }
  m_currentFrame = (m_currentFrame + 1) % m_frames.size();
  showCurrentFrame(*m_renderer);
  requestRedraw();
  scheduleNextFrame();
}
