#pragma once

#include "protocols/uri.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace uri {

  [[nodiscard]] bool isRemoteUrl(std::string_view url);
  // The local path of a file URI, or `url` itself when it has no scheme; empty for a remote URL or a remote host.
  [[nodiscard]] std::string normalizeFileUrl(std::string_view url);
  // The local paths a text/uri-list names; with `requireAll` empty when any item is not local.
  [[nodiscard]] std::vector<std::filesystem::path> localPaths(const std::string& uriList, bool requireAll = false);

} // namespace uri
