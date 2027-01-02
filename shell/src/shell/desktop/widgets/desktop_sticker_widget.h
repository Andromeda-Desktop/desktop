#pragma once

#include "core/latest_request.h"
#include "core/timer_manager.h"
#include "render/core/image_decoder.h"
#include "render/core/texture_handle.h"
#include "shell/desktop/desktop_widget.h"
#include "util/bounded_cache.h"

#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class Image;

class DesktopStickerWidget : public DesktopWidget {
public:
  DesktopStickerWidget(std::string imagePath, float opacity);
  ~DesktopStickerWidget() override;

  void create() override;
  void setGridBox(float width, float height) override { setBox(width, height); }
  void setShown(bool shown) override;
  [[nodiscard]] std::vector<Image*> pictures() const override { return {m_image}; }
  bool applySetting(
      const std::string& key, const WidgetSettingValue& value,
      const std::unordered_map<std::string, WidgetSettingValue>& allSettings, Renderer& renderer
  ) override;

private:
  struct AnimatedFrame {
    TextureHandle handle{};
    std::chrono::milliseconds duration{0};
  };

  void doLayout(Renderer& renderer) override;
  void doRebindRenderer(Renderer& renderer) override { m_renderer = &renderer; }
  void decodeAnimation();
  void showAnimation(Renderer& renderer);
  // While shown, waits for the next frame; while hidden, for the time to unload the others.
  void scheduleNextFrame();
  void onFrameTimer();
  void showCurrentFrame(Renderer& renderer);

  std::string m_imagePath;
  float m_opacity = 1.0F;
  Image* m_image = nullptr;
  bool m_loaded = false;
  bool m_shown = true;

  // Waits for the next layout, which uploads it.
  std::optional<DecodedRasterAnimation> m_decoded;
  LatestRequest m_decodeRequest;
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  // By frame index: the whole animation, or only the shown frame once the others are unloaded.
  BoundedCache<std::size_t, AnimatedFrame> m_frames;
  // Counts in the whole animation.
  std::size_t m_currentFrame = 0;
  Timer m_frameTimer;
  Renderer* m_renderer = nullptr;
};
