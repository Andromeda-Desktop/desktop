#include "shell/desktop/cards/photo_card_model.h"
#include "tests/test_main.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <iostream>
#include <limits>
#include <string>
#include <unordered_map>
#include <vector>

using namespace desktop_cards;

namespace {

  struct ScopedTz {
    std::string previous;
    bool had = false;

    explicit ScopedTz(const char* tz) {
      if (const char* old = std::getenv("TZ"); old != nullptr) {
        had = true;
        previous = old;
      }
      setenv("TZ", tz, 1);
      tzset();
    }

    ~ScopedTz() {
      if (had) {
        setenv("TZ", previous.c_str(), 1);
      } else {
        unsetenv("TZ");
      }
      tzset();
    }
  };

  int g_failures = 0;

  void check(bool condition, const std::string& message) {
    if (!condition) {
      std::cerr << "FAIL: " << message << '\n';
      ++g_failures;
    }
  }

  bool near(float a, float b, float eps = 0.01F) { return std::abs(a - b) <= eps; }

  std::chrono::system_clock::time_point makeLocal(int year, int month, int day, int hour, int min, int sec) {
    std::tm tm{};
    tm.tm_year = year - 1900;
    tm.tm_mon = month - 1;
    tm.tm_mday = day;
    tm.tm_hour = hour;
    tm.tm_min = min;
    tm.tm_sec = sec;
    tm.tm_isdst = -1;
    return std::chrono::system_clock::from_time_t(std::mktime(&tm));
  }

  void checkCovers(const PhotoRect& draw, float destW, float destH, const std::string& label) {
    check(draw.x <= 0.01F, label + ": left gap");
    check(draw.y <= 0.01F, label + ": top gap");
    check(draw.x + draw.width >= destW - 0.01F, label + ": right gap");
    check(draw.y + draw.height >= destH - 0.01F, label + ": bottom gap");
  }

  void testSettingsParsing() {
    check(parsePhotoShow("one") == PhotoShow::One, "show one");
    check(parsePhotoShow("album") == PhotoShow::Album, "show album");
    check(parsePhotoShow("daily") == PhotoShow::Daily, "show daily");
    check(parsePhotoShow("garbage") == PhotoShow::One, "show fallback");

    check(std::holds_alternative<PhotoRounded>(parsePhotoShape("rounded")), "shape rounded");
    check(std::holds_alternative<PhotoCircle>(parsePhotoShape("circle")), "shape circle");
    check(std::holds_alternative<PhotoArch>(parsePhotoShape("arch")), "shape arch");
    check(std::holds_alternative<PhotoPill>(parsePhotoShape("pill")), "shape pill");
    check(std::holds_alternative<PhotoRounded>(parsePhotoShape("unknown")), "shape fallback");

    const PhotoCrop valid = parsePhotoCrop("0.25, 0.75, 2.5");
    check(near(valid.cx, 0.25F) && near(valid.cy, 0.75F) && near(valid.zoom, 2.5F), "crop valid");

    const PhotoCrop clamped = parsePhotoCrop("-5, 99, 100");
    check(near(clamped.cx, 0.0F) && near(clamped.cy, 1.0F) && near(clamped.zoom, kMaxPhotoZoom), "crop clamped");

    const PhotoCrop bad = parsePhotoCrop("nan,inf,-2");
    check(near(bad.cx, 0.5F) && near(bad.cy, 0.5F) && near(bad.zoom, kMinPhotoZoom), "crop nan/inf/neg");

    const PhotoCrop incomplete = parsePhotoCrop("0.2,0.3");
    check(near(incomplete.cx, 0.5F) && near(incomplete.cy, 0.5F) && near(incomplete.zoom, 1.0F), "crop incomplete");

    const std::unordered_map<std::string, WidgetSettingValue> mapSettings{
        {"path", std::string("/tmp/pics")},
        {"show", std::string("album")},
        {"shape", std::string("arch")},
        {"crop", WidgetSettingStringMap{{"x", "0.2"}, {"y", "0.8"}, {"zoom", "1.5"}}},
    };
    const PhotoSettings parsed = photoSettingsFrom(mapSettings);
    check(parsed.path == "/tmp/pics", "settings path");
    check(parsed.show == PhotoShow::Album, "settings show");
    check(std::holds_alternative<PhotoArch>(parsed.shape), "settings shape");
    check(near(parsed.crop.cx, 0.2F) && near(parsed.crop.cy, 0.8F) && near(parsed.crop.zoom, 1.5F), "settings crop map");
  }

  void testMaskPaths() {
    const auto rounded = photoMaskPath(PhotoRounded{}, 160.0F, 160.0F, 1.0F);
    check(rounded.bounds == PhotoRect{0.0F, 0.0F, 160.0F, 160.0F}, "rounded bounds");
    check(!rounded.ops.empty() && rounded.ops.back().kind == PhotoPathOp::Kind::Close, "rounded closed");

    const auto circleM = photoMaskPath(PhotoCircle{}, 336.0F, 160.0F, 1.0F);
    check(
        near(circleM.bounds.x, 88.0F) && near(circleM.bounds.y, 0.0F) && near(circleM.bounds.width, 160.0F)
            && near(circleM.bounds.height, 160.0F),
        "circle M centered"
    );

    const auto archS = photoMaskPath(PhotoArch{}, 160.0F, 160.0F, 1.0F);
    check(archS.bounds == PhotoRect{0.0F, 0.0F, 160.0F, 160.0F} && archS.ops.size() == 10, "arch S path");

    const auto pillS = photoMaskPath(PhotoPill{}, 160.0F, 160.0F, 1.0F);
    check(
        near(pillS.bounds.x, 30.0F) && near(pillS.bounds.width, 100.0F) && near(pillS.bounds.height, 160.0F),
        "pill S 5:8 centered"
    );

    const auto pillM = photoMaskPath(PhotoPill{}, 336.0F, 160.0F, 1.0F);
    check(pillM.bounds == PhotoRect{0.0F, 0.0F, 336.0F, 160.0F}, "pill M full box");

    const PhotoOutline custom{{{0.1F, 0.2F}, {0.9F, 0.1F}, {0.8F, 0.9F}, {0.2F, 0.8F}}};
    const auto outline = photoMaskPath(custom, 160.0F, 160.0F, 1.0F);
    check(
        near(outline.bounds.x, 16.0F) && near(outline.bounds.y, 16.0F) && near(outline.bounds.width, 128.0F)
            && near(outline.bounds.height, 128.0F) && outline.ops.size() == 5,
        "custom outline path"
    );

    const PhotoOutline invalid{{{0.1F, 0.1F}, {0.9F, 0.9F}}};
    const auto fallback = photoMaskPath(invalid, 160.0F, 160.0F, 1.0F);
    check(
        fallback.bounds == PhotoRect{0.0F, 0.0F, 160.0F, 160.0F} && fallback.ops.size() == rounded.ops.size(),
        "invalid outline falls back to rounded"
    );

    const auto circleL125 = photoMaskPath(PhotoCircle{}, 336.0F, 336.0F, 1.25F);
    check(circleL125.bounds == PhotoRect{0.0F, 0.0F, 336.0F, 336.0F}, "circle L scale 1.25");
  }

  void testCropClamping() {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const std::vector<std::pair<int, int>> images{{4000, 3000}, {1000, 3000}, {160, 160}, {3000, 600}};
    const std::vector<std::pair<float, float>> dests{{160, 160}, {336, 160}, {100, 160}, {336, 336}};
    for (const auto& [iw, ih] : images) {
      for (const auto& [dw, dh] : dests) {
        checkCovers(clampPhotoCrop({0.0F, 0.0F, 1.0F}, iw, ih, dw, dh), dw, dh, "crop min");
        checkCovers(clampPhotoCrop({1.0F, 1.0F, 1.0F}, iw, ih, dw, dh), dw, dh, "crop max");
        checkCovers(clampPhotoCrop({0.0F, 1.0F, 2.5F}, iw, ih, dw, dh), dw, dh, "crop zoom 2.5");
        checkCovers(clampPhotoCrop({nan, -10.0F, 0.2F}, iw, ih, dw, dh), dw, dh, "crop absurd");
      }
    }
    const PhotoRect zero = clampPhotoCrop({}, 0, 0, 160.0F, 160.0F);
    check(near(zero.width, 160.0F) && near(zero.height, 160.0F), "zero image fallback");
  }

  void testSelectionAndDst() {
    ScopedTz tz("America/New_York");

    check(!selectPhotoIndex(0, PhotoShow::Album, 100).has_value(), "empty list");
    check(selectPhotoIndex(5, PhotoShow::One, 999) == 0, "show one always 0");
    check(selectPhotoIndex(5, PhotoShow::Album, -1) == 4, "negative slot euclidean mod");

    const auto morning = makeLocal(2026, 3, 7, 10, 15, 0);
    const auto morningLater = makeLocal(2026, 3, 7, 10, 59, 59);
    const auto nextHour = makeLocal(2026, 3, 7, 11, 0, 0);
    const auto nextDay = makeLocal(2026, 3, 8, 0, 0, 0);

    check(choosePhotoIndex(7, PhotoShow::Album, morning) == choosePhotoIndex(7, PhotoShow::Album, morningLater),
          "album stable within hour");
    check(choosePhotoIndex(7, PhotoShow::Album, morning) != choosePhotoIndex(7, PhotoShow::Album, nextHour),
          "album changes on hour");
    check(choosePhotoIndex(7, PhotoShow::Daily, morning) == choosePhotoIndex(7, PhotoShow::Daily, nextHour),
          "daily stable within day");
    check(choosePhotoIndex(7, PhotoShow::Daily, morning) != choosePhotoIndex(7, PhotoShow::Daily, nextDay),
          "daily changes at midnight");

    check(!nextPhotoChange(PhotoShow::One, morning).has_value(), "one has no scheduled change");
    check(nextPhotoChange(PhotoShow::Album, morningLater) == std::chrono::milliseconds{1000},
          "album schedules exact top of hour");

    const auto springStart = makeLocal(2026, 3, 8, 0, 0, 0);
    check(nextPhotoChange(PhotoShow::Daily, springStart) == std::chrono::hours{23}, "spring forward 23h day");

    const auto fallStart = makeLocal(2026, 11, 1, 0, 0, 0);
    check(nextPhotoChange(PhotoShow::Daily, fallStart) == std::chrono::hours{25}, "fall back 25h day");
  }

  void testNotices() {
    check(photoNotice(PhotoState::Empty).title.empty(), "empty notice blank");
    check(photoNotice(PhotoState::Photo).title.empty(), "photo notice blank");

    const CardNotice missing = photoNotice(PhotoState::Missing);
    check(!missing.title.empty() && !missing.button.empty() && missing.symbol == "photo", "missing notice");

    const CardNotice emptyFolder = photoNotice(PhotoState::EmptyFolder);
    check(
        !emptyFolder.title.empty() && !emptyFolder.button.empty() && emptyFolder.title != missing.title,
        "empty folder notice"
    );
  }

} // namespace

TEST_MAIN(photo_card_model) {
  testSettingsParsing();
  testMaskPaths();
  testCropClamping();
  testSelectionAndDst();
  testNotices();
  if (g_failures != 0) {
    std::cerr << g_failures << " failure(s)\n";
    return 1;
  }
  std::cout << "photo_card_model_test: ok\n";
  return 0;
}
