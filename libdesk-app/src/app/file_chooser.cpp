#include "app/file_chooser.h"

#include "core/deferred_call.h"
#include "core/log.h"
#include "dbus/name_owner_watch.h"
#include "dbus/session_bus.h"
#include "protocols/bus_names.h"
#include "protocols/uri.h"

#include <sdbus-c++/sdbus-c++.h>

#include <algorithm>
#include <atomic>
#include <exception>
#include <format>
#include <map>
#include <random>
#include <utility>
#include <vector>

namespace desk {

  namespace {
    constexpr Logger kLog("file-chooser");
    const sdbus::ServiceName kPortal{busname::kPortalFrontend};
    const sdbus::ObjectPath kPath{"/org/freedesktop/portal/desktop"};
    constexpr auto kFileChooser = "org.freedesktop.portal.FileChooser";
    constexpr auto kRequest = "org.freedesktop.portal.Request";
    using Options = std::map<std::string, sdbus::Variant>;
    using Paths = std::vector<std::filesystem::path>;
    constexpr std::string_view kRequestPrefix = "/org/freedesktop/portal/desktop/request/";
    std::atomic<std::uint64_t> nextRequestId = 0;

    std::vector<std::filesystem::path> pickedPaths(std::uint32_t response, const Options& results) {
      std::vector<std::filesystem::path> paths;
      const auto it = results.find("uris");
      if (response != 0 || it == results.end() || !it->second.containsValueOfType<std::vector<std::string>>()) {
        return paths;
      }
      for (const auto& item : it->second.get<std::vector<std::string>>()) {
        if (auto path = uri::pathFromFileUri(item)) {
          paths.emplace_back(std::move(*path));
        }
      }
      return paths;
    }

    std::function<void(std::vector<std::filesystem::path>)>
    takeFront(std::function<void(std::optional<std::filesystem::path>)> picked) {
      return [picked = std::move(picked)](std::vector<std::filesystem::path> paths) {
        picked(paths.empty() ? std::nullopt : std::optional(std::move(paths.front())));
      };
    }
  } // namespace

  struct FileChooser::Impl {
    using Picked = std::function<void(Paths)>;
    struct Pending {
      Picked picked;
      std::string predictedHandle;
      std::unique_ptr<sdbus::IProxy> responseProxy;
      std::optional<Paths> earlyResponse;
      bool methodReplied = false;
      bool terminal = false;
    };

    ~Impl() { m_alive.reset(); }
    void request(const char* method, const std::string& parentWindow, const std::string& title, Options options, Picked picked);
    void listen(std::uint64_t id, Pending& pending, const std::string& handle);
    void finish(std::uint64_t id, Paths paths);

    SessionBus* m_bus = nullptr;
    std::unique_ptr<sdbus::IProxy> m_portal;
    std::map<std::uint64_t, Pending> m_requests;
    NameOwnerWatch m_frontend;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

  FileChooser::FileChooser(SessionBus* bus) : m_impl(std::make_unique<Impl>()) { m_impl->m_bus = bus; }

  FileChooser::~FileChooser() = default;

  void FileChooser::chooseFolder(const std::string& parentWindow, const std::string& title,
                                 std::function<void(std::optional<std::filesystem::path>)> picked) {
    m_impl->request("OpenFile", parentWindow, title, {{"directory", sdbus::Variant{true}}}, takeFront(std::move(picked)));
  }

  void FileChooser::openFile(const std::string& parentWindow, const std::string& title,
                             std::function<void(std::optional<std::filesystem::path>)> picked) {
    m_impl->request("OpenFile", parentWindow, title, {}, takeFront(std::move(picked)));
  }

  void FileChooser::openFiles(const std::string& parentWindow, const std::string& title,
                              std::function<void(std::vector<std::filesystem::path>)> picked) {
    m_impl->request("OpenFile", parentWindow, title, {{"multiple", sdbus::Variant{true}}}, std::move(picked));
  }

  void FileChooser::saveFile(const std::string& parentWindow, const std::string& title, const std::string& currentName,
                             std::function<void(std::optional<std::filesystem::path>)> picked) {
    m_impl->request("SaveFile", parentWindow, title, {{"current_name", sdbus::Variant{currentName}}}, takeFront(std::move(picked)));
  }

  void FileChooser::Impl::finish(std::uint64_t id, Paths paths) {
    const auto it = m_requests.find(id);
    if (it == m_requests.end() || std::exchange(it->second.terminal, true))
      return;
    // Destroy the response proxy only after releasing its signal handler. The callback may open another request.
    DeferredCall::callLaterIfAlive(m_alive, [this, id, paths = std::move(paths)]() mutable {
      const auto entry = m_requests.find(id);
      auto picked = std::move(entry->second.picked);
      m_requests.erase(entry);
      picked(std::move(paths));
    });
  }

  void FileChooser::Impl::listen(std::uint64_t id, Pending& pending, const std::string& handle) {
    pending.responseProxy = sdbus::createProxy(m_bus->connection(), kPortal, sdbus::ObjectPath{handle});
    pending.responseProxy->uponSignal("Response").onInterface(kRequest).call(
        [this, id](std::uint32_t response, const Options& results) {
          const auto it = m_requests.find(id);
          if (it == m_requests.end() || it->second.terminal)
            return;
          auto paths = pickedPaths(response, results);
          if (!it->second.methodReplied) {
            if (!it->second.earlyResponse)
              it->second.earlyResponse = std::move(paths);
            return;
          }
          finish(id, std::move(paths));
        });
  }

  void FileChooser::Impl::request(const char* method, const std::string& parentWindow, const std::string& title,
                                  Options options, Picked picked) {
    if (m_bus == nullptr) {
      kLog.warn("file chooser portal: no session bus");
      picked({});
      return;
    }
    const auto id = ++nextRequestId;
    auto& pending = m_requests.emplace(id, Pending{.picked = std::move(picked)}).first->second;
    try {
      if (!m_frontend) {
        m_frontend = NameOwnerWatch::changes(
            m_bus->connection(), busname::kPortalFrontend,
            [this](const std::string&, const std::string& previous, const std::string&) {
              if (!previous.empty()) {
                for (const auto& [pendingId, request] : m_requests)
                  finish(pendingId, {});
              }
            });
      }
      if (!m_portal)
        m_portal = sdbus::createProxy(m_bus->connection(), kPortal, kPath);
      std::random_device random;
      const std::string token = std::format("desk_choose{:016x}_{:08x}{:08x}", id, random(), random());
      std::string sender = m_bus->connection().getUniqueName().substr(1);
      std::ranges::replace(sender, '.', '_');
      pending.predictedHandle = std::format("{}{}/{}", kRequestPrefix, sender, token);
      // Subscribe before the call; a Response can precede the method's reply.
      listen(id, pending, pending.predictedHandle);
      options.emplace("handle_token", sdbus::Variant{token});
      options.emplace("modal", sdbus::Variant{true});
      m_portal->callMethodAsync(method)
          .onInterface(kFileChooser)
          .withArguments(parentWindow, title, options)
          .uponReplyInvoke([this, id, method](std::optional<sdbus::Error> error, sdbus::ObjectPath handle) {
            const auto it = m_requests.find(id);
            if (it == m_requests.end() || it->second.terminal)
              return;
            if (error || !handle.starts_with(kRequestPrefix)) {
              kLog.warn("{}: {}", method, error ? error->getMessage() : "the portal returned no request handle");
              finish(id, {});
              return;
            }
            auto& live = it->second;
            live.methodReplied = true;
            if (handle != live.predictedHandle) {
              // Some frontends return a different path. An early signal on the predicted one is not its answer.
              live.earlyResponse.reset();
              try {
                listen(id, live, handle);
              } catch (const sdbus::Error& e) {
                kLog.warn("{}: {}", method, e.getMessage());
                finish(id, {});
              }
            } else if (live.earlyResponse) {
              finish(id, std::move(*live.earlyResponse));
            }
          }); // NOLINT(performance-unnecessary-value-param)
    } catch (const std::exception& e) {
      kLog.warn("file chooser portal: {}", e.what());
      finish(id, {});
    }
  }

} // namespace desk
