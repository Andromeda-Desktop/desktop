#include "dbus/file_manager1.h"

#include "core/log.h"
#include "dbus/session_bus.h"
#include "net/uri.h"
#include "net/url_open.h"

#include <sdbus-c++/IProxy.h>
#include <sdbus-c++/Types.h>

#include <optional>
#include <vector>

namespace {
  constexpr Logger kLog("file-manager1");
} // namespace

FileManager1::FileManager1(SessionBus* bus) : m_bus(bus) {}

FileManager1::~FileManager1() = default;

void FileManager1::showItem(const std::filesystem::path& file, const std::string& activationToken) {
  const std::string path = file.native();
  showItems({&path, 1}, activationToken);
}

void FileManager1::showItems(std::span<const std::string> files, const std::string& activationToken) {
  if (files.empty()) {
    return;
  }
  std::vector<std::string> urls;
  urls.reserve(files.size());
  for (const std::string& file : files) {
    urls.push_back(uri::fileUri(file));
  }
  const auto folder = std::filesystem::path(files.front()).parent_path();
  show("ShowItems", std::move(urls), uri::fileUri(folder.native()), activationToken);
}

void FileManager1::showFolder(const std::string& url, const std::string& activationToken) {
  show("ShowFolders", {url}, url, activationToken);
}

void FileManager1::show(const char* method, std::vector<std::string> urls, const std::string& fallback,
                        const std::string& activationToken) {
  if (m_bus == nullptr) {
    (void)net::openInBrowser(fallback, activationToken);
    return;
  }
  if (m_proxy == nullptr) {
    m_proxy = sdbus::createProxy(
        m_bus->connection(), sdbus::ServiceName{"org.freedesktop.FileManager1"},
        sdbus::ObjectPath{"/org/freedesktop/FileManager1"}
    );
  }
  m_proxy->callMethodAsync(method)
      .onInterface("org.freedesktop.FileManager1")
      .withArguments(urls, activationToken)
      .uponReplyInvoke([fallback, activationToken](std::optional<sdbus::Error> error) {
        // No file manager owns FileManager1: open the folder itself.
        if (error.has_value() && !net::openInBrowser(fallback, activationToken)) {
          kLog.warn("showing {} failed: {}", fallback, error->what());
        }
      });
}
