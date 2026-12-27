#include "net/uri.h"

namespace uri {

  bool isRemoteUrl(std::string_view url) { return url.starts_with("https://") || url.starts_with("http://"); }

  std::string normalizeFileUrl(std::string_view url) {
    if (url.empty() || isRemoteUrl(url)) {
      return {};
    }
    if (url.starts_with("file://")) {
      return pathFromFileUri(url).value_or(std::string{});
    }
    return std::string(url);
  }

  std::vector<std::filesystem::path> localPaths(const std::string& uriList, bool requireAll) {
    std::vector<std::filesystem::path> out;
    for (const std::string& item : parseUriList(uriList)) {
      if (std::string path = pathFromFileUri(item).value_or(std::string{}); !path.empty()) {
        out.emplace_back(std::move(path));
      } else if (requireAll) {
        return {};
      }
    }
    return out;
  }

} // namespace uri
