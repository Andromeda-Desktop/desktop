// A long-lived data-control client for the clipboard gate (rule CB1): it holds a device on both the ext and the legacy
// protocol and reports what the compositor shows it, so a check can follow the keyboard focus from one client to
// another. Commands arrive one per line on stdin, results go to stdout one per line:
//   state                           -> state ext=<sel>/<pri> legacy=<sel>/<pri>, each "offer" or "none"
//   events                          -> events ext=<n>/<n> legacy=<n>/<n>: the selection and primary_selection events each
//                                      device has received so far, withdrawals included
//   receive <ext|legacy> <sel|pri> [stale]
//                                   -> received <api> <kind> len=<n> data=<text>, or "no-offer". "stale" uses the last
//                                      offer the device was ever given, even after it was withdrawn.
//   set <ext|legacy> <sel|pri> <label> <text>
//                                   -> set <api> <kind> <label>; later "cancelled <api> <label>" when refused or
//                                      replaced, and "sent <api> <label>" when a reader asked for the data
//   answer <serial> <0|1>           -> answers a "blocked <serial> app=<id>" line, which only a trusted copy of this
//                                      client named andromeda-shell gets; "blocked-end <serial>" ends that wait
//   sync <tag>                      -> synced <tag>
//   quit
// It prints "ready ext=<0|1> legacy=<0|1>" once its globals are known (1 = the manager was advertised).

#include "desktop-unstable-v1-client-protocol.h"
#include "ext-data-control-v1-client-protocol.h"
#include "wlr-data-control-unstable-v1-client-protocol.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <memory>
#include <poll.h>
#include <print>
#include <sstream>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>
#include <wayland-client.h>

namespace {
  constexpr const char* kMimeType = "text/plain;charset=utf-8";

  struct ExtApi {
    static constexpr const char* kName = "ext";
    using Manager = ext_data_control_manager_v1;
    using Device = ext_data_control_device_v1;
    using Offer = ext_data_control_offer_v1;
    using Source = ext_data_control_source_v1;
    using DeviceListener = ext_data_control_device_v1_listener;
    using SourceListener = ext_data_control_source_v1_listener;
    static Device* device(Manager* manager, wl_seat* seat) {
      return ext_data_control_manager_v1_get_data_device(manager, seat);
    }
    static Source* source(Manager* manager) { return ext_data_control_manager_v1_create_data_source(manager); }
    static void addDeviceListener(Device* device, const DeviceListener* listener, void* data) {
      ext_data_control_device_v1_add_listener(device, listener, data);
    }
    static void addSourceListener(Source* source, const SourceListener* listener, void* data) {
      ext_data_control_source_v1_add_listener(source, listener, data);
    }
    static void offerMime(Source* source) { ext_data_control_source_v1_offer(source, kMimeType); }
    static void setSelection(Device* device, Source* source) {
      ext_data_control_device_v1_set_selection(device, source);
    }
    static void setPrimary(Device* device, Source* source) {
      ext_data_control_device_v1_set_primary_selection(device, source);
    }
    static void receive(Offer* offer, int fd) { ext_data_control_offer_v1_receive(offer, kMimeType, fd); }
  };

  struct LegacyApi {
    static constexpr const char* kName = "legacy";
    using Manager = zwlr_data_control_manager_v1;
    using Device = zwlr_data_control_device_v1;
    using Offer = zwlr_data_control_offer_v1;
    using Source = zwlr_data_control_source_v1;
    using DeviceListener = zwlr_data_control_device_v1_listener;
    using SourceListener = zwlr_data_control_source_v1_listener;
    static Device* device(Manager* manager, wl_seat* seat) {
      return zwlr_data_control_manager_v1_get_data_device(manager, seat);
    }
    static Source* source(Manager* manager) { return zwlr_data_control_manager_v1_create_data_source(manager); }
    static void addDeviceListener(Device* device, const DeviceListener* listener, void* data) {
      zwlr_data_control_device_v1_add_listener(device, listener, data);
    }
    static void addSourceListener(Source* source, const SourceListener* listener, void* data) {
      zwlr_data_control_source_v1_add_listener(source, listener, data);
    }
    static void offerMime(Source* source) { zwlr_data_control_source_v1_offer(source, kMimeType); }
    static void setSelection(Device* device, Source* source) {
      zwlr_data_control_device_v1_set_selection(device, source);
    }
    static void setPrimary(Device* device, Source* source) {
      zwlr_data_control_device_v1_set_primary_selection(device, source);
    }
    static void receive(Offer* offer, int fd) { zwlr_data_control_offer_v1_receive(offer, kMimeType, fd); }
  };

  bool writeAll(int fd, std::string_view payload) {
    size_t written = 0;
    while (written < payload.size()) {
      const ssize_t result = write(fd, payload.data() + written, payload.size() - written);
      if (result < 0 && errno == EINTR) {
        continue;
      }
      if (result <= 0) {
        return false;
      }
      written += static_cast<size_t>(result);
    }
    return true;
  }

  // Reads until EOF; false on a timeout with the descriptor still open.
  bool readAll(int fd, std::string& out) {
    std::array<char, 256> buffer{};
    while (true) {
      pollfd descriptor{.fd = fd, .events = POLLIN, .revents = 0};
      const int ready = poll(&descriptor, 1, 2000);
      if (ready < 0 && errno == EINTR) {
        continue;
      }
      if (ready <= 0) {
        return false;
      }
      const ssize_t count = read(fd, buffer.data(), buffer.size());
      if (count < 0 && errno == EINTR) {
        continue;
      }
      if (count <= 0) {
        return count == 0;
      }
      out.append(buffer.data(), static_cast<size_t>(count));
    }
  }

  template <typename Api> class Channel {
  public:
    Channel(wl_display* display, typename Api::Manager* manager, wl_seat* seat)
        : m_display(display), m_manager(manager), m_device(Api::device(manager, seat)) {
      Api::addDeviceListener(m_device, &kDeviceListener, this);
    }

    [[nodiscard]] std::string state() const {
      return std::string(Api::kName) + "=" + (m_selection != nullptr ? "offer" : "none") + "/"
          + (m_primary != nullptr ? "offer" : "none");
    }

    // Every selection and primary_selection event the device has received, withdrawals included.
    [[nodiscard]] std::string events() const {
      return std::string(Api::kName) + "=" + std::to_string(m_selectionEvents) + "/" + std::to_string(m_primaryEvents);
    }

    void receive(bool primary, bool stale) {
      typename Api::Offer* offer =
          primary ? (stale ? m_staleLastPrimary : m_primary) : (stale ? m_staleLastSelection : m_selection);
      const char* kind = primary ? "pri" : "sel";
      if (offer == nullptr) {
        std::println("received {} {} no-offer", Api::kName, kind);
        return;
      }
      int fds[2];
      if (pipe(fds) < 0) {
        std::println("received {} {} pipe-failed", Api::kName, kind);
        return;
      }
      Api::receive(offer, fds[1]);
      close(fds[1]);
      wl_display_roundtrip(m_display);
      std::string data;
      const bool complete = readAll(fds[0], data);
      close(fds[0]);
      if (!complete) {
        std::println("received {} {} timeout", Api::kName, kind);
        return;
      }
      std::println("received {} {} len={} data={}", Api::kName, kind, data.size(), data);
    }

    void set(bool primary, const std::string& label, const std::string& text) {
      auto source = std::make_unique<SourceState>();
      source->channel = this;
      source->label = label;
      source->text = text;
      source->source = Api::source(m_manager);
      Api::addSourceListener(source->source, &kSourceListener, source.get());
      Api::offerMime(source->source);
      if (primary) {
        Api::setPrimary(m_device, source->source);
      } else {
        Api::setSelection(m_device, source->source);
      }
      m_sources.push_back(std::move(source));
      wl_display_roundtrip(m_display);
      std::println("set {} {} {}", Api::kName, primary ? "pri" : "sel", label);
    }

  private:
    struct SourceState {
      Channel* channel = nullptr;
      typename Api::Source* source = nullptr;
      std::string label;
      std::string text;
    };

    static void onDataOffer(void*, typename Api::Device*, typename Api::Offer*) {}

    static void onSelection(void* data, typename Api::Device*, typename Api::Offer* offer) {
      auto* self = static_cast<Channel*>(data);
      ++self->m_selectionEvents;
      self->m_selection = offer;
      if (offer != nullptr) {
        self->m_staleLastSelection = offer;
      }
    }

    static void onPrimary(void* data, typename Api::Device*, typename Api::Offer* offer) {
      auto* self = static_cast<Channel*>(data);
      ++self->m_primaryEvents;
      self->m_primary = offer;
      if (offer != nullptr) {
        self->m_staleLastPrimary = offer;
      }
    }

    static void onFinished(void*, typename Api::Device*) { std::println("finished"); }

    static void onSend(void* data, typename Api::Source*, const char*, int fd) {
      auto* source = static_cast<SourceState*>(data);
      writeAll(fd, source->text);
      close(fd);
      std::println("sent {} {}", Api::kName, source->label);
    }

    static void onCancelled(void* data, typename Api::Source*) {
      auto* source = static_cast<SourceState*>(data);
      std::println("cancelled {} {}", Api::kName, source->label);
    }

    static inline const typename Api::DeviceListener kDeviceListener{
        .data_offer = onDataOffer,
        .selection = onSelection,
        .finished = onFinished,
        .primary_selection = onPrimary,
    };
    static inline const typename Api::SourceListener kSourceListener{.send = onSend, .cancelled = onCancelled};

    wl_display* m_display;
    typename Api::Manager* m_manager;
    typename Api::Device* m_device;
    typename Api::Offer* m_selection = nullptr;
    typename Api::Offer* m_primary = nullptr;
    typename Api::Offer* m_staleLastSelection = nullptr;
    typename Api::Offer* m_staleLastPrimary = nullptr;
    unsigned m_selectionEvents = 0;
    unsigned m_primaryEvents = 0;
    std::vector<std::unique_ptr<SourceState>> m_sources;
  };

  struct Globals {
    wl_seat* seat = nullptr;
    ext_data_control_manager_v1* ext = nullptr;
    zwlr_data_control_manager_v1* legacy = nullptr;
    bool wantShell = false;
    dsk_shell_v1* shell = nullptr;
  };

  void registryGlobal(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t version) {
    auto& globals = *static_cast<Globals*>(data);
    if (std::strcmp(interface, wl_seat_interface.name) == 0 && globals.seat == nullptr) {
      globals.seat = static_cast<wl_seat*>(wl_registry_bind(registry, name, &wl_seat_interface, 1));
    } else if (std::strcmp(interface, ext_data_control_manager_v1_interface.name) == 0) {
      globals.ext = static_cast<ext_data_control_manager_v1*>(
          wl_registry_bind(registry, name, &ext_data_control_manager_v1_interface, std::min(version, 1U))
      );
    } else if (std::strcmp(interface, zwlr_data_control_manager_v1_interface.name) == 0) {
      globals.legacy = static_cast<zwlr_data_control_manager_v1*>(
          wl_registry_bind(registry, name, &zwlr_data_control_manager_v1_interface, std::min(version, 2U))
      );
    } else if (globals.wantShell && std::strcmp(interface, dsk_shell_v1_interface.name) == 0) {
      globals.shell = static_cast<dsk_shell_v1*>(
          wl_registry_bind(registry, name, &dsk_shell_v1_interface, std::min(version, 20U))
      );
    }
  }

  // A dispatcher, because a listener needs a handler for each of the shell's events.
  int onShellEvent(const void*, void*, uint32_t, const wl_message* message, wl_argument* args) {
    const std::string_view event = message->name;
    if (event == "clipboard_blocked") {
      std::println("blocked {} app={}", args[0].u, args[1].s);
    } else if (event == "clipboard_blocked_end") {
      std::println("blocked-end {}", args[0].u);
    }
    return 0;
  }

  void registryRemove(void*, wl_registry*, uint32_t) {}

  constexpr wl_registry_listener kRegistryListener{.global = registryGlobal, .global_remove = registryRemove};

  struct Session {
    wl_display* display = nullptr;
    std::unique_ptr<Channel<ExtApi>> ext;
    std::unique_ptr<Channel<LegacyApi>> legacy;
    dsk_shell_v1* shell = nullptr;
  };

  // False when the command ends the run.
  bool runCommand(Session& session, const std::string& line) {
    std::istringstream words(line);
    std::string command;
    words >> command;
    if (command == "quit") {
      return false;
    }
    if (command == "sync") {
      std::string tag;
      words >> tag;
      wl_display_roundtrip(session.display);
      std::println("synced {}", tag);
      return true;
    }
    if (command == "state") {
      wl_display_roundtrip(session.display);
      std::println(
          "state {} {}", session.ext ? session.ext->state() : "ext=absent",
          session.legacy ? session.legacy->state() : "legacy=absent"
      );
      return true;
    }
    if (command == "events") {
      wl_display_roundtrip(session.display);
      std::println(
          "events {} {}", session.ext ? session.ext->events() : "ext=absent",
          session.legacy ? session.legacy->events() : "legacy=absent"
      );
      return true;
    }
    if (command == "answer" && session.shell != nullptr) {
      uint32_t serial = 0;
      uint32_t allow = 0;
      words >> serial >> allow;
      dsk_shell_v1_clipboard_answer(session.shell, serial, allow);
      return true;
    }
    std::string api;
    std::string kind;
    words >> api >> kind;
    const bool primary = kind == "pri";
    if ((api != "ext" && api != "legacy") || (!primary && kind != "sel")) {
      std::println("error bad command: {}", line);
      return true;
    }
    if (command == "receive") {
      std::string flag;
      words >> flag;
      wl_display_roundtrip(session.display);
      if (api == "ext" && session.ext) {
        session.ext->receive(primary, flag == "stale");
      } else if (api == "legacy" && session.legacy) {
        session.legacy->receive(primary, flag == "stale");
      } else {
        std::println("received {} {} no-manager", api, kind);
      }
      return true;
    }
    if (command == "set") {
      std::string label;
      std::string text;
      words >> label >> text;
      if (api == "ext" && session.ext) {
        session.ext->set(primary, label, text);
      } else if (api == "legacy" && session.legacy) {
        session.legacy->set(primary, label, text);
      } else {
        std::println("set {} {} no-manager", api, kind);
      }
      return true;
    }
    std::println("error bad command: {}", line);
    return true;
  }

  // Waits for stdin or the compositor; events are dispatched whenever the display is readable so a source is served
  // while the client sits idle.
  int run(Session& session) {
    std::string pending;
    bool stdinOpen = true;
    while (stdinOpen) {
      if (wl_display_dispatch_pending(session.display) < 0) {
        std::println(stderr, "data-control-gate-client: the display failed");
        return 1;
      }
      wl_display_flush(session.display);
      while (wl_display_prepare_read(session.display) != 0) {
        wl_display_dispatch_pending(session.display);
      }
      std::array<pollfd, 2> descriptors{{
          {.fd = wl_display_get_fd(session.display), .events = POLLIN, .revents = 0},
          {.fd = STDIN_FILENO, .events = POLLIN, .revents = 0},
      }};
      if (poll(descriptors.data(), descriptors.size(), -1) < 0 && errno != EINTR) {
        wl_display_cancel_read(session.display);
        return 1;
      }
      if ((descriptors[0].revents & (POLLERR | POLLHUP)) != 0) {
        wl_display_cancel_read(session.display);
        return 1;
      }
      if ((descriptors[0].revents & POLLIN) != 0) {
        if (wl_display_read_events(session.display) < 0) {
          return 1;
        }
      } else {
        wl_display_cancel_read(session.display);
      }
      if ((descriptors[1].revents & (POLLIN | POLLHUP)) == 0) {
        continue;
      }
      std::array<char, 512> buffer{};
      const ssize_t count = read(STDIN_FILENO, buffer.data(), buffer.size());
      if (count <= 0) {
        stdinOpen = false;
        break;
      }
      pending.append(buffer.data(), static_cast<size_t>(count));
      for (size_t newline = pending.find('\n'); newline != std::string::npos; newline = pending.find('\n')) {
        const std::string line = pending.substr(0, newline);
        pending.erase(0, newline + 1);
        if (!runCommand(session, line)) {
          return 0;
        }
        std::fflush(stdout);
      }
    }
    return 0;
  }
} // namespace

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  Session session;
  session.display = wl_display_connect(nullptr);
  if (session.display == nullptr) {
    std::println(stderr, "data-control-gate-client: cannot connect to WAYLAND_DISPLAY");
    return 1;
  }
  Globals globals{.wantShell = argc > 0 && std::string_view(argv[0]).ends_with("/andromeda-shell")};
  wl_registry* registry = wl_display_get_registry(session.display);
  wl_registry_add_listener(registry, &kRegistryListener, &globals);
  wl_display_roundtrip(session.display);
  if (globals.seat == nullptr) {
    std::println(stderr, "data-control-gate-client: wl_seat is unavailable");
    return 1;
  }
  if (globals.ext != nullptr) {
    session.ext = std::make_unique<Channel<ExtApi>>(session.display, globals.ext, globals.seat);
  }
  if (globals.legacy != nullptr) {
    session.legacy = std::make_unique<Channel<LegacyApi>>(session.display, globals.legacy, globals.seat);
  }
  if (globals.shell != nullptr) {
    session.shell = globals.shell;
    wl_proxy_add_dispatcher(reinterpret_cast<wl_proxy*>(globals.shell), onShellEvent, nullptr, nullptr);
  }
  wl_display_roundtrip(session.display);
  std::println("ready ext={} legacy={}", globals.ext != nullptr ? 1 : 0, globals.legacy != nullptr ? 1 : 0);
  const int status = run(session);
  wl_display_disconnect(session.display);
  return status;
}
