#include "file_actions.h"

#include "core/log.h"
#include "protocols/uri.h"
#include "dbus/preview/quick_look_client.h"
#include "dbus/session_bus.h"
#include "files/file_ops_client.h"

#include <glib.h>
#include <sdbus-c++/sdbus-c++.h>

namespace term {

  namespace {
    constexpr Logger kLog("browse");

    FileOpsClient::Started started(FileActions::Done done) {
      return [done = std::move(done)](const std::string& /*jobPath*/, const std::string& error) {
        if (done) {
          done(error);
        }
      };
    }
  } // namespace

  struct FileActions::Impl {
    SessionBus* bus = nullptr;
    std::unique_ptr<FileOpsClient> ops;
    std::unique_ptr<sdbus::IProxy> fileManager;
    std::unique_ptr<QuickLookClient> quickLook;

    // Null without a session bus: every operation then reports that.
    FileOpsClient* client() {
      if (ops == nullptr && bus != nullptr) {
        ops = std::make_unique<FileOpsClient>(*bus);
      }
      return ops.get();
    }
  };

  FileActions::FileActions(SessionBus* bus) : m_impl(std::make_unique<Impl>()) { m_impl->bus = bus; }

  FileActions::~FileActions() = default;

  void FileActions::copy(const Paths& paths, const std::filesystem::path& dest, Done done) {
    if (auto* c = m_impl->client()) {
      c->copy(paths, dest, started(std::move(done)));
    } else if (done) {
      done("no session bus");
    }
  }

  void FileActions::move(const Paths& paths, const std::filesystem::path& dest, Done done) {
    if (auto* c = m_impl->client()) {
      c->move(paths, dest, started(std::move(done)));
    } else if (done) {
      done("no session bus");
    }
  }

  void FileActions::trash(const Paths& paths, Done done) {
    if (auto* c = m_impl->client()) {
      c->trash(paths, started(std::move(done)));
    } else if (done) {
      done("no session bus");
    }
  }

  void FileActions::rename(const std::filesystem::path& path, const std::string& name, Done done) {
    if (auto* c = m_impl->client()) {
      c->rename(path, name, started(std::move(done)));
    } else if (done) {
      done("no session bus");
    }
  }

  void FileActions::renameMany(const std::vector<std::pair<std::filesystem::path, std::string>>& items, Done done) {
    if (auto* c = m_impl->client()) {
      c->renameMany(items, started(std::move(done)));
    } else if (done) {
      done("no session bus");
    }
  }

  bool FileActions::canQuickLook() const { return m_impl->bus != nullptr; }

  std::optional<std::filesystem::path> FileActions::localPath(const std::string& uri) {
    // OSC 8 links carry the machine's own host name: pathFromFileUri only knows an empty host and "localhost".
    std::string local = uri;
    const std::string own = std::string("file://") + g_get_host_name() + "/";
    if (local.starts_with(own)) {
      local.erase(7, own.size() - 8);
    }
    if (auto path = uri::pathFromFileUri(local)) {
      return std::filesystem::path(*path);
    }
    return std::nullopt;
  }

  void FileActions::quickLook(const std::filesystem::path& path, const std::string& parentHandle) {
    if (m_impl->bus == nullptr || !path.is_absolute()) {
      return;
    }
    if (m_impl->quickLook == nullptr) {
      m_impl->quickLook = std::make_unique<QuickLookClient>(*m_impl->bus);
    }
    m_impl->quickLook->show(uri::fileUri(path.string()), parentHandle, false);
  }

  void FileActions::showInFiles(const Paths& paths) {
    if (m_impl->bus == nullptr || paths.empty()) {
      return;
    }
    std::vector<std::string> uris;
    for (const auto& path : paths) {
      if (path.is_absolute()) {
        uris.push_back(uri::fileUri(path.string()));
      }
    }
    try {
      if (m_impl->fileManager == nullptr) {
        m_impl->fileManager =
            sdbus::createProxy(m_impl->bus->connection(), sdbus::ServiceName{"org.freedesktop.FileManager1"},
                               sdbus::ObjectPath{"/org/freedesktop/FileManager1"});
      }
      m_impl->fileManager->callMethodAsync("ShowItems")
          .onInterface("org.freedesktop.FileManager1")
          .withArguments(uris, std::string())
          .uponReplyInvoke([](std::optional<sdbus::Error> error) {
            if (error) {
              kLog.warn("ShowItems: {}", error->getMessage());
            }
          });
    } catch (const sdbus::Error& error) {
      kLog.warn("ShowItems: {}", error.getMessage());
    }
  }

} // namespace term
