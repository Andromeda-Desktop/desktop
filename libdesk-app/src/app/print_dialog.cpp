#include "app/print_dialog.h"

#include "core/deferred_call.h"
#include "core/log.h"
#include "dbus/session_bus.h"
#include "protocols/bus_names.h"

#include <sdbus-c++/sdbus-c++.h>

#include <atomic>
#include <cstdint>
#include <format>
#include <map>
#include <optional>
#include <random>
#include <utility>

namespace desk {

  namespace {
    constexpr Logger kLog("print-dialog");
    const sdbus::ObjectPath kPath{"/org/freedesktop/portal/desktop"};
    constexpr auto kPrint = "org.freedesktop.portal.Print";
    std::atomic<std::uint64_t> nextRequestId = 0;
  } // namespace

  struct PrintDialog::Impl {
    SessionBus* bus = nullptr;
    std::unique_ptr<sdbus::IProxy> portal;
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);
  };

  PrintDialog::PrintDialog(SessionBus* bus) : m_impl(std::make_unique<Impl>()) { m_impl->bus = bus; }

  PrintDialog::~PrintDialog() = default;

  bool PrintDialog::supported() { return true; }

  void PrintDialog::print(const std::string& parentWindow, const std::string& title, int document,
                          std::function<void()> failed) {
    if (m_impl->bus == nullptr) {
      kLog.warn("print portal: no session bus");
      failed();
      return;
    }
    try {
      if (!m_impl->portal) {
        m_impl->portal = sdbus::createProxy(m_impl->bus->connection(), sdbus::ServiceName{busname::kPortalFrontend}, kPath);
      }
      std::random_device random;
      const std::map<std::string, sdbus::Variant> options{
          {"handle_token", sdbus::Variant{std::format("desk_print{:016x}_{:08x}{:08x}", ++nextRequestId, random(), random())}},
          {"modal", sdbus::Variant{true}},
      };
      // Without the token of an earlier PreparePrint the portal shows the dialog itself. Its answer (printed, or
      // cancelled) needs nothing from the app, so nobody listens for the request's Response.
      m_impl->portal->callMethodAsync("Print")
          .onInterface(kPrint)
          .withArguments(parentWindow, title, sdbus::UnixFd{document}, options)
          .uponReplyInvoke([alive = std::weak_ptr<bool>(m_impl->alive), failed](std::optional<sdbus::Error> error,
                                                                             const sdbus::ObjectPath& /*handle*/) {
            if (!error) {
              return;
            }
            kLog.warn("Print: {}", error->getMessage());
            if (const auto live = alive.lock()) {
              DeferredCall::callLaterIfAlive(live, failed);
            }
          });
    } catch (const sdbus::Error& e) {
      kLog.warn("print portal: {}", e.getMessage());
      failed();
    }
  }

} // namespace desk
