#include "app/app_services.h"

#include "a11y/atspi_bridge.h"
#include "a11y/atspi_poll_source.h"
#include "app/app_loop.h"
#include "app/appearance.h"
#include "app/session_monitor.h"
#include "app/single_instance.h"
#include "core/log.h"
#include "core/files/directory_watcher.h"
#include "core/process/app_zygote.h"
#include "dbus/session_bus.h"
#include "dbus/session_bus_poll_source.h"
#include "system/icon_theme_poll_source.h"
#include "system/launch_context.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <dlfcn.h>
#include <format>
#include <map>
#include <poll.h>
#include <sdbus-c++/sdbus-c++.h>

namespace {
  constexpr Logger kLog("app");
  // Far above a running portal's reply and well inside the cold start budget (rulebook 16).
  constexpr auto kAppearanceWait = std::chrono::milliseconds(50);

  class SessionServices final : public AppServices {
  public:
    SessionServices(const std::string& appId, std::string appName, bool singleInstance, Callbacks callbacks)
        : m_name(std::move(appName)), m_callbacks(std::move(callbacks)) {
      try {
        m_bus = std::make_unique<SessionBus>();
        // The bus ends with the session: quit through the loop so the state is flushed.
        m_bus->setDisconnectedCallback([this] {
          kLog.warn("session bus lost; quitting");
          m_callbacks.sessionLost();
        });
      } catch (const std::exception& e) {
        kLog.warn("no session bus ({}); single instance is off", e.what());
      }
      m_instance = std::make_unique<SingleInstance>(singleInstance ? m_bus.get() : nullptr, appId);
    }

    bool claim(const std::vector<std::string>& uris, const std::string& action, bool serviceStart) override {
      const auto role = m_instance->claim(
          uris,
          {.activate = m_callbacks.activate, .open = m_callbacks.open, .action = m_callbacks.action,
           .quitting = m_callbacks.quitting, .documentOpen = m_callbacks.documentOpen},
          action, serviceStart
      );
      return role == SingleInstance::Role::Primary || role == SingleInstance::Role::Alone;
    }

    void attach(AppLoop& loop) override {
      // A new icon theme rebuilds the windows, as a new appearance does.
      m_iconTheme = std::make_unique<IconThemePollSource>(m_dirs, IconThemePollSource::Scope::Choice);
      m_iconTheme->setChangeCallback(m_callbacks.appearanceChanged);
      m_iconTheme->start();
      loop.addSource(&m_dirs);
      loop.addSource(m_iconTheme.get());
      if (m_bus == nullptr) {
        return;
      }
      m_busSource = std::make_unique<SessionBusPollSource>(*m_bus);
      loop.addSource(m_busSource.get());
      m_appearance = std::make_unique<Appearance>(*m_bus, m_callbacks.appearanceChanged, loop.display().interfaceScale());
      loop.display().setInterfaceScaleCallback([this](double scale) { m_appearance->setUiScale(scale); });
      m_session = std::make_unique<SessionMonitor>(*m_bus);
      // Screen readers (Orca) see the app's windows: AppWindow surfaces add their scene roots.
      AtspiBridge::instance().start(m_bus->connection(), m_name);
      m_atspi = std::make_unique<AtspiPollSource>();
      loop.addSource(m_atspi.get());
    }

    void detach(AppLoop& loop) override {
      loop.display().setInterfaceScaleCallback(nullptr);
      if (m_iconTheme != nullptr) {
        loop.removeSource(m_iconTheme.get());
        loop.removeSource(&m_dirs);
        m_iconTheme.reset();
      }
      loop.removeSource(m_busSource.get());
      if (m_atspi != nullptr) {
        loop.removeSource(m_atspi.get());
        AtspiBridge::instance().stop();
      }
    }

    void processPendingEvents() override {
      if (m_bus != nullptr) {
        m_bus->processPendingEvents();
      }
    }

    void awaitAppearance() override {
      processPendingEvents();
      if (m_appearance == nullptr) {
        return;
      }
      const auto started = std::chrono::steady_clock::now();
      const auto deadline = started + kAppearanceWait;
      while (!m_appearance->ready() && m_bus->connected() && std::chrono::steady_clock::now() < deadline) {
        if (!m_bus->hasPendingEvents()) {
          const auto left = static_cast<int>(
              std::chrono::ceil<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count()
          );
          const auto data = m_bus->getPollData();
          const int busTimeout = data.getPollTimeout();
          std::array<pollfd, 2> fds{
              {{.fd = data.fd, .events = data.events, .revents = 0}, {.fd = data.eventFd, .events = POLLIN, .revents = 0}}
          };
          (void)::poll(fds.data(), fds.size(), std::max(0, busTimeout < 0 ? left : std::min(busTimeout, left)));
        }
        m_bus->processPendingEvents();
      }
      kLog.debug(
          "appearance {} after {} ms", m_appearance->ready() ? "read" : "not read yet",
          std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count()
      );
    }

    [[nodiscard]] bool hasAppearance() const override { return m_appearance != nullptr; }
    [[nodiscard]] float uiScale() const override { return m_appearance->uiScale(); }
    [[nodiscard]] float textScale() const override { return m_appearance->textScale(); }
    [[nodiscard]] bool holdMotion() const override { return m_appearance->holdMotion(); }
    [[nodiscard]] bool hour24() const override { return m_appearance == nullptr || m_appearance->hour24(); }
    [[nodiscard]] bool noteReminders() const override { return m_appearance != nullptr && m_appearance->noteReminders(); }
    void setColorScheme(ColorScheme scheme) override {
      if (m_appearance != nullptr) m_appearance->setScheme(scheme);
    }
    [[nodiscard]] SessionBus* bus() override { return m_bus.get(); }
    [[nodiscard]] bool sessionEnding() const override { return m_session != nullptr && m_session->ending(); }
    [[nodiscard]] std::string openSender() const override { return m_instance->lastSender(); }

    void showInFolder(const std::vector<std::string>& paths) override {
      if (m_bus == nullptr) return;
      std::vector<std::string> uris;
      for (const std::string& path : paths) {
        std::string uri = "file://";
        for (const unsigned char c : path) {
          if (std::isalnum(c) != 0 || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') {
            uri += static_cast<char>(c);
          } else {
            uri += std::format("%{:02X}", c);
          }
        }
        uris.push_back(std::move(uri));
      }
      if (m_fileManager == nullptr) {
        m_fileManager = sdbus::createProxy(m_bus->connection(), sdbus::ServiceName{"org.freedesktop.FileManager1"},
                                           sdbus::ObjectPath{"/org/freedesktop/FileManager1"});
      }
      m_fileManager->callMethodAsync("ShowItems").onInterface("org.freedesktop.FileManager1").withArguments(uris, std::string())
          .uponReplyInvoke([](std::optional<sdbus::Error> error) {
            if (error) kLog.warn("ShowItems: {}", error->getMessage());
          });
    }

    void openWith(const std::string& appId, const std::string& uri) override {
      if (m_bus == nullptr) {
        openByDefault(uri);
        return;
      }
      auto& proxy = m_openTargets[appId];
      if (proxy == nullptr) {
        proxy = sdbus::createProxy(m_bus->connection(), sdbus::ServiceName{appId},
                                   sdbus::ObjectPath{SingleInstance::objectPathFor(appId)});
      }
      // The call starts a D-Bus activatable app that is not running; an app that is not installed fails it.
      proxy->callMethodAsync("Open").onInterface("org.freedesktop.Application").withTimeout(kOpenTimeoutUs)
          .withArguments(std::vector<std::string>{uri}, std::map<std::string, sdbus::Variant>{})
          .uponReplyInvoke([this, appId, uri](std::optional<sdbus::Error> error) {
            if (!error) return;
            kLog.info("{} did not take {} ({}); using the default handler", appId, uri, error->getMessage());
            openByDefault(uri);
          });
    }

  private:
    static constexpr uint64_t kOpenTimeoutUs = 10'000'000;

    static void openByDefault(const std::string& uri) {
      GError* error = nullptr;
      if (!app_launch::openUri(uri, [](const std::string&) { return std::string(); }, &error)) {
        kLog.warn("open {}: {}", uri, error != nullptr ? error->message : "?");
        g_clear_error(&error);
      }
    }

    std::string m_name;
    Callbacks m_callbacks;
    std::unique_ptr<SessionBus> m_bus;
    std::unique_ptr<SessionBusPollSource> m_busSource;
    std::unique_ptr<sdbus::IProxy> m_fileManager;
    std::map<std::string, std::unique_ptr<sdbus::IProxy>> m_openTargets;
    std::unique_ptr<Appearance> m_appearance; // after the bus: it uses it
    std::unique_ptr<SessionMonitor> m_session;
    std::unique_ptr<AtspiPollSource> m_atspi;
    DirectoryWatcher m_dirs;
    std::unique_ptr<IconThemePollSource> m_iconTheme; // after m_dirs: it unwatches on destruction
    std::unique_ptr<SingleInstance> m_instance;
  };
} // namespace

std::unique_ptr<AppServices> createAppServices(
    const std::string& appId, const std::string& appName, bool singleInstance, AppServices::Callbacks callbacks
) {
  return std::make_unique<SessionServices>(appId, appName, singleInstance, std::move(callbacks));
}

bool forwardLaunch(const std::string& appId, const std::vector<std::string>& uris, const std::string& action) {
  try {
    SessionBus bus;
    SingleInstance instance(&bus, appId);
    return instance.forwardIfRunning(uris, action);
  } catch (const std::exception& e) {
    kLog.debug("no forward before start ({})", e.what());
  }
  return false;
}

std::vector<std::string> serveAppZygote(
    const std::string& name, const std::function<void()>& warmup,
    const std::function<bool(const std::vector<std::string>& argv)>& accept
) {
  return process::zygote::serve(name, [&warmup] {
    if (!warmup) return;
    warmup();
    // Mesa's EGL vendor and its gallium driver: loading and relocating them is ~30 ms of each child's EGL init. Mesa
    // starts no thread on load; serve() checks that. Other vendors are not loaded here.
    dlopen("libEGL_mesa.so.0", RTLD_NOW | RTLD_LOCAL);
  }, [&accept](const process::zygote::Request& request) { return accept(request.argv); }).argv;
}
