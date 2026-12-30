// What counts as a photo outside the Pictures folder: a messy home, file by file.
#include "photo_rule.h"
#include "tests/test_main.h"

#include <print>
#include <string_view>
#include <utility>

namespace {
  constexpr std::string_view kJpeg = "image/jpeg";
  constexpr std::string_view kMp4 = "video/mp4";

  // As the file says of itself.
  MediaFacts plain(int width = 1600, int height = 1200) { return {.width = width, .height = height}; }
  MediaFacts camera(int width = 4032, int height = 3024) { return {.width = width, .height = height, .camera = "Pixel 9"}; }

  struct Case {
    std::string_view file;
    std::string_view type;
    MediaFacts facts;
    bool photo;
  };
} // namespace

TEST_MAIN(photo_rule) {
  const Case cases[] = {
      // What a camera or a phone took, wherever it was put.
      {"Downloads/holiday.jpg", kJpeg, camera(), true},
      {"Desktop/New Folder (2)/a.HEIC", "image/heif", camera(), true},
      {"Old laptop/D/photos 2014/DSC01234.JPG", kJpeg, plain(), true},
      {"Phone backup/DCIM/Camera/20240512_101112.jpg", kJpeg, plain(), true},
      {"Phone backup/DCIM/100APPLE/IMG_0412.MOV", "video/quicktime", {}, true},
      {"Videos/VID_20240512_101112.mp4", kMp4, {}, true},
      {"Videos/wedding.mp4", kMp4, camera(1920, 1080), true},
      {"Videos/PXL_20240512_101112345.TS.mp4", kMp4, {}, true},
      {"Videos/GX010123.MP4", kMp4, {}, true},
      {"Work/site visit/_MG_1234.CR2", "image/x-canon-cr2", {}, true},
      {"card/PRIVATE/AVCHD/BDMV/STREAM/00001.MTS", "video/mp2t", {}, true},
      {"Downloads/pokhara.jpg", kJpeg, {.width = 2000, .height = 1500, .gps = std::pair{28.2, 83.9}}, true},
      {"Downloads/scan0001.tif", "image/tiff", {.width = 2480, .height = 3508, .camera = "CanoScan LiDE 400"}, true},
      // Saved from a chat, one by one.
      {"Downloads/WhatsApp Image 2024-05-12 at 10.11.12.jpeg", kJpeg, plain(), true},
      {"Downloads/Telegram Desktop/photo_2024-05-12_10-11-12.jpg", kJpeg, plain(), true},
      {"Downloads/IMG-20240512-WA0003.jpg", kJpeg, plain(), true},
      // All that a chat app ever received.
      {"Phone backup/WhatsApp/Media/WhatsApp Images/IMG-20240512-WA0003.jpg", kJpeg, plain(), false},
      {"Phone backup/WhatsApp/Media/WhatsApp Images/Sent/IMG-20240512-WA0004.jpg", kJpeg, camera(), false},
      {"Phone backup/Telegram/Telegram Images/photo_2024-05-12_10-11-12.jpg", kJpeg, plain(), false},
      // Screenshots and screen recordings.
      {"Phone backup/DCIM/Screenshots/Screenshot_20240512-101112.jpg", kJpeg, plain(1080, 2400), false},
      {"Desktop/Screenshot From 2026-01-02 13-45-10.png", "image/png", plain(1920, 1080), false},
      {"Videos/Screen Recording 2026-01-02 at 10.00.00.mov", "video/quicktime", {}, false},
      // Films, clips from the web, what a program made.
      {"Videos/Films/Kagbeni (2008).mkv", "video/x-matroska", {}, false},
      {"Videos/tutorial-part-3.mp4", kMp4, {.seconds = 900}, false},
      {"Downloads/trailer_1080p.mp4", kMp4, {}, false},
      {"Projects/app/src/index.d.ts", "video/mp2t", {}, false},
      // Pictures that are no photos.
      {"Downloads/meme.jpg", kJpeg, plain(720, 720), false},
      {"Downloads/img_1234.jpg", kJpeg, plain(), false},
      {"Downloads/images (3).jpeg", kJpeg, plain(275, 183), false},
      {"Downloads/IMG_1234.jpg", kJpeg, plain(320, 240), false},
      {"Downloads/DSC01234.JPG", kJpeg, camera(160, 120), false},
      {"Downloads/logo.svg", "image/svg+xml", {}, false},
      {"Downloads/party.gif", "image/gif", plain(), false},
      {"Downloads/ben-lowe-8pcIfQ-unsplash.jpg", kJpeg, camera(), false},
      {"Downloads/pexels-photo-1181263.jpeg", kJpeg, camera(), false},
      {"Wallpapers/mountain.jpg", kJpeg, camera(), false},
      {"Games/steamapps/common/x/IMG_1000.jpg", kJpeg, plain(), false},
      {"Documents/P2024.jpg", kJpeg, plain(), false},
      {"Documents/IMGUR.jpg", kJpeg, plain(), false},
      {"Music/Band/cover.jpg", kJpeg, plain(1000, 1000), false},
  };
  int failures = 0;
  for (const Case& c : cases) {
    if (photo_rule::isPhoto(std::filesystem::path("/home/asha") / c.file, "/home/asha", c.type, c.facts) != c.photo) {
      std::println(stderr, "photo_rule_test: {} should {}be a photo", c.file, c.photo ? "" : "not ");
      ++failures;
    }
  }
  // The names above the place that was looked in say nothing.
  if (!photo_rule::isPhoto("/run/media/asha/Wallpapers/DCIM/a.jpg", "/run/media/asha/Wallpapers", kJpeg, plain())) {
    std::println(stderr, "photo_rule_test: a drive's own name does not count");
    ++failures;
  }
  if (failures == 0) {
    std::println("photo_rule_test: ok");
  }
  return failures == 0 ? 0 : 1;
}
