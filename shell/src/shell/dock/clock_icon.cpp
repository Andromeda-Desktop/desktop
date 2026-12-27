#include "shell/dock/clock_icon.h"

#include "core/files/resource_paths.h"
#include "render/core/renderer.h"
#include "ui/builders.h"
#include "ui/controls/image.h"

#include <ctime>
#include <filesystem>
#include <memory>
#include <numbers>

namespace shell::dock {

  std::string clockFacePath(const std::string& iconPath) {
    if (!iconPath.ends_with("/hicolor/scalable/apps/dev.andromeda.Time.svg")) {
      return {};
    }
    std::error_code ec;
    for (const char* part : {"dock/clock-face.svg", "dock/clock-hour.svg", "dock/clock-minute.svg"}) {
      if (!std::filesystem::is_regular_file(paths::assetPath(part), ec)) {
        return {};
      }
    }
    return paths::assetPath("dock/clock-face.svg").string();
  }

  ClockHands addClockHands(
      Renderer& renderer, Image& face, float size, int decodeSize, const std::optional<ColorSpec>& tint,
      const std::function<void()>& ready
  ) {
    const auto add = [&](const char* asset) {
      auto hand = ui::image({.width = size, .height = size});
      hand->setHitTestVisible(false);
      hand->setAppIconColorization(tint);
      if (ready) {
        hand->setAsyncReadyCallback(ready);
      }
      hand->load(renderer, paths::assetPath(asset).string(), {.targetSize = decodeSize, .mipmap = true});
      return static_cast<Image*>(face.addChild(std::move(hand)));
    };
    ClockHands hands;
    hands.hour = add("dock/clock-hour.svg");
    hands.minute = add("dock/clock-minute.svg");
    syncClockHands(hands);
    return hands;
  }

  bool syncClockHands(const ClockHands& hands) {
    if (hands.hour == nullptr || hands.minute == nullptr) {
      return false;
    }
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    constexpr float kTurn = 2.0F * std::numbers::pi_v<float>;
    const float minute = static_cast<float>(local.tm_min) / 60.0F;
    const float hour = (static_cast<float>(local.tm_hour % 12) + minute) / 12.0F;
    const bool moved = hands.minute->rotation() != minute * kTurn || hands.hour->rotation() != hour * kTurn;
    hands.hour->setRotation(hour * kTurn);
    hands.minute->setRotation(minute * kTurn);
    return moved;
  }

} // namespace shell::dock
