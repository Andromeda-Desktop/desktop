#include "app/app_loop.h"
#include "core/log.h"
#include "core/timer_manager.h"
#include "dbus/session_bus.h"
#include "dbus/session_bus_poll_source.h"
#include "files/file_ops_client.h"
#include "i18n/i18n.h"
#include "preview_service.h"
#include "preview_window.h"
#include "core/sys/sys.h"
#include "protocols/bus_names.h"

#include <chrono>
#include <cstring>
#include <map>
#include <gio/gio.h>

namespace {
  constexpr Logger kLog("preview");
  // A run of previews pays the start once (docs/search.md §5).
  constexpr std::chrono::minutes kIdleExit{5};

  std::string localPath(const std::string& uri) {
    GFile* file = g_file_new_for_uri(uri.c_str());
    char* path = g_file_is_native(file) ? g_file_get_path(file) : nullptr;
    std::string out = path != nullptr ? path : "";
    g_free(path);
    g_object_unref(file);
    return out;
  }
} // namespace

int main(int argc, char* argv[]) {
  sys::installCrashReports("andromeda-preview");
  i18n::Service::instance().setLanguage({});
  i18n::Service::instance().addDomain("preview", ANDROMEDA_TRANSLATIONS_DIR);
  AppLoop loop;
  if (!loop.initialize(true)) {
    kLog.error("no Wayland compositor");
    return 1;
  }
  SessionBus bus;
  SessionBusPollSource busSource(bus);
  loop.addSource(&busSource);
  FileOpsClient fileOps(bus);

  Timer idleExit;
  auto armIdleExit = [&] { idleExit.start(kIdleExit, [&] { loop.quit(0); }); };

  std::unique_ptr<sdbus::IProxy> portal;
  preview::PreviewService* servicePtr = nullptr;
  preview::PreviewWindow window(
      loop, fileOps,
      {.closed = [&] {
         armIdleExit();
         if (servicePtr) {
           servicePtr->emitClosed();
         }
       },
       .selection = [&](std::int32_t direction) {
         if (servicePtr != nullptr) {
           servicePtr->emitSelectionEvent(direction);
         }
       },
       .chooseApplication = [&](int fd) {
         try {
           if (!portal) {
             portal = sdbus::createProxy(bus.connection(), sdbus::ServiceName{busname::kPortalFrontend},
                                         sdbus::ObjectPath{"/org/freedesktop/portal/desktop"});
           }
           const std::map<std::string, sdbus::Variant> options{{"ask", sdbus::Variant{true}}};
           portal->callMethodAsync("OpenFile")
               .onInterface(sdbus::InterfaceName{"org.freedesktop.portal.OpenURI"})
               .withArguments(std::string{}, sdbus::UnixFd{fd}, options)
               .uponReplyInvoke([](std::optional<sdbus::Error> error, const sdbus::ObjectPath&) {
                 if (error) {
                   kLog.warn("Open With failed: {}", error->what());
                 }
               });
           return true;
         } catch (const sdbus::Error& error) {
           kLog.warn("Open With not sent: {}", error.what());
           return false;
         }
       }}
  );
  preview::PreviewService service(
      bus.connection(),
      {// Only local files: the helper and glycin open paths, never remote URIs.
       .localPath = [](const std::string& uri) {
         const std::string path = uri.starts_with("file:") ? localPath(uri) : std::string{};
         if (path.empty()) {
           kLog.info("ignoring non-local uri {}", uri);
         }
         return path;
       },
       .showFile =
           [&](const std::string& path, const std::string& handle, bool closeIfShown,
               std::uint32_t index, std::uint32_t total) {
             idleExit.stop();
             window.show(path, handle, closeIfShown, index, total);
           },
       .close = [&] { window.close(); }}
  );
  servicePtr = &service;
  if (!service.start()) {
    return 1;
  }

  // `andromeda-preview <file>` opens one file without a bus caller (development and tests).
  if (argc >= 2 && std::strlen(argv[1]) > 0) {
    GFile* file = g_file_new_for_commandline_arg(argv[1]);
    char* path = g_file_get_path(file);
    if (path != nullptr) {
      window.show(path, {}, false);
    }
    g_free(path);
    g_object_unref(file);
  } else {
    armIdleExit();
  }
  const int code = loop.run();
  servicePtr = nullptr;
  loop.removeSource(&busSource);
  return code;
}
