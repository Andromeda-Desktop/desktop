#pragma once

#include <functional>
#include <string>

// The document portal's FileTransfer: a one-time key beside text/uri-list, which a sandboxed app that gets the drop or
// the paste trades for access to those files, and to no others.
// https://flatpak.github.io/xdg-desktop-portal/docs/doc-org.freedesktop.portal.FileTransfer.html
namespace file_transfer {
  inline constexpr char kMime[] = "application/vnd.portal.filetransfer";

  // A key for the local files of `uriList`, made off the main thread; `done` runs there with it, or with "" when there is
  // no portal or no file it can hand over.
  void key(std::string uriList, std::function<void(const std::string&)> done);
} // namespace file_transfer
