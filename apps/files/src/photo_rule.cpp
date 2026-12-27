#include "photo_rule.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {
  constexpr std::int64_t kMinPixels = 300'000; // under it: a thumbnail or a web page's picture (640 by 480 is just over)

  std::string lower(std::string_view text) {
    std::string out(text);
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
  }
  bool digits(std::string_view text, std::size_t count) {
    return text.size() >= count && std::ranges::all_of(text.substr(0, count), [](unsigned char c) { return std::isdigit(c) != 0; });
  }

  // The folders between `below` and the file, in lower case.
  std::vector<std::string> folders(const fs::path& file, const fs::path& below) {
    std::vector<std::string> out;
    std::string_view parent = file.native();
    parent = parent.substr(0, parent.rfind('/') == std::string_view::npos ? 0 : parent.rfind('/'));
    const std::string_view root = below.native();
    std::string_view rest = parent.starts_with(root) ? parent.substr(root.size()) : parent;
    while (!rest.empty()) {
      const std::size_t slash = rest.find('/');
      if (slash > 0) {
        out.push_back(lower(rest.substr(0, slash)));
      }
      rest = slash == std::string_view::npos ? std::string_view() : rest.substr(slash + 1);
    }
    return out;
  }

  // Folders whose pictures are not photos, whatever is inside.
  bool otherFolder(const std::vector<std::string>& path) {
    static constexpr std::array<std::string_view, 17> kNames{
        "screenshots", "screen recordings", "screenrecords", "screencasts", "wallpapers", "wallpaper",  "backgrounds", "icons",  "thumbnails",
        "thumbs",      "stickers",          "cache",         "caches",      "steamapps",  "node_modules", "site-packages", "appdata"};
    // What a chat app received and sent, as a whole: thousands of pictures nobody chose. One saved from a chat is elsewhere.
    static constexpr std::array<std::string_view, 6> kChats{"telegram images", "telegram video", "viber", "messenger", "wechat", "weixin"};
    return std::ranges::any_of(path, [](const std::string& name) {
      return std::ranges::contains(kNames, name) || std::ranges::contains(kChats, name) || name.starts_with("whatsapp ");
    });
  }

  // DCIM is where every camera and phone puts what it takes; the rest are what copies of it are called.
  bool cameraFolder(const std::vector<std::string>& path) {
    static constexpr std::array<std::string_view, 6> kNames{"dcim", "camera roll", "camera uploads", "icloud photos", "google photos", "avchd"};
    return std::ranges::any_of(path, [](const std::string& name) { return std::ranges::contains(kNames, name); });
  }

  // The names of picture shops: a photo with a camera in it, and nobody's own.
  bool boughtName(std::string_view name) {
    static constexpr std::array<std::string_view, 8> kStarts{"pexels-",         "istockphoto-", "shutterstock_", "adobestock_",
                                                             "gettyimages-", "depositphotos_", "dreamstime_", "pixabay"};
    return name.contains("unsplash") || std::ranges::any_of(kStarts, [&](std::string_view start) { return name.starts_with(start); });
  }

  // A name a camera or a phone gives: IMG_0412, DSC01234, _MG_1234, P1000123, PXL_20240512_101112345, 20240512_101112,
  // GX010123, DJI_0042, MVI_1234; in capitals, since a web page has its img_12.
  bool cameraName(std::string_view name) {
    if (digits(name, 8) && name.size() > 9 && name[8] == '_' && digits(name.substr(9), 6)) {
      return true;
    }
    static constexpr std::array<std::string_view, 28> kStarts{"IMG_", "IMG-", "IMG",  "VID_", "VID-", "MOV_", "MVI_", "MVIMG_", "DSC_", "DSCN",
                                                              "DSCF", "DSC",  "_DSC", "_MG_", "PXL_", "PANO_", "BURST", "HDR_", "GOPR", "GH",
                                                              "GX",   "DJI_", "SAM_", "CIMG", "IMAG", "PICT", "WP_",  "P"};
    for (const std::string_view start : kStarts) {
      if (name.starts_with(start) && digits(name.substr(start.size()), start == "P" ? 7 : start.size() == 2 ? 6 : 4)) {
        return true;
      }
    }
    return false;
  }

  // The name a picture has when a person saves it from a chat.
  bool chatName(std::string_view name) {
    static constexpr std::array<std::string_view, 5> kStarts{"whatsapp image ", "whatsapp video ", "photo_20", "video_20", "signal-20"};
    return std::ranges::any_of(kStarts, [&](std::string_view start) { return name.starts_with(start); });
  }
} // namespace

namespace photo_rule {

  bool isRaw(std::string_view type) {
    static constexpr std::array<std::string_view, 14> kKinds{"dcraw", "adobe-dng", "canon-cr", "nikon-n", "sony-a", "sony-s", "fuji-raf",
                                                             "olympus-orf", "panasonic-r", "pentax-pef", "samsung-srw", "kodak-", "minolta-mrw", "sigma-x3f"};
    return type.starts_with("image/x-") && std::ranges::any_of(kKinds, [&](std::string_view kind) { return type.substr(8).starts_with(kind); });
  }

  bool possible(const fs::path& file, const fs::path& below, std::string_view type) {
    static constexpr std::array<std::string_view, 6> kStills{"image/jpeg", "image/heif", "image/heic", "image/avif", "image/jxl", "image/tiff"};
    const std::string name = lower(file.filename().native());
    if (!type.starts_with("video/") && !std::ranges::contains(kStills, type) && !isRaw(type)) {
      return false; // a camera makes no PNG, no GIF and no drawing
    }
    if (type == "video/mp2t" && !name.ends_with(".mts") && !name.ends_with(".m2ts")) {
      return false;
    }
    return !name.starts_with("screenshot") && !name.starts_with("screen shot") && !name.starts_with("screen recording") && !boughtName(name) &&
           !otherFolder(folders(file, below));
  }

  bool isPhoto(const fs::path& file, const fs::path& below, std::string_view type, const MediaFacts& facts) {
    if (!possible(file, below, type)) {
      return false;
    }
    if (isRaw(type)) {
      return true;
    }
    if (facts.width > 0 && facts.height > 0 && static_cast<std::int64_t>(facts.width) * facts.height < kMinPixels && !type.starts_with("video/")) {
      return false;
    }
    const std::string name = file.filename().string();
    return !facts.camera.empty() || facts.gps.has_value() || cameraFolder(folders(file, below)) || cameraName(name) || chatName(lower(name));
  }

} // namespace photo_rule
