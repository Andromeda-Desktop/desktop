#pragma once

#include "config/widget_setting_value.h"
#include "shell/desktop/cards/card_model.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace desktop_cards {

  enum class PhotoShow : std::uint8_t {
    One,
    Album,
    Daily,
  };

  struct PhotoPoint {
    float x = 0.0F;
    float y = 0.0F;

    bool operator==(const PhotoPoint&) const = default;
  };

  struct PhotoRect {
    float x = 0.0F;
    float y = 0.0F;
    float width = 0.0F;
    float height = 0.0F;

    bool operator==(const PhotoRect&) const = default;
  };

  struct PhotoRounded {
    float radius = 24.0F;

    bool operator==(const PhotoRounded&) const = default;
  };

  struct PhotoCircle {
    bool operator==(const PhotoCircle&) const = default;
  };

  struct PhotoArch {
    float bottomRadius = 24.0F;

    bool operator==(const PhotoArch&) const = default;
  };

  struct PhotoPill {
    bool operator==(const PhotoPill&) const = default;
  };

  // A hand-drawn outline with points normalized to [0, 1] across the card box.
  struct PhotoOutline {
    std::vector<PhotoPoint> points;

    bool operator==(const PhotoOutline&) const = default;
  };

  using PhotoShape = std::variant<PhotoRounded, PhotoCircle, PhotoArch, PhotoPill, PhotoOutline>;

  struct PhotoPathOp {
    enum class Kind : std::uint8_t { MoveTo, LineTo, QuadTo, CubicTo, Close };

    Kind kind = Kind::MoveTo;
    PhotoPoint c1;
    PhotoPoint c2;
    PhotoPoint to;

    bool operator==(const PhotoPathOp&) const = default;
  };

  // One mask path representation for every PhotoShape.
  struct PhotoMaskPath {
    PhotoRect bounds;
    std::vector<PhotoPathOp> ops;

    bool operator==(const PhotoMaskPath&) const = default;
  };

  // Crop centre in fractions of the image ([0, 1]) and zoom factor (>= 1).
  struct PhotoCrop {
    float cx = 0.5F;
    float cy = 0.5F;
    float zoom = 1.0F;

    bool operator==(const PhotoCrop&) const = default;
  };

  inline constexpr float kMinPhotoZoom = 1.0F;
  inline constexpr float kMaxPhotoZoom = 8.0F;
  inline constexpr float kPillWidthRatio = 0.625F;

  struct PhotoSettings {
    std::string path;
    PhotoShow show = PhotoShow::One;
    PhotoShape shape = PhotoRounded{};
    PhotoCrop crop;

    bool operator==(const PhotoSettings&) const = default;
  };

  enum class PhotoState : std::uint8_t {
    Empty,
    Photo,
    Missing,
    EmptyFolder,
  };

  // Pure parsing from persisted widget settings.
  [[nodiscard]] PhotoShow parsePhotoShow(std::string_view value);
  [[nodiscard]] PhotoShape parsePhotoShape(std::string_view value);
  [[nodiscard]] PhotoCrop parsePhotoCrop(std::string_view value);
  [[nodiscard]] PhotoSettings
  photoSettingsFrom(const std::unordered_map<std::string, WidgetSettingValue>& settings);

  // Builds the single mask path for any PhotoShape inside a `width` x `height` box.
  [[nodiscard]] PhotoMaskPath
  photoMaskPath(const PhotoShape& shape, float width, float height, float radiusScale = 1.0F);

  // Returns the draw rectangle of the image relative to the destination box (0, 0, destW, destH),
  // clamped so the image always covers the entire destination box.
  [[nodiscard]] PhotoRect
  clampPhotoCrop(PhotoCrop crop, int imageWidth, int imageHeight, float destWidth, float destHeight);

  // Pure calendar slot used to choose a photo for `album` (hour) or `daily` (day).
  [[nodiscard]] std::int64_t photoSlot(PhotoShow show, std::int64_t localDay, int localHour);

  // Chooses an index from a sorted list of `count` photos for `slot`.
  [[nodiscard]] std::optional<std::size_t> selectPhotoIndex(std::size_t count, PhotoShow show, std::int64_t slot);

  // Uses the system local timezone for `now`.
  [[nodiscard]] std::optional<std::size_t>
  choosePhotoIndex(std::size_t count, PhotoShow show, std::chrono::system_clock::time_point now);

  // Time until the next automatic photo change in local time; empty for `One`.
  [[nodiscard]] std::optional<std::chrono::milliseconds>
  nextPhotoChange(PhotoShow show, std::chrono::system_clock::time_point now);

  // Pure helper for testing midnight / hour / DST transitions.
  [[nodiscard]] std::chrono::milliseconds
  photoChangeDelay(std::chrono::system_clock::time_point now, std::chrono::system_clock::time_point target);

  // Empty/error notice for Missing and EmptyFolder; empty title otherwise.
  [[nodiscard]] CardNotice photoNotice(PhotoState state);

} // namespace desktop_cards
