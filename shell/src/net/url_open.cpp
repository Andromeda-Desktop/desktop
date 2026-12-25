#include "net/url_open.h"

#include "core/log.h"
#include "net/uri.h"
#include "system/launch_context.h"

#include <gio/gio.h>

namespace {
  constexpr Logger kLog("url-open");
}

namespace net {

  bool openInBrowser(const std::string& url, const std::string& activationToken) {
    GError* error = nullptr;
    const bool launched = app_launch::openUri(url, [&](const std::string&) { return activationToken; }, &error);
    if (!launched) {
      kLog.warn("failed to open URL '{}': {}", Private{url}, error != nullptr ? error->message : "no default handler");
    }
    if (error != nullptr) {
      g_error_free(error);
    }
    return launched;
  }

  bool openFile(const std::string& path, const std::string& activationToken) {
    if (!path.starts_with('/')) {
      kLog.warn("failed to open '{}': not an absolute path", path);
      return false;
    }
    return openInBrowser(uri::fileUri(path), activationToken);
  }

} // namespace net
