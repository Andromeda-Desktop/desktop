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
      std::string returnedHandle;
      std::string frontendOwner;
      std::optional<std::pair<std::string, Paths>> earlyResponse;
      bool methodReplied = false;
      bool terminal = false;
    };

    ~Impl() { m_alive.reset(); }
    void request(const char* method, const std::string& parentWindow, const std::string& title, Options options, Picked picked);
    void listen(std::uint64_t id, Pending& pending, const std::string& handle);
    void finish(std::uint64_t id, Paths paths);
    void closeRequest(std::uint64_t id, const Pending& pending);

    SessionBus* m_bus = nullptr;
    std::unique_ptr<sdbus::IProxy> m_portal;
    std::map<std::uint64_t, Pending> m_requests;
    std::uint64_t m_latestRequest = 0;
    NameOwnerWatch m_frontend;
    std::optional<std::string> m_observedFrontend;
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

  void FileChooser::openImages(const std::string& parentWindow, const std::string& title, const std::string& filterName,
                               std::function<void(std::vector<std::filesystem::path>)> picked) {
    // The portal's filter: a name and (kind, pattern) pairs, kind 1 a MIME type.
    using Pattern = sdbus::Struct<std::uint32_t, std::string>;
    using Filter = sdbus::Struct<std::string, std::vector<Pattern>>;
    const std::vector<Filter> images{Filter{filterName, std::vector<Pattern>{Pattern{std::uint32_t{1}, std::string("image/*")}}}};
    m_impl->request("OpenFile", parentWindow, title,
                    {{"multiple", sdbus::Variant{true}}, {"filters", sdbus::Variant{images}}}, std::move(picked));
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
      if (entry == m_requests.end())
        return;
      auto picked = std::move(entry->second.picked);
      m_requests.erase(entry);
      // Empty when a newer request arrived after this result was already queued: that one cancelled it.
      if (picked)
        picked(std::move(paths));
    });
  }

  void FileChooser::Impl::closeRequest(std::uint64_t id, const Pending& pending) {
    if (pending.terminal || !pending.methodReplied)
      return;
    // Close belongs to the frontend that returned this handle, not a replacement owner of the bus name.
    // A closed Request emits no Response, so retire it locally regardless of the best-effort send.
    if (!pending.returnedHandle.empty() && !pending.frontendOwner.empty()) {
      try {
        auto proxy = sdbus::createProxy(m_bus->connection(), sdbus::ServiceName{pending.frontendOwner},
                                       sdbus::ObjectPath{pending.returnedHandle});
        proxy->callMethod("Close").onInterface(kRequest).dontExpectReply();
      } catch (const sdbus::Error& e) {
        kLog.debug("closing retired file chooser: {}", e.getMessage());
      }
    }
    finish(id, {});
  }

  void FileChooser::Impl::listen(std::uint64_t id, Pending& pending, const std::string& handle) {
    pending.responseProxy = sdbus::createProxy(m_bus->connection(), kPortal, sdbus::ObjectPath{handle});
    pending.responseProxy->uponSignal("Response").onInterface(kRequest).call(
        [this, id](std::uint32_t response, const Options& results) {
          const auto it = m_requests.find(id);
          if (it == m_requests.end() || it->second.terminal || id != m_latestRequest)
            return;
          const char* sender = m_bus->connection().getCurrentlyProcessedMessage().getSender();
          if (sender == nullptr)
            return;
          auto& live = it->second;
          if (!live.methodReplied) {
            if (m_observedFrontend && *m_observedFrontend != sender)
              return;
            if (!live.earlyResponse || live.earlyResponse->first != sender)
              live.earlyResponse.emplace(sender, pickedPaths(response, results));
            return;
          }
          if (live.frontendOwner == sender)
            finish(id, pickedPaths(response, results));
        });
  }

  void FileChooser::Impl::request(const char* method, const std::string& parentWindow, const std::string& title,
                                  Options options, Picked picked) {
    const auto id = ++nextRequestId;
    const auto previousId = std::exchange(m_latestRequest, id);
    if (const auto it = m_requests.find(previousId); it != m_requests.end()) {
      // The superseded request is over for its caller now, whenever its method reply comes.
      if (it->second.picked) {
        DeferredCall::callLaterIfAlive(m_alive, [stale = std::exchange(it->second.picked, {})] { stale({}); });
      }
      it->second.earlyResponse.reset();
      closeRequest(previousId, it->second);
    }
    if (m_bus == nullptr) {
      kLog.warn("file chooser portal: no session bus");
      picked({});
      return;
    }
    auto& pending = m_requests.emplace(id, Pending{.picked = std::move(picked)}).first->second;
    try {
      if (!m_frontend) {
        m_frontend = NameOwnerWatch::changes(
            m_bus->connection(), busname::kPortalFrontend,
            [this](const std::string&, const std::string& previous, const std::string& owner) {
              m_observedFrontend = owner;
              if (previous.empty())
                return;
              // A call made before this notification was dispatched might already be at the new owner.
              // Only its method reply identifies the actual recipient; let D-Bus error/reply settle unbound calls.
              for (const auto& [pendingId, request] : m_requests) {
                if (request.frontendOwner == previous)
                  closeRequest(pendingId, request);
              }
            });
      }
      if (!m_portal)
        m_portal = sdbus::createProxy(m_bus->connection(), kPortal, kPath);
      std::random_device random;
      const std::string token = std::format("desk_choose{:016x}_{:08x}{:08x}", id, random(), random());
      std::string sessionSender = m_bus->connection().getUniqueName().substr(1);
      std::ranges::replace(sessionSender, '.', '_');
      pending.predictedHandle = std::format("{}{}/{}", kRequestPrefix, sessionSender, token);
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
            const char* sender = m_bus->connection().getCurrentlyProcessedMessage().getSender();
            if (sender == nullptr || *sender != ':') {
              finish(id, {});
              return;
            }
            auto& live = it->second;
            live.methodReplied = true;
            live.returnedHandle = handle;
            live.frontendOwner = sender;
            if (id != m_latestRequest || (m_observedFrontend && *m_observedFrontend != sender)) {
              // Retired before the method replied; close the actual handle, including legacy paths.
              closeRequest(id, live);
              return;
            }
            if (handle != live.predictedHandle) {
              // Some frontends return a different path. An early signal on the predicted one is not its answer.
              live.earlyResponse.reset();
              try {
                listen(id, live, handle);
              } catch (const sdbus::Error& e) {
                kLog.warn("{}: {}", method, e.getMessage());
                finish(id, {});
              }
            } else if (live.earlyResponse && live.earlyResponse->first == live.frontendOwner) {
              finish(id, std::move(live.earlyResponse->second));
            }
          }); // NOLINT(performance-unnecessary-value-param)
    } catch (const std::exception& e) {
      kLog.warn("file chooser portal: {}", e.what());
      finish(id, {});
    }
  }

} // namespace desk
