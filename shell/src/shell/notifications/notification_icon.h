#pragma once

#include "ui/controls/image.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>

class HttpClient;
class IconResolver;
class Renderer;
struct NotificationImageData;

// A picture (a screenshot, a photo) and not an icon, an avatar or a cover: large enough and not square.
[[nodiscard]] bool isNotificationPicture(const NotificationImageData& image);
// The height of the picture across `width`: its own shape, no lower than 72 and no higher than 160 px.
[[nodiscard]] float notificationPictureHeight(const NotificationImageData& image, float width);

// The glyph an icon field names, if it names one. Programs may still send the old prefix.
[[nodiscard]] inline std::optional<std::string_view> glyphIconName(std::string_view icon) {
  for (const std::string_view prefix : {"andromeda-glyph:", "noctalia-glyph:"}) {
    if (icon.starts_with(prefix)) {
      return icon.substr(prefix.size());
    }
  }
  return std::nullopt;
}

// What a notification gives for its icon, in the order every surface tries it.
struct NotificationIconSource {
  const NotificationImageData* raw = nullptr;
  std::string_view icon;
  std::string_view desktopEntry;
};

// The media art download cache, for a surface that shows remote icons.
struct NotificationIconRemote {
  HttpClient* http = nullptr;
  std::unordered_set<std::string>* pending = nullptr;
  std::function<void()> onReady;
  std::weak_ptr<void> lifetime;
};

struct NotificationIconResult {
  bool loaded = false;
  bool pending = false; // a remote icon is still downloading: try again when it lands
  std::string glyph;    // the fallback glyph: `andromeda-glyph:<name>` (as Link sends) or "bell"
};

// Loads the first usable source into `image`: raw pixels, then the icon field, then the desktop entry (a path, a file
// URI, a remote URL when `remote` is given, a theme icon name at request.targetSize when `resolver` is given).
NotificationIconResult loadNotificationIcon(
    Image& image, Renderer& renderer, const NotificationIconSource& source, IconResolver* resolver,
    const ImageRequest& request, const NotificationIconRemote* remote = nullptr
);
