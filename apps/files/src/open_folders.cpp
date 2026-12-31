#include "open_folders.h"

#include "core/blocking_pool.h"
#include "core/log.h"
#include "dbus/name_owner_watch.h"
#include "dbus/session_bus.h"
#include "protocols/uri.h"

#include <algorithm>
#include <chrono>
#include <sdbus-c++/sdbus-c++.h>

namespace fs = std::filesystem;

namespace open_folders {

  namespace {
    constexpr Logger kLog("open-folders");
    const sdbus::ObjectPath kObjectPath{"/dev/andromeda/Files/OpenFolders"};
    constexpr auto kInterface = "dev.andromeda.Files.OpenFolders1";
    constexpr std::chrono::seconds kTimeout{2};
  } // namespace

  void Recency::used(const fs::path& folder) {
    std::erase(m_newestFirst, folder);
    m_newestFirst.insert(m_newestFirst.begin(), folder);
    if (m_newestFirst.size() > kKept) {
      m_newestFirst.pop_back();
    }
  }

  std::vector<fs::path> Recency::order(std::vector<fs::path> open) const {
    std::vector<fs::path> out;
    for (const fs::path& folder : open) {
      if (!std::ranges::contains(out, folder)) {
        out.push_back(folder);
      }
    }
    std::ranges::stable_sort(out, {}, [this](const fs::path& folder) { return std::ranges::find(m_newestFirst, folder); });
    return out;
  }

  std::vector<std::string> captions(const std::vector<std::string>& labels, const std::vector<fs::path>& folders) {
    std::vector<std::string> out(labels.size());
    for (std::size_t i = 0; i < labels.size(); ++i) {
      if (std::ranges::count(labels, labels[i]) > 1) {
        const fs::path parent = folders[i].parent_path();
        out[i] = parent.has_filename() ? parent.filename().string() : parent.string();
      }
    }
    return out;
  }

  Service::Service(SessionBus& bus, Folders folders, WhenUp whenUp) : m_folders(std::move(folders)) {
    m_object = sdbus::createObject(bus.connection(), kObjectPath);
    using Reply = sdbus::Result<std::vector<std::string>>;
    m_object
        ->addVTable(sdbus::registerMethod("List").withOutputParamNames("uris").implementedAs(
                        [this, whenUp = std::move(whenUp)](Reply&& result) {
                          auto reply = std::make_shared<Reply>(std::move(result));
                          whenUp([this, reply] {
                            try {
                              reply->returnResults(uris());
                            } catch (const sdbus::Error& e) {
                              kLog.debug("open folders not answered: {}", e.what());
                            }
                          });
                        }
                    ),
                    sdbus::registerSignal("Changed"))
        .forInterface(kInterface);
  }

  Service::~Service() = default;

  std::vector<std::string> Service::uris() const {
    std::vector<std::string> out;
    for (const fs::path& folder : m_folders()) {
      if (out.size() == kMost) {
        break;
      }
      out.push_back(uri::fileUri(folder.string()));
    }
    return out;
  }

  void Service::check() {
    std::vector<std::string> now = uris();
    if (now == m_last) {
      return;
    }
    m_last = std::move(now);
    kLog.debug("open folders changed: {}", m_last.size());
    try {
      m_object->emitSignal("Changed").onInterface(kInterface);
    } catch (const sdbus::Error& e) {
      kLog.debug("open folders not announced: {}", e.what());
    }
  }

  Client::Client(SessionBus& bus, std::string filesName, std::function<void()> changed)
      : m_bus(bus), m_changed(std::move(changed)) {
    m_owner = std::make_unique<NameOwnerWatch>(NameOwnerWatch::name(
        m_bus.connection(), std::move(filesName),
        [this](const std::string& /*name*/, const std::string& /*before*/, const std::string& owner) { ownerChanged(owner); }
    ));
  }

  Client::~Client() = default;

  void Client::ownerChanged(const std::string& owner) {
    m_files.reset();
    ++m_asked;
    if (owner.empty()) {
      show({});
      return;
    }
    // By its unique name: a call to the well-known one would start Files.
    try {
      m_files = sdbus::createProxy(m_bus.connection(), sdbus::ServiceName{owner}, kObjectPath);
      m_files->uponSignal("Changed").onInterface(kInterface).call([this] { ask(); });
      ask();
    } catch (const sdbus::Error& e) {
      kLog.warn("Files not asked for its folders: {}", e.what());
    }
  }

  void Client::ask() {
    m_files->callMethodAsync("List")
        .onInterface(kInterface)
        .withTimeout(kTimeout)
        .uponReplyInvoke([this, asked = ++m_asked](std::optional<sdbus::Error> error, const std::vector<std::string>& uris) {
          if (asked != m_asked) {
            return;
          }
          if (error.has_value()) {
            // A Files that still runs from before an update has no such call.
            kLog.debug("Files gave no folders: {}", error->what());
            show({});
            return;
          }
          answered(uris);
        });
  }

  void Client::answered(const std::vector<std::string>& uris) {
    std::vector<fs::path> folders;
    for (const std::string& item : uris) {
      if (auto path = uri::pathFromFileUri(item); path.has_value() && folders.size() < kMost) {
        folders.emplace_back(std::move(*path));
      }
    }
    // On a network drive that is gone the check can take long.
    const std::vector<fs::path> asked = folders;
    BlockingPool::instance().run<std::vector<fs::path>>(
        asked, m_alive,
        [folders = std::move(folders)]() mutable {
          std::erase_if(folders, [](const fs::path& folder) {
            std::error_code ec;
            return !fs::is_directory(folder, ec);
          });
          return folders;
        },
        [this, asked = m_asked](std::vector<fs::path> there) {
          if (asked == m_asked) {
            show(std::move(there));
          }
        });
  }

  void Client::show(std::vector<fs::path> folders) {
    if (folders == m_shown) {
      return;
    }
    m_shown = std::move(folders);
    kLog.debug("open now: {} folders", m_shown.size());
    m_changed();
  }

} // namespace open_folders
