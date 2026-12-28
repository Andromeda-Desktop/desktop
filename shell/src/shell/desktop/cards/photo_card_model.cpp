#include "shell/desktop/cards/photo_card_model.h"

#include "i18n/i18n.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <ctime>

namespace desktop_cards {

  namespace {

    // Quarter-circle cubic Bezier constant: 4/3 * tan(pi/8).
    constexpr float kCircleKappa = 0.55228475F;

    std::string_view trim(std::string_view value) {
      while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front())) != 0) {
        value.remove_prefix(1);
      }
      while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back())) != 0) {
        value.remove_suffix(1);
      }
      return value;
    }

    std::optional<float> parseFiniteFloat(std::string_view value) {
      value = trim(value);
      if (value.empty()) {
        return std::nullopt;
      }
      float parsed = 0.0F;
      const char* end = value.data() + value.size();
      const auto [ptr, ec] = std::from_chars(value.data(), end, parsed);
      if (ec != std::errc{} || ptr != end || !std::isfinite(parsed)) {
        return std::nullopt;
      }
      return parsed;
    }

    std::string stringSetting(
        const std::unordered_map<std::string, WidgetSettingValue>& settings, const std::string& key
    ) {
      const auto it = settings.find(key);
      if (it == settings.end()) {
        return {};
      }
      if (const auto* value = std::get_if<std::string>(&it->second)) {
        return *value;
      }
      return {};
    }

    PhotoPathOp moveTo(float x, float y) { return {.kind = PhotoPathOp::Kind::MoveTo, .to = {x, y}}; }
    PhotoPathOp lineTo(float x, float y) { return {.kind = PhotoPathOp::Kind::LineTo, .to = {x, y}}; }
    PhotoPathOp quadTo(float cx, float cy, float x, float y) {
      return {.kind = PhotoPathOp::Kind::QuadTo, .c1 = {cx, cy}, .to = {x, y}};
    }
    PhotoPathOp cubicTo(float c1x, float c1y, float c2x, float c2y, float x, float y) {
      return {.kind = PhotoPathOp::Kind::CubicTo, .c1 = {c1x, c1y}, .c2 = {c2x, c2y}, .to = {x, y}};
    }
    PhotoPathOp closePath() { return {.kind = PhotoPathOp::Kind::Close}; }

    // Mockup corner() squircle path (desktop-widgets-glass.js).
    PhotoMaskPath squirclePath(const PhotoRect& rect, float radius) {
      const float x = rect.x;
      const float y = rect.y;
      const float w = std::max(0.0F, rect.width);
      const float h = std::max(0.0F, rect.height);
      const float halfMin = std::min(w, h) * 0.5F;
      const float r = std::clamp(std::isfinite(radius) ? radius : 0.0F, 0.0F, halfMin);
      const bool fullRound = r >= halfMin - 0.1F;
      const float c = fullRound ? r : std::min(r * 1.18F, halfMin);
      const float k = fullRound ? 0.4477F * r : c * 0.36F;
      return {
          .bounds = {x, y, w, h},
          .ops = {
              moveTo(x + c, y),
              lineTo(x + w - c, y),
              cubicTo(x + w - k, y, x + w, y + k, x + w, y + c),
              lineTo(x + w, y + h - c),
              cubicTo(x + w, y + h - k, x + w - k, y + h, x + w - c, y + h),
              lineTo(x + c, y + h),
              cubicTo(x + k, y + h, x, y + h - k, x, y + h - c),
              lineTo(x, y + c),
              cubicTo(x, y + k, x + k, y, x + c, y),
              closePath(),
          },
      };
    }

    PhotoMaskPath archPath(float w, float h, float bottomRadius) {
      const float halfW = w * 0.5F;
      const float rBot = std::clamp(std::isfinite(bottomRadius) ? bottomRadius : 0.0F, 0.0F, std::min(halfW, h * 0.5F));
      const float rTop = std::min(halfW, std::max(0.0F, h - rBot));
      const float kTop = rTop * kCircleKappa;
      return {
          .bounds = {0.0F, 0.0F, w, h},
          .ops = {
              moveTo(0.0F, h - rBot),
              lineTo(0.0F, rTop),
              cubicTo(0.0F, rTop - kTop, rTop - kTop, 0.0F, rTop, 0.0F),
              lineTo(w - rTop, 0.0F),
              cubicTo(w - rTop + kTop, 0.0F, w, rTop - kTop, w, rTop),
              lineTo(w, h - rBot),
              quadTo(w, h, w - rBot, h),
              lineTo(rBot, h),
              quadTo(0.0F, h, 0.0F, h - rBot),
              closePath(),
          },
      };
    }

    PhotoMaskPath outlinePath(const PhotoOutline& outline, float w, float h, float radiusScale) {
      std::vector<PhotoPoint> pts;
      pts.reserve(outline.points.size());
      float minX = w;
      float minY = h;
      float maxX = 0.0F;
      float maxY = 0.0F;
      for (const PhotoPoint& pt : outline.points) {
        if (!std::isfinite(pt.x) || !std::isfinite(pt.y)) {
          continue;
        }
        const float px = std::clamp(pt.x, 0.0F, 1.0F) * w;
        const float py = std::clamp(pt.y, 0.0F, 1.0F) * h;
        minX = std::min(minX, px);
        minY = std::min(minY, py);
        maxX = std::max(maxX, px);
        maxY = std::max(maxY, py);
        pts.push_back({px, py});
      }
      if (pts.size() < 3 || maxX - minX < 1.0F || maxY - minY < 1.0F) {
        return squirclePath({0.0F, 0.0F, w, h}, 24.0F * radiusScale);
      }
      std::vector<PhotoPathOp> ops;
      ops.reserve(pts.size() + 1);
      ops.push_back(moveTo(pts.front().x, pts.front().y));
      for (std::size_t i = 1; i < pts.size(); ++i) {
        ops.push_back(lineTo(pts[i].x, pts[i].y));
      }
      ops.push_back(closePath());
      return {.bounds = {minX, minY, maxX - minX, maxY - minY}, .ops = std::move(ops)};
    }

    std::int64_t localDayNumber(const std::tm& tm) {
      const std::chrono::year_month_day ymd{
          std::chrono::year{tm.tm_year + 1900},
          std::chrono::month{static_cast<unsigned>(tm.tm_mon + 1)},
          std::chrono::day{static_cast<unsigned>(tm.tm_mday)},
      };
      return std::chrono::sys_days{ymd}.time_since_epoch().count();
    }

    std::tm toLocalTm(std::chrono::system_clock::time_point now) {
      const std::time_t raw = std::chrono::system_clock::to_time_t(now);
      std::tm out{};
      localtime_r(&raw, &out);
      return out;
    }

    float sanitizeCropCenter(float value) { return std::isfinite(value) ? std::clamp(value, 0.0F, 1.0F) : 0.5F; }

    float sanitizeCropZoom(float value) {
      return std::isfinite(value) ? std::clamp(value, kMinPhotoZoom, kMaxPhotoZoom) : kMinPhotoZoom;
    }

    PhotoCrop parseCropMap(const WidgetSettingStringMap& map) {
      PhotoCrop crop;
      if (const auto it = map.find("x"); it != map.end()) {
        if (const auto parsed = parseFiniteFloat(it->second)) {
          crop.cx = sanitizeCropCenter(*parsed);
        }
      }
      if (const auto it = map.find("y"); it != map.end()) {
        if (const auto parsed = parseFiniteFloat(it->second)) {
          crop.cy = sanitizeCropCenter(*parsed);
        }
      }
      if (const auto it = map.find("zoom"); it != map.end()) {
        if (const auto parsed = parseFiniteFloat(it->second)) {
          crop.zoom = sanitizeCropZoom(*parsed);
        }
      }
      return crop;
    }

  } // namespace

  PhotoShow parsePhotoShow(std::string_view value) {
    if (value == "album") {
      return PhotoShow::Album;
    }
    if (value == "daily") {
      return PhotoShow::Daily;
    }
    return PhotoShow::One;
  }

  PhotoShape parsePhotoShape(std::string_view value) {
    if (value == "circle") {
      return PhotoCircle{};
    }
    if (value == "arch") {
      return PhotoArch{};
    }
    if (value == "pill") {
      return PhotoPill{};
    }
    return PhotoRounded{};
  }

  PhotoCrop parsePhotoCrop(std::string_view value) {
    PhotoCrop crop;
    const std::size_t first = value.find(',');
    if (first == std::string_view::npos) {
      return crop;
    }
    const std::size_t second = value.find(',', first + 1);
    if (second == std::string_view::npos) {
      return crop;
    }
    const auto cx = parseFiniteFloat(value.substr(0, first));
    const auto cy = parseFiniteFloat(value.substr(first + 1, second - first - 1));
    const auto zoom = parseFiniteFloat(value.substr(second + 1));
    if (cx) {
      crop.cx = sanitizeCropCenter(*cx);
    }
    if (cy) {
      crop.cy = sanitizeCropCenter(*cy);
    }
    if (zoom) {
      crop.zoom = sanitizeCropZoom(*zoom);
    }
    return crop;
  }

  PhotoSettings
  photoSettingsFrom(const std::unordered_map<std::string, WidgetSettingValue>& settings) {
    PhotoSettings out{
        .path = stringSetting(settings, "path"),
        .show = parsePhotoShow(stringSetting(settings, "show")),
        .shape = parsePhotoShape(stringSetting(settings, "shape")),
        .crop = {},
    };
    if (const auto it = settings.find("crop"); it != settings.end()) {
      if (const auto* text = std::get_if<std::string>(&it->second)) {
        out.crop = parsePhotoCrop(*text);
      } else if (const auto* map = std::get_if<WidgetSettingStringMap>(&it->second)) {
        out.crop = parseCropMap(*map);
      }
    }
    return out;
  }

  PhotoMaskPath photoMaskPath(const PhotoShape& shape, float width, float height, float radiusScale) {
    const float w = std::max(0.0F, width);
    const float h = std::max(0.0F, height);
    const float scale = std::isfinite(radiusScale) && radiusScale > 0.0F ? radiusScale : 1.0F;
    return std::visit(
        [w, h, scale](const auto& variant) -> PhotoMaskPath {
          using T = std::decay_t<decltype(variant)>;
          if constexpr (std::is_same_v<T, PhotoRounded>) {
            return squirclePath({0.0F, 0.0F, w, h}, variant.radius * scale);
          } else if constexpr (std::is_same_v<T, PhotoCircle>) {
            const float side = std::min(w, h);
            return squirclePath({(w - side) * 0.5F, (h - side) * 0.5F, side, side}, side * 0.5F);
          } else if constexpr (std::is_same_v<T, PhotoArch>) {
            return archPath(w, h, variant.bottomRadius * scale);
          } else if constexpr (std::is_same_v<T, PhotoPill>) {
            if (w > h) {
              return squirclePath({0.0F, 0.0F, w, h}, h * 0.5F);
            }
            const float pillW = w * kPillWidthRatio;
            return squirclePath({(w - pillW) * 0.5F, 0.0F, pillW, h}, pillW * 0.5F);
          } else {
            return outlinePath(variant, w, h, scale);
          }
        },
        shape
    );
  }

  PhotoRect clampPhotoCrop(PhotoCrop crop, int imageWidth, int imageHeight, float destWidth, float destHeight) {
    const float iw = static_cast<float>(imageWidth);
    const float ih = static_cast<float>(imageHeight);
    if (!(iw > 0.0F) || !(ih > 0.0F) || !(destWidth > 0.0F) || !(destHeight > 0.0F)) {
      return {0.0F, 0.0F, std::max(0.0F, destWidth), std::max(0.0F, destHeight)};
    }
    const float zoom = sanitizeCropZoom(crop.zoom);
    const float baseScale = std::max(destWidth / iw, destHeight / ih);
    const float drawW = iw * baseScale * zoom;
    const float drawH = ih * baseScale * zoom;
    const float halfW = std::min(0.5F, (destWidth / drawW) * 0.5F);
    const float halfH = std::min(0.5F, (destHeight / drawH) * 0.5F);
    const float cx = std::clamp(sanitizeCropCenter(crop.cx), halfW, 1.0F - halfW);
    const float cy = std::clamp(sanitizeCropCenter(crop.cy), halfH, 1.0F - halfH);
    return {
        .x = destWidth * 0.5F - cx * drawW,
        .y = destHeight * 0.5F - cy * drawH,
        .width = drawW,
        .height = drawH,
    };
  }

  std::int64_t photoSlot(PhotoShow show, std::int64_t localDay, int localHour) {
    switch (show) {
    case PhotoShow::One:
      return 0;
    case PhotoShow::Album:
      return localDay * 24 + static_cast<std::int64_t>(std::clamp(localHour, 0, 23));
    case PhotoShow::Daily:
      return localDay;
    }
    return 0;
  }

  std::optional<std::size_t> selectPhotoIndex(std::size_t count, PhotoShow show, std::int64_t slot) {
    if (count == 0) {
      return std::nullopt;
    }
    if (show == PhotoShow::One || count == 1) {
      return 0;
    }
    const auto n = static_cast<std::int64_t>(count);
    return static_cast<std::size_t>(((slot % n) + n) % n);
  }

  std::optional<std::size_t>
  choosePhotoIndex(std::size_t count, PhotoShow show, std::chrono::system_clock::time_point now) {
    if (count == 0) {
      return std::nullopt;
    }
    const std::tm local = toLocalTm(now);
    return selectPhotoIndex(count, show, photoSlot(show, localDayNumber(local), local.tm_hour));
  }

  std::chrono::milliseconds
  photoChangeDelay(std::chrono::system_clock::time_point now, std::chrono::system_clock::time_point target) {
    if (target <= now) {
      return std::chrono::milliseconds{1000};
    }
    const auto delta = std::chrono::ceil<std::chrono::milliseconds>(target - now);
    return std::max(std::chrono::milliseconds{1}, delta);
  }

  std::optional<std::chrono::milliseconds>
  nextPhotoChange(PhotoShow show, std::chrono::system_clock::time_point now) {
    if (show == PhotoShow::One) {
      return std::nullopt;
    }
    std::tm next = toLocalTm(now);
    next.tm_min = 0;
    next.tm_sec = 0;
    next.tm_isdst = -1;
    if (show == PhotoShow::Album) {
      next.tm_hour += 1;
    } else {
      next.tm_hour = 0;
      next.tm_mday += 1;
    }
    const std::time_t rawTarget = std::mktime(&next);
    if (rawTarget == static_cast<std::time_t>(-1)) {
      return show == PhotoShow::Album ? std::chrono::hours{1} : std::chrono::hours{24};
    }
    auto target = std::chrono::system_clock::from_time_t(rawTarget);
    if (target <= now) {
      target = show == PhotoShow::Album ? now + std::chrono::hours{1} : now + std::chrono::hours{24};
    }
    return photoChangeDelay(now, target);
  }

  CardNotice photoNotice(PhotoState state) {
    switch (state) {
    case PhotoState::Missing:
      return {
          .symbol = "photo",
          .title = i18n::tr("desktop-widgets.cards.photo.missing"),
          .line = {},
          .button = i18n::tr("desktop-widgets.cards.photo.choose-another"),
      };
    case PhotoState::EmptyFolder:
      return {
          .symbol = "photo",
          .title = i18n::tr("desktop-widgets.cards.photo.empty-folder"),
          .line = {},
          .button = i18n::tr("desktop-widgets.cards.photo.choose-another"),
      };
    case PhotoState::Empty:
    case PhotoState::Photo:
      return {};
    }
    return {};
  }

} // namespace desktop_cards
