#include "input/screen_reader.h"

#include "core/bus_caller.h"
#include "core/log.h"
#include "core/process.h"
#include "core/render_device.h"
#include "core/session_state.h"
#include "input/event_time.h"
#include "input/keyboard.h"
#include "input/keyboards.h"
#include "policy/policy_context.h"
#include "policy/server_requests.h"
#include "protocols/bus_names.h"
#include "server/desktop_settings_manager.h"
#include "wlr.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <sys/syscall.h>
#include <systemd/sd-bus.h>
#include <unistd.h>
#include <utility>
#include <vector>
#include <xkbcommon/xkbcommon.h>

namespace andromeda {

  namespace {

    constexpr Logger kLog("screen-reader");
    constexpr const char* kName = "org.freedesktop.a11y.Manager";
    constexpr const char* kPath = "/org/freedesktop/a11y/Manager";
    constexpr const char* kInterface = "org.freedesktop.a11y.KeyboardMonitor";
    constexpr const char* kProgram = "orca";

    using MessageRef = std::unique_ptr<sd_bus_message, decltype(&sd_bus_message_unref)>;

    bool readGrabs(
        sd_bus_message* message, std::vector<std::uint32_t>& modifiers, std::vector<ReaderKeystroke>& keystrokes
    ) {
      std::uint32_t value = 0;
      if (sd_bus_message_enter_container(message, SD_BUS_TYPE_ARRAY, "u") <= 0) {
        return false;
      }
      while (sd_bus_message_read(message, "u", &value) > 0) {
        modifiers.push_back(value);
      }
      if (sd_bus_message_exit_container(message) < 0
          || sd_bus_message_enter_container(message, SD_BUS_TYPE_ARRAY, "(uu)") <= 0) {
        return false;
      }
      ReaderKeystroke stroke;
      while (sd_bus_message_read(message, "(uu)", &stroke.keysym, &stroke.state) > 0) {
        keystrokes.push_back(stroke);
      }
      return sd_bus_message_exit_container(message) >= 0;
    }

  } // namespace

  ScreenReader::ScreenReader(const PolicyContext& context) : m_context(context) {}

  ScreenReader::~ScreenReader() {
    endProcess();
    dropClient();
  }

  void ScreenReader::setEnabled(bool enabled) {
    apply(enabled ? ReaderEvent::Enabled : ReaderEvent::Disabled);
    if (m_life.state() == ReaderState::Off) {
      dropClient();
    }
  }

  void ScreenReader::apply(ReaderEvent event) {
    switch (m_life.advance(event, monotonicNowMsec())) {
    case ReaderAction::None:
      return;
    case ReaderAction::OwnName:
      m_notice.clear();
      ownName();
      return;
    case ReaderAction::Start:
      start();
      return;
    case ReaderAction::Stop:
      stop();
      return;
    case ReaderAction::GiveUp:
      giveUp(event);
      return;
    }
  }

  void ScreenReader::ownName() {
    if (resolveExecutable(kProgram).empty()) {
      apply(ReaderEvent::NotInstalled);
      return;
    }
    wl_event_loop* loop = wl_display_get_event_loop(m_context.model.device.display());
    m_repeatTimer = wl_event_loop_add_timer(loop, onRepeat, this);
    m_bus = std::make_unique<bus::Client>(loop, bus::Kind::User);
    m_bus->onChange([this](sd_bus* opened) {
      if (opened == nullptr) {
        apply(ReaderEvent::BusLost);
      } else if (m_life.state() == ReaderState::Starting) {
        publish();
      }
    });
    publish();
  }

  // While there is no bus this does nothing: onChange runs it again.
  void ScreenReader::publish() {
    sd_bus* bus = m_bus->get();
    if (bus == nullptr) {
      return;
    }
    static const sd_bus_vtable kVtable[] = {
        SD_BUS_VTABLE_START(0),
        SD_BUS_METHOD("GrabKeyboard", "", "", onCall, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("UngrabKeyboard", "", "", onCall, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("WatchKeyboard", "", "", onCall, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("UnwatchKeyboard", "", "", onCall, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("SetKeyGrabs", "aua(uu)", "", onCall, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_SIGNAL("KeyEvent", "buuuq", 0),
        SD_BUS_VTABLE_END,
    };
    const bool offered =
        sd_bus_add_object_vtable(bus, m_bus->keep(), kPath, kInterface, kVtable, this) >= 0
        && sd_bus_match_signal_async(
               bus, m_bus->keep(), busname::kDaemon, busname::kDaemonPath, busname::kDaemon, "NameOwnerChanged",
               onNameOwnerChanged, nullptr, this
           )
            >= 0
        && sd_bus_request_name_async(bus, m_bus->keep(), kName, 0, onName, this) >= 0;
    m_bus->sent();
    if (!offered) {
      apply(ReaderEvent::NameTaken);
    }
  }

  int ScreenReader::onName(sd_bus_message* reply, void* data, sd_bus_error* /*error*/) {
    auto* self = static_cast<ScreenReader*>(data);
    std::uint32_t result = 0;
    // 1: this connection is the owner now; 4: it was already.
    const bool owned = sd_bus_message_is_method_error(reply, nullptr) == 0
        && sd_bus_message_read(reply, "u", &result) >= 0
        && (result == 1 || result == 4);
    self->apply(owned ? ReaderEvent::NameOwned : ReaderEvent::NameTaken);
    return 0;
  }

  void ScreenReader::releaseName() {
    if (m_bus != nullptr && m_bus->get() != nullptr) {
      (void)sd_bus_release_name_async(m_bus->get(), nullptr, kName, nullptr, nullptr);
      m_bus->sent();
    }
  }

  void ScreenReader::dropClient() {
    releaseName();
    m_bus.reset();
    stopRepeat();
    if (m_repeatTimer != nullptr) {
      wl_event_source_remove(m_repeatTimer);
      m_repeatTimer = nullptr;
    }
  }

  void ScreenReader::start() {
    const std::string path = resolveExecutable(kProgram);
    if (path.empty()) {
      apply(ReaderEvent::NotInstalled);
      return;
    }
    char* const argv[] = {const_cast<char*>(kProgram), const_cast<char*>("--replace"), nullptr};
    const pid_t pid = m_context.requests.forkInOwnScope(kProgram, "Andromeda screen reader", [&path, &argv] {
      (void)closeChildFileDescriptors();
      const int null = open("/dev/null", O_RDONLY | O_CLOEXEC);
      if (null >= 0) {
        (void)dup2(null, STDIN_FILENO);
      }
      execv(path.c_str(), argv);
    });
    if (pid < 0) {
      kLog.warn("cannot start {}: {}", path, std::strerror(errno));
      apply(ReaderEvent::SpawnFailed);
      return;
    }
    // The child reaper may have collected it already; then it has exited.
    const int pidfd = static_cast<int>(syscall(SYS_pidfd_open, pid, 0));
    if (pidfd < 0) {
      apply(ReaderEvent::Exited);
      return;
    }
    m_pid = pid;
    m_pidfd = pidfd;
    m_exitSource = wl_event_loop_add_fd(
        wl_display_get_event_loop(m_context.model.device.display()), pidfd, WL_EVENT_READABLE, onExit, this
    );
    if (m_exitSource == nullptr) {
      endProcess();
      apply(ReaderEvent::SpawnFailed);
    }
  }

  int ScreenReader::onExit(int /*fd*/, uint32_t /*mask*/, void* data) {
    auto* self = static_cast<ScreenReader*>(data);
    kLog.warn("the screen reader exited");
    self->stop();
    self->apply(ReaderEvent::Exited);
    return 0;
  }

  void ScreenReader::endProcess() {
    if (m_exitSource != nullptr) {
      wl_event_source_remove(m_exitSource);
      m_exitSource = nullptr;
    }
    if (m_pidfd >= 0) {
      (void)syscall(SYS_pidfd_send_signal, m_pidfd, SIGTERM, nullptr, 0);
      close(m_pidfd);
      m_pidfd = -1;
    }
    m_pid = -1;
  }

  void ScreenReader::stop() {
    endProcess();
    m_client.clear();
    m_grabs.clear();
    stopRepeat();
  }

  // The write reloads the config, which turns this off and shows the notice with the other diagnostics.
  void ScreenReader::giveUp(ReaderEvent cause) {
    stop();
    releaseName();
    const char* why = "Orca could not be started";
    if (cause == ReaderEvent::NotInstalled) {
      why = "Orca is not installed";
    } else if (cause == ReaderEvent::NameTaken) {
      why = "its keyboard service could not be offered on the session bus";
    } else if (cause == ReaderEvent::Exited) {
      why = "Orca kept stopping";
    }
    m_notice = std::string("The screen reader was turned off: ") + why;
    kLog.warn("{}", m_notice);
    if (DesktopSettingsManager* settings = m_context.parts.desktopSettings.get()) {
      settings->write("input.accessibility.screen_reader", "false");
    }
  }

  int ScreenReader::onCall(sd_bus_message* message, void* data, sd_bus_error* error) {
    auto* self = static_cast<ScreenReader*>(data);
    const char* sender = sd_bus_message_get_sender(message);
    if (sender == nullptr || self->m_pid <= 0) {
      return sd_bus_error_set(error, SD_BUS_ERROR_ACCESS_DENIED, "only the session's screen reader may call this");
    }
    if (self->m_client == sender) {
      self->answer(message);
      return 1;
    }
    const std::shared_ptr<sd_bus_message> held(sd_bus_message_ref(message), sd_bus_message_unref);
    const bool asked =
        bus::askCaller(*self->m_bus, sender, [self, held, name = std::string(sender)](std::optional<std::uint32_t> pid) {
          // A live process with our live child's pid is our child.
          if (pid && self->m_pid > 0 && *pid == static_cast<std::uint32_t>(self->m_pid)
              && bus::processAlive(self->m_pidfd)) {
            self->m_client = name;
            self->answer(held.get());
          } else {
            (void)sd_bus_reply_method_errorf(
                held.get(), SD_BUS_ERROR_ACCESS_DENIED, "only the session's screen reader may call this"
            );
          }
          if (self->m_bus != nullptr) {
            self->m_bus->sent();
          }
        });
    return asked ? 1 : -EIO;
  }

  void ScreenReader::answer(sd_bus_message* message) {
    const std::string_view member = sd_bus_message_get_member(message);
    if (member == "WatchKeyboard" || member == "UnwatchKeyboard") {
      m_grabs.watch(member == "WatchKeyboard");
    } else if (member == "GrabKeyboard" || member == "UngrabKeyboard") {
      m_grabs.grabAll(member == "GrabKeyboard");
    } else {
      std::vector<std::uint32_t> modifiers;
      std::vector<ReaderKeystroke> keystrokes;
      if (!readGrabs(message, modifiers, keystrokes)) {
        (void)sd_bus_reply_method_errorf(message, SD_BUS_ERROR_INVALID_ARGS, "expected modifiers and keystrokes");
        return;
      }
      m_grabs.setGrabs(std::move(modifiers), std::move(keystrokes));
    }
    (void)sd_bus_reply_method_return(message, "");
  }

  int ScreenReader::onNameOwnerChanged(sd_bus_message* signal, void* data, sd_bus_error* /*error*/) {
    auto* self = static_cast<ScreenReader*>(data);
    const char* name = nullptr;
    const char* oldOwner = nullptr;
    const char* newOwner = nullptr;
    if (sd_bus_message_read(signal, "sss", &name, &oldOwner, &newOwner) >= 0 && self->m_client == name
        && newOwner[0] == '\0') {
      self->m_client.clear();
      self->m_grabs.clear();
      self->stopRepeat();
    }
    return 0;
  }

  bool ScreenReader::key(Keyboard& keyboard, wlr_keyboard_key_event& event, uint32_t modifiers, bool reserved) {
    wlr_keyboard* wlr = keyboard.wlr();
    const bool pressed = event.state == WL_KEYBOARD_KEY_STATE_PRESSED;
    const xkb_keycode_t code = event.keycode + 8;
    const ReaderVerdict verdict = m_grabs.key(
        {
            .source = reinterpret_cast<std::uintptr_t>(&keyboard),
            .code = event.keycode,
            .keysym = xkb_state_key_get_one_sym(wlr->xkb_state, code),
            .state = modifiers & 0xFFU,
            .timeMs = event.time_msec,
            .pressed = pressed,
            .locked = m_context.model.session.locked() || m_context.requests.lockPending(),
            .reserved = reserved,
        },
        static_cast<std::uint32_t>(wlr->repeat_info.delay)
    );
    if (verdict.report) {
      emit(keyboard, event.keycode, modifiers, !pressed);
    }
    if (pressed || (m_repeatKeyboard == &keyboard && m_repeatCode == event.keycode)) {
      stopRepeat();
    }
    if (pressed && verdict.report && m_repeatTimer != nullptr && wlr->repeat_info.rate > 0
        && xkb_keymap_key_repeats(wlr->keymap, code) != 0) {
      m_repeatKeyboard = &keyboard;
      m_repeatCode = event.keycode;
      wl_event_source_timer_update(m_repeatTimer, wlr->repeat_info.delay);
    }
    if (!verdict.updateState) {
      event.update_state = false;
    }
    return verdict.consume;
  }

  void ScreenReader::emit(Keyboard& keyboard, uint32_t code, uint32_t modifiers, bool released) {
    sd_bus* bus = m_bus != nullptr ? m_bus->get() : nullptr;
    if (bus == nullptr || m_client.empty()) {
      return;
    }
    xkb_state* state = keyboard.wlr()->xkb_state;
    sd_bus_message* raw = nullptr;
    if (sd_bus_message_new_signal(bus, &raw, kPath, kInterface, "KeyEvent") < 0) {
      return;
    }
    const MessageRef signal(raw, sd_bus_message_unref);
    if (sd_bus_message_set_destination(signal.get(), m_client.c_str()) >= 0
        && sd_bus_message_append(
               signal.get(), "buuuq", static_cast<int>(released), modifiers & 0xFFU,
               xkb_state_key_get_one_sym(state, code + 8), xkb_state_key_get_utf32(state, code + 8),
               static_cast<std::uint16_t>(code + 8)
           )
            >= 0) {
      (void)sd_bus_send(bus, signal.get(), nullptr);
      m_bus->sent();
    }
  }

  int ScreenReader::onRepeat(void* data) {
    auto* self = static_cast<ScreenReader*>(data);
    Keyboard* keyboard = self->m_repeatKeyboard;
    if (keyboard == nullptr || self->m_context.model.session.locked() || keyboard->wlr()->repeat_info.rate <= 0) {
      self->stopRepeat();
      return 0;
    }
    self->emit(*keyboard, self->m_repeatCode, self->m_context.keyboards.modifiers(true), false);
    wl_event_source_timer_update(self->m_repeatTimer, std::max(1, 1000 / keyboard->wlr()->repeat_info.rate));
    return 0;
  }

  void ScreenReader::stopRepeat() {
    m_repeatKeyboard = nullptr;
    if (m_repeatTimer != nullptr) {
      wl_event_source_timer_update(m_repeatTimer, 0);
    }
  }

  void ScreenReader::forget(const Keyboard& keyboard) {
    m_grabs.forget(reinterpret_cast<std::uintptr_t>(&keyboard));
    if (m_repeatKeyboard == &keyboard) {
      stopRepeat();
    }
  }

} // namespace andromeda
