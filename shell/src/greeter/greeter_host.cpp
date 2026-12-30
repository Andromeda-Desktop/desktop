#include "greeter/greeter_host.h"

#include "config/config_types.h"
#include "core/deferred_call.h"
#include "core/files/resource_paths.h"
#include "core/freedesktop_key_file.h"
#include "core/log.h"
#include "core/sys/secure_wipe.h"
#include "protocols/async_file_writer.h"
#include "protocols/crash_capture.h"
#include "protocols/greeter_state.h"
#include "protocols/heap.h"
#include "core/timer_manager.h"
#include "core/ui_phase.h"
#include "dbus/andromeda/people_service.h"
#include "dbus/network/network_lock_client.h"
#include "dbus/power/power_profiles_service.h"
#include "dbus/reply_log.h"
#include "dbus/system_bus.h"
#include "dbus/system_bus_poll_source.h"
#include "dbus/upower/upower_service.h"
#include "greeter/greetd_client.h"
#include "greeter/lockscreen_sync.h"
#include "greeter/login_users.h"
#include "i18n/i18n.h"
#include "protocols/xdg_dirs.h"
#include "core/process/process.h"
#include "core/process/process_poll_source.h"
#include "render/core/shared_texture_cache.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/scene/input_dispatcher.h"
#include "render/scene/node.h"
#include "render/text/font_registry.h"
#include "time/time_format.h"
#include "time/time_locale.h"
#include "shell/auth/auth_chrome.h"
#include "shell/auth/auth_clock.h"
#include "shell/auth/auth_layout.h"
#include "shell/auth/auth_status_source.h"
#include "shell/auth/auth_column.h"
#include "shell/auth/clock_glass_sync.h"
#include "shell/auth/clock_search.h"
#include "shell/auth/clock_style.h"
#include "shell/auth/password_peek.h"
#include "shell/auth/ryoku_auth_scene.h"
#include "shell/auth/still_front.h"
#include "shell/osk/osk_overlay.h"
#include "shell/osk/osk_settings.h"
#include "ui/builders.h"
#include "ui/controls/image.h"
#include "ui/style.h"
#include "core/input/cursor_shape.h"
#include "core/input/key_modifiers.h"
#include "wayland/layer_surface.h"
#include "wayland/surface.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <atomic>
#include <malloc.h>
#include <cerrno>
#include <chrono>
#include <ctime>
#include <csignal>
#include <print>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <filesystem>
#include <format>
#include <linux/input-event-codes.h>
#include <fstream>
#include <memory>
#include <optional>
#include <poll.h>
#include <unistd.h>
#include <sstream>
#include <string>
#include "protocols/toml.h"
#include <vector>
#include <wayland-client-core.h>
#include <wayland-client-protocol.h>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {

  constexpr Logger kLog("greeter");
  // The default of [battery].warning_threshold; the greeter reads no user config.
  constexpr int kLowBatteryPercent = 10;
  // Root-owned, written by the appearance sync helper; the only config greeter mode reads.
  std::filesystem::path stateDir() {
    const char* dir = greeter_state::directoryOverride();
    return dir != nullptr ? dir : greeter_state::directory();
  }

  std::string readState(const char* name) {
    std::ifstream in(stateDir() / name);
    std::string value;
    std::getline(in, value);
    return value;
  }

  void writeState(const char* name, const std::string& value) {
    // Synchronous: the greeter exits once the session starts.
    if (!andromeda::writeFileReplacing(stateDir() / name, value + '\n')) {
      kLog.warn("cannot write {}", (stateDir() / name).string());
    }
  }

  std::atomic<bool> g_quit{false};
  // Fixed capacity, so typing never reallocates and leaves password prefixes in freed memory.
  constexpr std::size_t kPasswordCapacity = 1024;

  void onSignal(int /*signal*/) { g_quit.store(true, std::memory_order_relaxed); }

  struct GreeterConfig {
    // The session's lock screen look ([lockscreen], written by the shell's appearance sync); defaults until synced.
    std::string theme;
    std::string layout;
    std::string clockStyle = "classic";
    std::string clockSize;
    std::string clockPlace;
    bool clockFormat24h = true;
    bool clockSeconds = false;
    bool clockStacked = false;
    bool clockDepth = true;
    ClockAxisValues clockAxes;
    std::string clockColor;
    std::string clockMaterial;
    int clockFrost = 0;
    bool clockMotion = true;
    bool logo = true;
    bool greeting = false;
    std::string greetingText;
    std::string greetingFont;
    std::string greetingAnimation;
    std::string greetingAfter;
    bool greetingOnStartup = true;
    bool keyboard = true;
    OskDesign keyboardDesign = OskDesign::Deck;
    OskLook keyboardLook = OskLook::Soft;
    OnScreenKeyboardOpen keyboardOpen = OnScreenKeyboardOpen::Touch;
    std::string language; // empty = the system language
    float uiScale = Tokens::interfaceDefaultScale;
    // The lock clock's gradient ink, packed 0xRRGGBBAA; 0 = not synced.
    std::uint32_t clockInkFrom = 0;
    std::uint32_t clockInkTo = 0;
    std::optional<std::string> wallpaper;
    std::vector<std::pair<std::string, std::string>> wallpapersByOutput;

    [[nodiscard]] std::optional<std::string> wallpaperFor(const std::string& connector) const {
      for (const auto& [name, path] : wallpapersByOutput) {
        if (name == connector) {
          return path;
        }
      }
      return wallpaper;
    }
  };

  GreeterConfig loadGreeterConfig() {
    GreeterConfig config;
    const std::filesystem::path path = stateDir() / "sync.toml";
    toml::table table;
    try {
      table = toml::parse_file(path.string());
    } catch (const toml::parse_error& e) {
      kLog.info("no greeter appearance at {}: {}", path.string(), e.description());
      return config;
    }
    if (const auto lock = greeter::config::parseLockscreen(table, path)) {
      config.theme = lock->theme;
      config.layout = lock->layout;
      config.clockStyle = lock->clockStyle.empty() ? config.clockStyle : lock->clockStyle;
      config.clockSize = lock->clockSize;
      config.clockPlace = lock->clockPlace;
      config.clockFormat24h = lock->clockFormat24h;
      config.clockSeconds = lock->clockSeconds;
      config.clockStacked = lock->clockStacked;
      config.clockDepth = lock->clockDepth;
      config.clockAxes = {.weight = lock->clockWeight, .width = lock->clockWidth, .round = lock->clockRound, .slant = lock->clockSlant};
      config.clockColor = lock->clockColor;
      config.clockMaterial = lock->clockMaterial;
      config.clockFrost = lock->clockFrost;
      config.clockMotion = lock->clockMotion;
      config.logo = lock->logo;
      config.greeting = lock->greeting;
      config.greetingText = lock->greetingText;
      config.greetingFont = lock->greetingFont;
      config.greetingAnimation = lock->greetingAnimation;
      config.greetingAfter = lock->greetingAfter;
      config.greetingOnStartup = lock->greetingOnStartup;
      config.keyboard = lock->keyboard;
      config.keyboardDesign = oskDesignFromName(lock->keyboardDesign);
      config.keyboardLook = oskLookFromName(lock->keyboardLook);
      for (const auto& option : kOnScreenKeyboardOpens) {
        if (option.key == lock->keyboardOpen) {
          config.keyboardOpen = option.value;
        }
      }
      config.language = lock->language;
      config.uiScale = static_cast<float>(lock->uiScale.value_or(config.uiScale));
      const auto ink = [](std::string_view hex) -> std::uint32_t {
        std::uint32_t rgb = 0;
        if (hex.size() != 7 || std::from_chars(hex.data() + 1, hex.data() + 7, rgb, 16).ec != std::errc{}) {
          return 0;
        }
        return (rgb << 8U) | 0xFFU;
      };
      config.clockInkFrom = ink(lock->clockInkFrom);
      config.clockInkTo = ink(lock->clockInkTo);
    }
    if (const auto p = table["appearance"]["wallpaper"]["path"].value<std::string>()) {
      config.wallpaper = *p;
    }
    if (const auto* outputs = table["appearance"]["wallpapers"].as_table()) {
      for (const auto& [connector, node] : *outputs) {
        if (const auto p = node.at_path("path").value<std::string>()) {
          config.wallpapersByOutput.emplace_back(std::string(connector.str()), *p);
        }
      }
    }
    return config;
  }

  // Exec= split per the Desktop Entry spec: double quotes group, a backslash escapes the next character, and field
  // codes (%f, %U...) drop out.
  std::vector<std::string> splitExec(const std::string& exec) {
    std::vector<std::string> words;
    std::string word;
    bool inWord = false;
    bool quoted = false;
    for (std::size_t i = 0; i < exec.size(); ++i) {
      const char c = exec[i];
      if (quoted) {
        if (c == '\\' && i + 1 < exec.size()) {
          word += exec[++i];
        } else if (c == '"') {
          quoted = false;
        } else {
          word += c;
        }
      } else if (c == '"') {
        quoted = true;
        inWord = true;
      } else if (c == ' ' || c == '\t') {
        if (inWord) {
          words.push_back(std::move(word));
          word.clear();
          inWord = false;
        }
      } else {
        word += c;
        inWord = true;
      }
    }
    if (inWord) {
      words.push_back(std::move(word));
    }
    std::erase_if(words, [](const std::string& w) { return w.size() == 2 && w[0] == '%'; });
    return words;
  }

  bool onPath(const std::string& program) {
    if (program.find('/') != std::string::npos) {
      return access(program.c_str(), X_OK) == 0;
    }
    const char* path = std::getenv("PATH");
    std::stringstream dirs(path != nullptr ? path : "/usr/local/bin:/usr/bin");
    for (std::string dir; std::getline(dirs, dir, ':');) {
      if (access((std::filesystem::path(dir) / program).c_str(), X_OK) == 0) {
        return true;
      }
    }
    return false;
  }

  struct SessionEntry {
    std::string id;
    std::string name;
    GreetdSessionCommand command;
  };

  // Installed wayland sessions, andromeda first, then by file name; a file name found twice keeps the first
  // XDG_DATA_DIRS entry.
  std::vector<SessionEntry> listSessions() {
    std::vector<std::filesystem::path> entries;
    for (const std::string& dir : xdg::dataDirs()) {
      std::error_code ec;
      for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::path(dir) / "wayland-sessions", ec)) {
        if (entry.path().extension() == ".desktop"
            && std::ranges::none_of(entries, [&](const auto& p) { return p.filename() == entry.path().filename(); })) {
          entries.push_back(entry.path());
        }
      }
    }
    std::ranges::sort(entries, {}, [](const auto& p) { return p.filename(); });
    std::ranges::stable_partition(entries, [](const auto& p) { return p.filename() == "andromeda.desktop"; });
    std::vector<SessionEntry> sessions;
    for (const auto& path : entries) {
      const auto parsed = freedesktop::parseKeyFile(path);
      if (!parsed) {
        continue;
      }
      const auto key = [&](std::string_view k) {
        return std::string(parsed->file.value("Desktop Entry", k).value_or(std::string_view{}));
      };
      const std::string exec = key("Exec");
      const std::string tryExec = key("TryExec");
      std::string desktopNames = key("DesktopNames");
      const std::string name = key("Name");
      const bool hidden = key("Hidden") == "true" || key("NoDisplay") == "true";
      const bool handoff = key("X-Greetd-Handoff") == "true";
      if (hidden || (!tryExec.empty() && !onPath(tryExec))) {
        continue;
      }
      auto words = splitExec(exec);
      if (words.empty()) {
        continue;
      }
      SessionEntry session;
      session.id = path.stem().string();
      session.name = name.empty() ? session.id : name;
      session.command.command = words.front();
      session.command.arguments.assign(words.begin() + 1, words.end());
      std::ranges::replace(desktopNames, ';', ':');
      while (desktopNames.ends_with(':')) {
        desktopNames.pop_back();
      }
      session.command.environment.push_back({"XDG_SESSION_TYPE", "wayland"});
      if (!desktopNames.empty()) {
        session.command.environment.push_back({"XDG_CURRENT_DESKTOP", desktopNames});
      }
      session.command.environment.push_back({"XDG_SESSION_DESKTOP", session.id});
      // greetd waits for the VT switch request only from a session that sends it.
      if (handoff) {
        session.command.environment.push_back({"GREETD_HANDOFF_SESSION", "1"});
      }
      sessions.push_back(std::move(session));
    }
    return sessions;
  }

  std::size_t codepointCount(const std::string& text) {
    return static_cast<std::size_t>(std::ranges::count_if(text, [](char c) { return (c & 0xC0) != 0x80; }));
  }

  void appendUtf8(std::string& out, std::uint32_t cp) {
    if (cp < 0x80) {
      out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
      out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
      out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
      out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
  }

  // Startup leaves freed pages in the allocator; give them back once the first frames are on screen.
  void trimAllocator() { (void)heap::releaseFree(); }

  // Backspace leaves typed bytes past size(): wipe the whole reserved buffer.
  void wipe(std::string& secret) { util::secureWipe(secret); }

  struct OutputView {
    wl_output* output = nullptr;
    std::string connector;
    std::unique_ptr<LayerSurface> surface;
    AnimationManager animations;
    std::unique_ptr<Node> root;
    Image* wallpaper = nullptr;
    std::string wallpaperPath;
    AuthColumn auth;
    // Set for the Ryoku theme; it then replaces the auth column (as on the lock screen).
    std::unique_ptr<RyokuAuthScene> ryoku;
    // Ryoku's dial sweeps smoothly while this runs, then steps once a second (lock_surface.cpp startRyokuLive).
    AnimationManager::Id ryokuLive = 0;
    AuthChrome chrome;
    // Drawn in the login surface itself; its keys go through onKey() like a real keyboard's.
    OskOverlay keyboard;
    // Picture layout: what stands in front in the picture, and where the time goes in it.
    StillFront front;
    LumaGrid luma;
    std::string placedFor;
    std::vector<ClockLook> clockLooks;
    ClockSpot spot;
    ClockGlassSync clockGlass{&front};
    bool built = false;
  };

  class GreeterHost {
  public:
    explicit GreeterHost(std::string user)
        : m_user(std::move(user)), m_config(loadGreeterConfig()), m_users(listUsers()), m_sessions(listSessions()) {
      // greetd starts the greeter without the locale environment, so Auto reads the system locale file.
      i18n::Service::instance().init(m_config.language.empty() ? systemLanguage() : m_config.language);
      Style::setRtl(i18n::Service::instance().rtl());
      m_password.reserve(kPasswordCapacity);
      const auto known = [this](const std::string& login) {
        return std::ranges::any_of(m_users, [&](const UserEntry& u) { return u.login == login; });
      };
      m_picked = !m_user.empty();
      if (m_user.empty()) {
        const std::string last = readState("last-user");
        m_user = known(last) ? last : m_users.empty() ? std::string{} : m_users.front().login;
      }
      const std::string lastSession = readState("last-session");
      for (std::size_t i = 0; i < m_sessions.size(); ++i) {
        if (m_sessions[i].id == lastSession) {
          m_sessionIndex = i;
        }
      }
      syncOthers();
      m_peek.setOnChange([this] { relayout(); });
    }
    ~GreeterHost() { wipe(m_password); }

    bool initialize() {
      if (!m_wayland.connect()) {
        kLog.error("failed to connect to the Wayland compositor");
        return false;
      }
      m_gl.initialize(reinterpret_cast<EGLNativeDisplayType>(m_wayland.display()));
      m_render.initialize(m_gl);
      m_gl.setGraphicsResetCallback([this](RenderGraphicsResetStatus /*status*/) { m_graphicsLost = true; });
      m_render.setTextBaseDirection(i18n::Service::instance().rtl());
      m_wayland.setOutputChangeCallback([this] { syncOutputs(); });
      m_wayland.setKeyboardEventCallback([this](const KeyboardEvent& event) { onKey(event); });
      m_wayland.setPointerEventCallback([this](const PointerEvent& event) { onPointer(event); });
      m_wayland.setTouchEventCallback([this](const TouchEvent& event) { return onTouch(event); });
      m_wayland.setAxisStopCallback([](Surface*, std::uint32_t axis) { InputDispatcher::axisStopped(axis); });
      m_wayland.setKeyboardLayoutChangeCallback([this] { relayout(); });
      syncOutputs();
      if (const char* sock = std::getenv("GREETD_SOCK"); sock != nullptr && m_greetd.connect(sock)) {
        createSession();
      } else {
        kLog.warn("greetd is not reachable; login is off");
        m_hint = i18n::tr("auth.greeter.unavailable");
        m_hintError = true;
      }
      return true;
    }

    int run() {
      wl_display* display = m_wayland.display();
      std::string shownTime = formatLocalTime(secondsClock() ? "%T" : "%H:%M");
      while (!g_quit.load(std::memory_order_relaxed)) {
        for (auto& fn : DeferredCall::takePending()) {
          if (fn) {
            fn();
          }
        }
        while (wl_display_prepare_read(display) != 0) {
          if (wl_display_dispatch_pending(display) < 0) {
            kLog.error("Wayland dispatch failed");
            return 1;
          }
        }
        if (wl_display_flush(display) < 0 && errno != EAGAIN) {
          wl_display_cancel_read(display);
          kLog.error("Wayland flush failed");
          return 1;
        }

        int timeoutMs = msToNextTick(secondsClock() ? 1000 : 60000);
        if (mayRest()) {
          const auto untilRest = std::chrono::ceil<std::chrono::milliseconds>(
              m_lastInput + kRestAfter - std::chrono::steady_clock::now()
          );
          timeoutMs = std::min(timeoutMs, static_cast<int>(std::max<std::int64_t>(0, untilRest.count())));
        }
        if (const int timer = TimerManager::instance().pollTimeoutMs(); timer >= 0) {
          timeoutMs = std::min(timeoutMs, timer);
        }
        if (m_systemBusPoll != nullptr) {
          const int busTimeout = m_systemBusPoll->pollTimeoutMs();
          if (busTimeout >= 0 && (timeoutMs < 0 || busTimeout < timeoutMs)) {
            timeoutMs = busTimeout;
          }
        }
        if (Surface::hasPendingFrameWork() || Surface::hasPendingRenders()) {
          timeoutMs = 0;
        }
        if (m_exiting) {
          const auto untilExit =
              std::chrono::ceil<std::chrono::milliseconds>(m_exitDeadline - std::chrono::steady_clock::now());
          const int exitMs = static_cast<int>(std::max<std::int64_t>(0, untilExit.count()));
          timeoutMs = timeoutMs < 0 ? exitMs : std::min(timeoutMs, exitMs);
        }
        if (m_sessionRetryAt.has_value()) {
          const auto untilRetry = std::chrono::ceil<std::chrono::milliseconds>(
              *m_sessionRetryAt - std::chrono::steady_clock::now()
          );
          const int retryMs = static_cast<int>(std::max<std::int64_t>(0, untilRetry.count()));
          timeoutMs = timeoutMs < 0 ? retryMs : std::min(timeoutMs, retryMs);
        }
        if (const auto repeat = keyboardRepeatAt()) {
          const auto untilRepeat = std::chrono::ceil<std::chrono::milliseconds>(*repeat - OskOverlay::Clock::now());
          const int repeatMs = static_cast<int>(std::max<std::int64_t>(0, untilRepeat.count()));
          timeoutMs = timeoutMs < 0 ? repeatMs : std::min(timeoutMs, repeatMs);
        }
        endRing();
        if (m_ring.has_value()) {
          timeoutMs = timeoutMs < 0 ? 1000 : std::min(timeoutMs, 1000);
        }
        const int greetdTimeout = m_greetd.requestPollTimeoutMs();
        if (greetdTimeout >= 0 && (timeoutMs < 0 || greetdTimeout < timeoutMs)) {
          timeoutMs = greetdTimeout;
        }
        std::vector<pollfd> pfds{
            pollfd{.fd = wl_display_get_fd(display), .events = POLLIN, .revents = 0},
            pollfd{.fd = m_greetd.fd(), .events = POLLIN, .revents = 0},
        };
        if (m_systemBusPoll != nullptr) {
          m_systemBusPoll->addPollFds(pfds);
        }
        const std::size_t processFds = pfds.size();
        if (m_ringPlaying) {
          m_processPoll.addPollFds(pfds);
        }
        const pollfd& pfd = pfds[0];
        const bool greetdOpen = m_greetd.fd() >= 0;
        if (poll(pfds.data(), pfds.size(), timeoutMs) > 0 && (pfd.revents & POLLIN) != 0) {
          if (wl_display_read_events(display) < 0) {
            kLog.error("Wayland read failed");
            return 1;
          }
        } else {
          wl_display_cancel_read(display);
        }
        if (wl_display_dispatch_pending(display) < 0) {
          kLog.error("Wayland dispatch failed");
          return 1;
        }
        TimerManager::instance().tick();
        if (mayRest() && std::chrono::steady_clock::now() - m_lastInput >= kRestAfter) {
          setAwake(false);
        }
        for (auto& view : m_views) {
          view->keyboard.tick();
        }
        if ((pfd.revents & (POLLHUP | POLLERR)) != 0) {
          kLog.info("compositor closed the connection");
          return 0;
        }
        if (greetdOpen && (pfds[1].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
          onGreetdReadable();
        }
        if (m_systemBusPoll != nullptr) {
          m_systemBusPoll->dispatch(pfds, 2);
        }
        if (m_ringPlaying) {
          m_processPoll.dispatch(pfds, processFds);
        }
        if (const auto late = m_greetd.timedOutRequest()) {
          kLog.error("greetd did not answer {} in time", greetdRequestTypeName(late->request));
          m_greetd.disconnect();
        }
        if (m_greetd.lost()) {
          return 1;
        }
        if (m_failedSessions > kMaxFailedSessions) {
          kLog.error("greetd refused {} sessions in a row; the greeter exits for a fresh greeter session", m_failedSessions);
          return 1;
        }
        if (m_sessionRetryAt.has_value() && std::chrono::steady_clock::now() >= *m_sessionRetryAt) {
          m_sessionRetryAt.reset();
          if (m_phase == Phase::Idle && m_greetd.isConnected()) {
            createSession();
          }
        }
        if (m_exiting && (m_exitsDone >= m_views.size() || std::chrono::steady_clock::now() >= m_exitDeadline)) {
          m_sessionStarted = true;
        }
        if (m_sessionStarted) {
          kLog.info("session started; greeter exits");
          return 0;
        }

        if (const std::string time = formatLocalTime(secondsClock() ? "%T" : "%H:%M"); time != shownTime) {
          shownTime = time;
          sleepWhenLeft();
          for (auto& view : m_views) {
            if (view->ryoku == nullptr) {
              view->surface->requestLayout();
            } else if (view->ryokuLive == 0) {
              if (view->ryoku->tick(false)) {
                view->surface->requestLayout();
              } else {
                view->surface->requestRedraw();
              }
            }
          }
        }
        Surface::drainPendingFrameWork();
        Surface::drainPendingRenders();
        if (m_graphicsLost && !recoverGraphics()) {
          return 1;
        }
        if (!m_trimmed && !m_views.empty() && std::ranges::all_of(m_views, [](const auto& v) { return v->built; })
            && !Surface::hasPendingFrameWork() && !Surface::hasPendingRenders()) {
          m_trimmed = true;
          trimAllocator();
          startStatus();
        }
      }
      return 0;
    }

  private:
    // A reset, or a sleep that cleared the video memory (NVIDIA), takes every texture and drawing stops until the
    // contexts are new. The screens are built again as for a plugged-in monitor; the typed password stays.
    bool recoverGraphics() {
      m_graphicsLost = false;
      try {
        m_render.prepareForGraphicsReset();
        m_menuView = nullptr;
        m_pointerView = nullptr;
        m_peekView = nullptr;
        m_menu = AuthChrome::Menu::None;
        m_views.clear();
        m_peek.end();
        m_gl.recreateRootContext();
        m_render.restoreAfterGraphicsReset(m_gl);
        m_render.finishGraphicsResetRecovery();
        syncOutputs();
        kLog.info("graphics context recovery completed");
        return true;
      } catch (const std::exception& e) {
        kLog.error("graphics context recovery failed; the greeter exits for a fresh greeter session: {}", e.what());
        return false;
      }
    }

    // Drawing is what finds the graphics lost: without it the screen shows whatever the sleep left of the last frame.
    void watchSleep() {
      logind()
          .uponSignal("PrepareForSleep")
          .onInterface("org.freedesktop.login1.Manager")
          .call([this](bool sleeping) {
            if (!sleeping) {
              for (auto& view : m_views) {
                view->surface->requestRedraw();
              }
            }
          });
    }

    // Battery, network and the power-saver profile come from the lock screen's owners after the first frame, never
    // before it; their change signals update the status.
    void startStatus() {
      try {
        m_systemBus = std::make_unique<SystemBus>();
        m_systemBusPoll = std::make_unique<SystemBusPollSource>(*m_systemBus);
        watchSleep();
        m_upower = std::make_unique<UPowerService>(*m_systemBus);
        m_upower->setChangeCallback([this](const UPowerChange& /*change*/) { refreshStatus(); });
        m_powerProfiles = std::make_unique<PowerProfilesService>(*m_systemBus);
        m_powerProfiles->setChangeCallback([this](const auto& /*state*/, auto /*origin*/) { refreshStatus(); });
        m_network = std::make_unique<NetworkLockClient>(*m_systemBus);
        m_network->setChangeCallback([this] { refreshStatus(); });
        // The greeter is always shown, so the Wi-Fi strength is always wanted.
        m_network->setSignalGate([] { return true; });
        m_people = std::make_unique<PeopleService>(*m_systemBus);
        m_people->setChangeCallback([this] { onPeopleChanged(); });
        m_people->setWantedCallback([this](const std::string& login) { onShownFor(login); });
        m_people->setRangCallback([this](std::uint32_t uid, const std::string& name, bool alarm) {
          onRang(uid, name, alarm);
        });
      } catch (const std::exception& e) {
        kLog.warn("system bus: {}", e.what());
      }
    }

    void refreshStatus() {
      AuthColumn::Status status = authStatusFrom(m_upower.get(), m_network.get(), kLowBatteryPercent);
      const bool powerSaver = m_powerProfiles != nullptr && m_powerProfiles->powerSaverActive();
      if (status != m_status || powerSaver != m_powerSaver) {
        m_status = std::move(status);
        m_powerSaver = powerSaver;
        relayout();
      }
    }

    // Whoever left has no sound cards while this screen is in front, so it rings for them, with each ring of theirs,
    // until they are back or somebody presses a key.
    void onRang(std::uint32_t uid, const std::string& name, bool alarm) {
      const auto now = std::chrono::steady_clock::now();
      m_lastInput = now;
      if (!m_ring.has_value() || m_ring->uid != uid) {
        m_ring = Ring{.uid = uid};
        setHint(i18n::tr(alarm ? "auth.greeter.alarm-rings" : "auth.greeter.timer-rings", "name", name), false);
      }
      m_ring->last = now;
      if (m_ring->silenced || m_ringPlaying) {
        return;
      }
      static const std::string sound = alarmSound();
      if (sound.empty()) {
        kLog.warn("no alarm sound in the sound theme");
        return;
      }
      // This screen's runtime directory is its own; PipeWire's is the one of the greeter user's login.
      m_ringPlaying = process::runAsync(
          {"env", std::format("PIPEWIRE_RUNTIME_DIR=/run/user/{}", getuid()), "pw-play", sound},
          process::RunCallbacks{.onExit = [this](const process::RunResult& result) {
            DeferredCall::callLater([this, code = result.exitCode, error = result.err] {
              m_ringPlaying = false;
              if (code != 0) {
                kLog.warn("the alarm makes no sound: pw-play ended with {}: {}", code, error);
              }
            });
          }}, {.timeout = std::chrono::seconds(20)}
      );
    }

    static std::string alarmSound() {
      for (const std::string& dir : xdg::dataDirs()) {
        const auto file = std::filesystem::path(dir) / "sounds/freedesktop/stereo/alarm-clock-elapsed.oga";
        if (std::error_code ec; std::filesystem::exists(file, ec)) {
          return file.string();
        }
      }
      return {};
    }

    // It asks again every two seconds: silence means it was answered.
    void endRing() {
      if (m_ring.has_value() && std::chrono::steady_clock::now() - m_ring->last >= kRingEnds) {
        m_ring.reset();
        if (!m_hintError) {
          setHint({}, false);
        }
      }
    }

    // Everyone who left is behind this screen, and their own sessions no longer put the computer to sleep.
    void sleepWhenLeft() {
      constexpr auto kLeftFor = std::chrono::minutes(15);
      if (m_upower == nullptr || !m_upower->state().onBattery
          || std::chrono::steady_clock::now() - m_lastInput < kLeftFor) {
        return;
      }
      kLog.info("nobody was here for 15 minutes and the computer runs on its battery: it sleeps");
      m_lastInput = std::chrono::steady_clock::now();
      logindCall("Suspend");
    }

    // Only with a system bus.
    sdbus::IProxy& logind() {
      if (m_logind == nullptr) {
        m_logind = sdbus::createProxy(
            m_systemBus->connection(), sdbus::ServiceName{"org.freedesktop.login1"},
            sdbus::ObjectPath{"/org/freedesktop/login1"}
        );
      }
      return *m_logind;
    }

    // logind with interactive = false: its polkit rules decide; the greeter never runs a command for this.
    void logindCall(const char* method) {
      if (m_systemBus == nullptr) {
        kLog.error("no system bus; cannot {}", method);
        return;
      }
      logind().callMethodAsync(method)
          .onInterface("org.freedesktop.login1.Manager")
          .withArguments(false)
          .uponReplyInvoke(logReply(kLog, std::format("logind {}", method)));
    }

    static int msToNextTick(std::int64_t periodMs) {
      const auto now = std::chrono::system_clock::now().time_since_epoch();
      const auto into = std::chrono::duration_cast<std::chrono::milliseconds>(now).count() % periodMs;
      return static_cast<int>(periodMs - into) + 5;
    }

    [[nodiscard]] bool ryokuTheme() const { return m_config.theme == "ryoku"; }

    [[nodiscard]] bool clockMotion() const { return m_config.clockMotion && !m_powerSaver; }

    // Seconds, a live clock style or the Ryoku dial need a wake each second; the rest each minute.
    [[nodiscard]] bool secondsClock() const {
      return ryokuTheme() || clockTicksSeconds(clockStyleById(m_config.clockStyle), m_config.clockSeconds, clockMotion(), m_config.clockAxes);
    }

    void startRyokuLive(OutputView& view) {
      if (view.ryoku == nullptr) {
        return;
      }
      if (view.ryokuLive != 0) {
        view.animations.cancel(view.ryokuLive);
      }
      OutputView* raw = &view;
      view.ryokuLive = view.animations.animateTimer(
          0.0F, 1.0F, 20000.0F, Easing::Linear,
          [raw](float /*progress*/) {
            if (raw->ryoku->tick(true)) {
              raw->surface->requestLayout();
            }
          },
          [raw] { raw->ryokuLive = 0; }, raw
      );
    }

    static bool eligible(const WaylandOutput& output) {
      return output.done && output.output != nullptr && output.hasUsableGeometry();
    }

    void syncOutputs() {
      std::erase_if(m_views, [this](const std::unique_ptr<OutputView>& view) {
        const bool gone = std::ranges::none_of(m_wayland.outputs(), [&](const WaylandOutput& o) {
          return eligible(o) && o.output == view->output;
        });
        if (gone && (view.get() == m_menuView || view.get() == m_pointerView || view.get() == m_peekView)) {
          m_menuView = nullptr;
          m_pointerView = nullptr;
          m_peek.end();
          m_peekView = nullptr;
          m_menu = AuthChrome::Menu::None;
        }
        return gone;
      });
      for (const auto& output : m_wayland.outputs()) {
        if (!eligible(output) || std::ranges::any_of(m_views, [&](const auto& v) { return v->output == output.output; })) {
          continue;
        }
        auto view = std::make_unique<OutputView>();
        view->output = output.output;
        view->connector = output.connectorName;
        view->surface = std::make_unique<LayerSurface>(
            m_wayland,
            LayerSurfaceConfig{
                .nameSpace = "andromeda-greeter",
                .layer = LayerShellLayer::Overlay,
                .anchor = LayerShellAnchor::Top | LayerShellAnchor::Bottom | LayerShellAnchor::Left
                    | LayerShellAnchor::Right,
                .width = 0,
                .height = 0,
                .exclusiveZone = -1,
                .keyboard = LayerShellKeyboard::Exclusive,
                .defaultWidth = 1920,
                .defaultHeight = 1080,
            }
        );
        OutputView* raw = view.get();
        raw->surface->setConfigureCallback([raw](std::uint32_t, std::uint32_t) { raw->surface->requestLayout(); });
        raw->surface->setPrepareFrameCallback([this, raw](bool needsUpdate, bool needsLayout) {
          prepareFrame(*raw, needsUpdate, needsLayout);
        });
        raw->surface->setAnimationManager(&raw->animations);
        raw->surface->setRenderContext(&m_render);
        if (!raw->surface->initialize(output.output)) {
          kLog.warn("no layer surface on {}", output.connectorName);
          continue;
        }
        m_views.push_back(std::move(view));
      }
    }

    void prepareFrame(OutputView& view, bool needsUpdate, bool needsLayout) {
      const auto width = view.surface->width();
      const auto height = view.surface->height();
      if (width == 0 || height == 0) {
        return;
      }
      m_render.makeCurrent(view.surface->renderTarget());
      Renderer& renderer = view.surface->renderTarget().renderer();
      const auto w = static_cast<float>(width);
      const auto h = static_cast<float>(height);
      UiPhaseScope layoutPhase(UiPhase::Layout);
      if (!view.built) {
        view.root = ui::node({});
        auto wallpaper = ui::image({});
        wallpaper->setFit(ImageFit::Cover);
        if (const auto path = m_config.wallpaperFor(view.connector)) {
          if (wallpaper->load(renderer, *path) == ImageLoad::Failed) {
            kLog.warn("cannot load wallpaper {}", *path);
          } else if (pictureLayout()) {
            view.wallpaperPath = *path;
            if (view.front.load(*path)) {
              const DepthMask& small = *view.front.mask();
              view.luma = rgbaLumaGrid(small.pixels, small.width, small.height);
            }
          }
        }
        view.wallpaper = static_cast<Image*>(view.root->addChild(std::move(wallpaper)));
        if (ryokuTheme()) {
          (void)text::registerFontFile(paths::assetPath("fonts/Outfit-Black.ttf"));
          view.ryoku = std::make_unique<RyokuAuthScene>();
          view.ryoku->build(*view.root, view.animations);
          startRyokuLive(view);
        } else {
          view.auth.build(*view.root, view.animations);
          view.auth.setOnUnlockShown([this, raw = &view] {
            raw->clockGlass.fade(*raw->surface, raw->auth);
            // An accepted login takes the row away with the column (playAccepted).
            if (!m_exiting) {
              raw->chrome.setShown(pictureLayout() ? raw->auth.unlockShown() : 1.0F);
            }
          });
          view.auth.eye().setOnMove([surface = view.surface.get()] { surface->requestRedraw(); });
        }
        view.chrome.build(*view.root);
        if (view.ryoku == nullptr) {
          view.auth.setUnlocking(m_awake, true);
        }
        view.keyboard.attach(
            *view.root, view.animations,
            {
                .key = [this](const KeyboardEvent& event) { onKey(event); },
                .changed = [surface = view.surface.get()] { surface->requestLayout(); },
                .seatKeymap = [this] { return m_wayland.keymapText(); },
                .layouts = [] { return oskLayoutsFor(i18n::Service::instance().language()); },
            }
        );
        view.keyboard.configure(m_config.keyboardDesign, m_config.keyboardLook, OskPlace::Login);
        view.surface->setSceneRoot(view.root.get());
        view.built = true;
        needsLayout = true;
      }
      if (!needsLayout && !needsUpdate) {
        return;
      }
      view.root->setSize(w, h);
      view.wallpaper->setPosition(0.0F, 0.0F);
      view.wallpaper->setSize(w, h);
      if (view.ryoku != nullptr) {
        const bool busy = m_phase == Phase::Posting || m_phase == Phase::Starting;
        view.ryoku->setUser(displayName(m_user));
        view.ryoku->setHint(
            busy ? i18n::tr("auth.greeter.checking-key") : m_hint.empty() ? i18n::tr("auth.greeter.type-key") : m_hint, m_hintError && !busy,
            !m_hintError && m_password.empty() && !busy
        );
        view.ryoku->setPasswordLength(codepointCount(m_password));
        view.ryoku->layout(renderer, w, h);
        view.chrome.setState(chromeState(view));
        const float scale = m_config.uiScale;
        view.chrome.layout(renderer, w, h, scale, view.keyboard.top(w, h, scale), view.keyboard.width(w, h, scale));
        view.keyboard.layout(renderer, w, h, scale);
        return;
      }
      AuthColumn::State state;
      state.user = displayName(m_user);
      state.login = m_user;
      state.avatarPath = accountPicturePath(m_user);
      state.placeholder = i18n::tr("auth.greeter.password");
      state.passwordLength = codepointCount(m_password);
      state.trailing = m_phase == Phase::Posting || m_phase == Phase::Starting ? AuthColumn::Trailing::Checking
          : m_password.empty()                                                 ? AuthColumn::Trailing::None
                                                                               : AuthColumn::Trailing::Go;
      state.peek = true;
      state.inputOff = !m_greetd.isConnected();
      const bool picture = pictureLayout();
      // The Picture layout says only what there is to say: the session is in its row.
      state.hint = m_hint.empty() && !picture ? i18n::tr("auth.greeter.session") : m_hint;
      state.hintError = m_hintError;
      state.glanceHint = i18n::tr("auth.greeter.press-key");
      const AuthClockOptions clock{
          .style = m_config.clockStyle,
          .h24 = m_config.clockFormat24h,
          .seconds = m_config.clockSeconds,
          .stacked = m_config.clockStacked,
          .axes = m_config.clockAxes,
          .color = m_config.clockColor,
          .material = m_config.clockMaterial,
          .frost = m_config.clockFrost,
          .motion = clockMotion()
      };
      fillAuthClock(state, clock, m_config.clockInkFrom, m_config.clockInkTo);
      // The logo and the greeting play once per display when the login screen first shows it.
      fillAuthGreeting(
          state,
          {.enabled = m_config.greeting,
           .text = m_config.greetingText,
           .font = m_config.greetingFont,
           .animation = m_config.greetingAnimation,
           .after = m_config.greetingAfter,
           .motion = !m_powerSaver,
           .play = m_config.greetingOnStartup ? 1U : 0U}
      );
      fillAuthLogo(state, {.enabled = m_config.logo, .motion = !m_powerSaver, .peeks = true, .play = 1});
      // The Picture layout has no logo for the A to look out of: the eye looks over the screen's edges, as on the lock.
      state.eye = picture && m_config.logo;
      state.eyeIdle = !m_powerSaver;
      state.eyeArrivals = 1;
      if (picture) {
        state.logo = false;
      } else {
        state.status = m_status;
      }
      if (!picture && m_wayland.keyboardLayoutNames().size() > 1) {
        state.status.layoutLabel = m_wayland.currentKeyboardLayoutName();
      }
      AuthPlacementInput input{
          .layout = authLayoutFromName(m_config.layout),
          .sw = w,
          .sh = h,
          .scale = m_config.uiScale,
          .pointerMoved = m_pointerMoved,
          .greeting = !state.greetingText.empty(),
          .logo = state.logo,
          .keyboardTop = view.keyboard.top(w, h, m_config.uiScale),
      };
      input.clockSize = clockSizeFor(m_config.clockSize);
      input.clockFill = clockFillsSpace(m_config.clockSize);
      input.clockLines = std::max<int>(1, static_cast<int>(state.clockLines.size()));
      const ClockBackdrop backdrop{
          .wallpaper = picture ? view.wallpaperPath : std::string{},
          .view = {.screenWidth = w, .screenHeight = h, .fillMode = WallpaperFillMode::Crop},
      };
      LumaGrid luma;
      if (picture) {
        if (const DepthMask* small = view.front.mask(); small != nullptr) {
          luma = lumaGridOnScreen(
              view.luma, small->width, small->height, {.width = static_cast<int>(w), .height = static_cast<int>(h)}
          );
        }
        placeTime(
            view, renderer, state, clock,
            {.backdrop = backdrop,
             .luma = luma,
             .sw = w,
             .sh = h,
             .scale = m_config.uiScale,
             .size = input.clockSize * m_config.uiScale,
             .at = clockPlaceFor(m_config.clockPlace),
             .depth = m_config.clockDepth}
        );
        input.spot = view.spot;
      }
      view.auth.setState(std::move(state));
      AuthPlacement place = placeAuth(input);
      if (place.columnRests) {
        place.footShade = pictureFootShade(place, luma, w, h, m_config.uiScale);
      }
      const bool plain = m_peek.shown() && m_peekView == &view;
      view.auth.layout(
          renderer, place, w, m_config.uiScale, plain ? std::string_view(m_password) : std::string_view{}
      );
      const ClockBackdrop behind = m_config.clockDepth ? backdrop : ClockBackdrop{};
      view.clockGlass.sync(m_wayland, *view.surface, renderer, view.auth, behind);
      // Tinted and solid digits are cut here, as on the lock screen.
      const GlassCoverage ink = view.auth.clockInkMask(renderer);
      auto front = view.front.front(
          behind, ink, {.place = view.auth.clockPlace(), .draw = [&] { return view.auth.clockGlassFaces(renderer); }}
      );
      view.auth.setClockInkFront(renderer, ink, std::move(front).value_or(std::vector<std::uint8_t>{}));
      view.chrome.setVisible(place.chrome);
      view.chrome.setState(chromeState(view));
      view.chrome.layout(renderer, w, h, m_config.uiScale, input.keyboardTop, view.keyboard.width(w, h, m_config.uiScale));
      view.keyboard.layout(renderer, w, h, m_config.uiScale);
    }

    [[nodiscard]] bool pictureLayout() const {
      return !ryokuTheme() && authLayoutFromName(m_config.layout) == AuthLayout::Picture;
    }

    // Where the time goes in the picture, once for a picture, a screen and a date; the clock takes the look that goes
    // with the place.
    static void placeTime(
        OutputView& view, Renderer& renderer, ClockState& state, const AuthClockOptions& options, const ClockWant& want
    ) {
      if (std::string key = std::format("{}x{} {} {}", want.sw, want.sh, want.size, state.date);
          key != view.placedFor && want.sw > 0.0F && want.sh > 0.0F) {
        view.placedFor = std::move(key);
        ClockSearch search = clockSearch(renderer, state, options, want);
        view.spot = placeClock(view.front.mask(), want, search);
        view.clockLooks = std::move(search.looks);
      }
      if (view.spot.cut > 0 && view.spot.cut < view.clockLooks.size()) {
        state.clockWeight = view.clockLooks[view.spot.cut].weight;
        state.clockVariations = view.clockLooks[view.spot.cut].variations;
      }
    }

    // Picture layout: any input brings the password field and the row; they go after 10 s without any, or on Escape,
    // unless something is typed or there is something to say.
    void setAwake(bool awake) {
      if (!pictureLayout() || m_exiting || m_awake == awake) {
        return;
      }
      m_awake = awake;
      if (!awake) {
        closeMenu();
      }
      for (auto& view : m_views) {
        if (!awake) {
          view->chrome.dropFocus();
          view->keyboard.setOpen(false);
        }
        if (view->built) {
          view->auth.setUnlocking(awake);
        }
      }
      relayout();
    }

    [[nodiscard]] bool mayRest() const {
      return m_awake
          && m_password.empty()
          && m_hint.empty()
          && m_phase != Phase::Posting
          && m_phase != Phase::Starting;
    }

    void closeMenu() {
      m_menu = AuthChrome::Menu::None;
      m_menuView = nullptr;
      m_hover = -1;
    }

    // greetd is strictly one request, one reply: Creating -> (Waiting) -> Posting -> Starting, or Cancelling -> Creating
    // after a wrong password. Superseded: the user changed while create_session is unanswered; its reply is dropped and
    // the session it opened is cancelled. Dropping: cancelling a session that cannot start (no session installed); the
    // next one waits for the retry timer and counts as a refusal.
    enum class Phase : std::uint8_t { Idle, Creating, Waiting, Posting, Starting, Cancelling, Superseded, Dropping };

    void createSession() {
      if (m_user.empty()) {
        setHint(i18n::tr("auth.greeter.no-user"), true);
        m_phase = Phase::Idle;
        return;
      }
      m_phase = m_greetd.requestCreateSession(m_user) ? Phase::Creating : Phase::Idle;
    }

    void setHint(std::string hint, bool error) {
      m_hint = std::move(hint);
      m_hintError = error;
      m_hintUntilPrompt = false;
      if (!m_hint.empty()) {
        m_lastInput = std::chrono::steady_clock::now();
        setAwake(true);
      }
      relayout();
    }

    static const char* phaseName(Phase phase) {
      switch (phase) {
      case Phase::Idle:
        return "idle";
      case Phase::Creating:
        return "creating a session";
      case Phase::Waiting:
        return "waiting for the password";
      case Phase::Posting:
        return "checking the password";
      case Phase::Starting:
        return "starting the session";
      case Phase::Cancelling:
        return "cancelling a session";
      case Phase::Superseded:
        return "replacing a session";
      case Phase::Dropping:
        return "dropping a session";
      }
      return "unknown";
    }

    void relayout() {
      for (auto& view : m_views) {
        view->surface->requestLayout();
      }
    }

    void submit() {
      if (m_password.empty() || !m_greetd.isConnected()) {
        return;
      }
      if (m_phase == Phase::Waiting) {
        postPassword();
      } else {
        m_submitQueued = true;
      }
    }

    void clearPassword() {
      wipe(m_password);
      m_peek.end();
    }

    void postPassword() {
      m_submitQueued = false;
      if (m_password.empty()) {
        return;
      }
      const bool sent = m_greetd.requestPostAuthData(m_password);
      clearPassword();
      m_phase = sent ? Phase::Posting : Phase::Idle;
      m_hint.clear();
      relayout();
    }

    void onKey(const KeyboardEvent& event) {
      m_lastInput = std::chrono::steady_clock::now();
      if (event.pressed && m_ring.has_value()) {
        m_ring->silenced = true;
      }
      if (!event.pressed) {
        m_peek.keyReleased(event.key);
        return;
      }
      if (event.preedit || m_phase == Phase::Posting || m_phase == Phase::Starting) {
        return;
      }
      for (auto& view : m_views) {
        view->auth.finishIntro();
      }
      setAwake(true);
      if (onChromeKey(event)) {
        relayout();
        return;
      }
      if (event.sym == XKB_KEY_Return || event.sym == XKB_KEY_KP_Enter) {
        submit();
      } else if (event.sym == XKB_KEY_BackSpace) {
        while (!m_password.empty() && (m_password.back() & 0xC0) == 0x80) {
          m_password.pop_back();
        }
        if (!m_password.empty()) {
          m_password.pop_back();
        }
      } else if (event.sym == XKB_KEY_Escape && m_menu != AuthChrome::Menu::None) {
        closeMenu();
      } else if (event.sym == XKB_KEY_Escape) {
        clearPassword();
        m_submitQueued = false;
        if (mayRest()) {
          setAwake(false);
        }
      } else if (event.utf32 >= 0x20 && event.utf32 != 0x7F && m_password.size() + 4 <= kPasswordCapacity) {
        appendUtf8(m_password, event.utf32);
      } else {
        return;
      }
      m_peek.typed();
      for (auto& view : m_views) {
        startRyokuLive(*view);
      }
      relayout();
    }

    // Tab and the keys of the focused control or the open menu, on the screen the pointer was on last. True: the key was
    // theirs, and Enter on a button never sends the password.
    bool onChromeKey(const KeyboardEvent& event) {
      OutputView* view = m_pointerView != nullptr ? m_pointerView : m_views.empty() ? nullptr : m_views.front().get();
      constexpr std::uint32_t kChord = KeyMod::Ctrl | KeyMod::Alt | KeyMod::Super;
      if (view == nullptr || view->ryoku != nullptr || (event.modifiers & kChord) != 0) {
        return false;
      }
      const AuthChrome::KeyAnswer answer = view->chrome.key(event.sym, event.modifiers);
      switch (answer.result) {
      case AuthChrome::KeyResult::Ignored:
        return false;
      case AuthChrome::KeyResult::Used:
        if (answer.hit.target == AuthChrome::Target::Item) {
          m_hover = answer.hit.index;
        }
        break;
      case AuthChrome::KeyResult::Press:
        // Holding Enter down does not walk through a menu.
        if (!event.repeat && answer.hit.target == AuthChrome::Target::Peek) {
          m_peekView = view;
          m_peek.hold(event.key);
        } else if (!event.repeat) {
          pressChrome(*view, answer.hit);
          // The first item is the one that Enter takes next.
          m_hover = m_menu == AuthChrome::Menu::None ? -1
              : m_menu == AuthChrome::Menu::People   ? view->chrome.firstPerson()
                                                     : 0;
        }
        break;
      case AuthChrome::KeyResult::Close:
        closeMenu();
        break;
      }
      return true;
    }

    [[nodiscard]] std::string displayName(const std::string& login) const {
      for (const auto& user : m_users) {
        if (user.login == login) {
          return user.display;
        }
      }
      return login;
    }

    // Everyone in the corner: whoever is not in the middle. Without switch user nobody is logged in here.
    void syncOthers() {
      m_others = authPeople(m_people.get());
      if (m_others.empty()) {
        for (const UserEntry& user : m_users) {
          m_others.push_back({user.login, user.display, accountPicturePath(user.login), false});
        }
      }
      std::erase_if(m_others, [this](const AuthPerson& person) { return person.login == m_user; });
      if (m_others.size() < 2 && m_menu == AuthChrome::Menu::People) {
        m_menu = AuthChrome::Menu::None;
        m_menuView = nullptr;
      }
    }

    // The middle is for somebody who logs in here. The last one to log in may still be, so whoever left last takes their
    // place, until somebody is picked or a password is begun.
    void onPeopleChanged() {
      const std::vector<AuthPerson> people = authPeople(m_people.get());
      const auto in = std::ranges::find(people, m_user, &AuthPerson::login);
      const auto out = std::ranges::find(people, false, &AuthPerson::loggedIn);
      if (!m_picked && m_password.empty() && in != people.end() && in->loggedIn && out != people.end()) {
        switchUser(out->login);
      }
      syncOthers();
      relayout();
    }

    // This login screen came to the front, for `login` or for nobody in particular.
    void onShownFor(const std::string& login) {
      m_lastInput = std::chrono::steady_clock::now();
      if (m_phase != Phase::Posting && m_phase != Phase::Starting) {
        m_picked = !login.empty();
        if (!login.empty() && login != m_user) {
          switchUser(login);
        }
      }
      onPeopleChanged();
    }

    // Somebody who is logged in goes to their own lock screen; the others log in here.
    void pickPerson(int index) {
      m_menu = AuthChrome::Menu::None;
      m_menuView = nullptr;
      m_hover = -1;
      if (index < 0 || static_cast<std::size_t>(index) >= m_others.size()) {
        return;
      }
      const AuthPerson person = m_others[static_cast<std::size_t>(index)];
      const auto logIn = [this, login = person.login] {
        m_picked = true;
        switchUser(login);
        relayout();
      };
      if (!person.loggedIn || m_people == nullptr) {
        logIn();
        return;
      }
      m_people->switchTo(
          person.login,
          [this, name = person.name](const std::string&) {
            setHint(i18n::tr("lockscreen.people.failed", "name", name), true);
          },
          logIn
      );
    }

    // Menu entries; the host acts on the index in pickItem().
    [[nodiscard]] AuthChrome::State chromeState(const OutputView& view) const {
      AuthChrome::State state;
      state.people = m_others;
      state.loggedIn = i18n::tr("lockscreen.people.logged-in");
      state.more = i18n::tr("lockscreen.people.more", "count", m_others.empty() ? 0 : m_others.size() - 1);
      state.otherPeople = i18n::tr("lockscreen.row.other-people");
      state.sessionName = i18n::tr("lockscreen.row.session");
      state.keyboardName = i18n::tr("lockscreen.row.keyboard");
      state.powerName = i18n::tr("lockscreen.row.power");
      state.peek = view.ryoku == nullptr ? view.auth.peekRect() : AuthRect{};
      state.peekName = i18n::tr("lockscreen.row.show-password");
      if (m_sessions.size() > 1 && m_sessionIndex < m_sessions.size()) {
        state.sessionLabel = m_sessions[m_sessionIndex].name;
      }
      state.keyboard = m_config.keyboard;
      state.keyboardOpen = view.keyboard.open();
      if (pictureLayout()) {
        state.row = true;
        state.batteryLow = !m_status.batteryLow.empty();
        state.batteryGlyph = m_status.batteryGlyph;
        state.batteryText = m_status.batteryText;
        state.networkGlyph = m_status.networkGlyph;
        state.layoutSwitches = false;
        if (m_wayland.keyboardLayoutNames().size() > 1) {
          state.layoutLabel = m_wayland.currentKeyboardLayoutName();
        }
      }
      if (&view != m_menuView) {
        return state;
      }
      state.menu = m_menu;
      state.hover = m_hover;
      if (m_menu == AuthChrome::Menu::Power) {
        state.items = {
            {"moon", i18n::tr("auth.greeter.sleep")},
            {"refresh", i18n::tr("auth.greeter.restart")},
            {"power", i18n::tr("auth.greeter.shut-down")},
        };
      } else if (m_menu == AuthChrome::Menu::Session) {
        for (const auto& session : m_sessions) {
          state.items.push_back({{}, session.name});
        }
        state.current = static_cast<int>(m_sessionIndex);
      }
      return state;
    }

    OutputView* viewFor(wl_surface* surface) {
      for (auto& view : m_views) {
        if (view->surface->wlSurface() == surface) {
          return view.get();
        }
      }
      return nullptr;
    }

    // The next moment a key held on the on-screen keyboard types again.
    [[nodiscard]] std::optional<OskOverlay::Clock::time_point> keyboardRepeatAt() const {
      std::optional<OskOverlay::Clock::time_point> next;
      for (const auto& view : m_views) {
        if (const auto at = view->keyboard.repeatAt(); at.has_value() && (!next.has_value() || *at < *next)) {
          next = at;
        }
      }
      return next;
    }

    bool keyboardPress(OutputView& view, OskModel::Contact contact, float x, float y) {
      setAwake(true);
      if (view.chrome.hitTest(x, y).target != AuthChrome::Target::None || !view.keyboard.press(contact, x, y)) {
        return false;
      }
      if (m_menu != AuthChrome::Menu::None) {
        m_menu = AuthChrome::Menu::None;
        m_menuView = nullptr;
        relayout();
      }
      return true;
    }

    // True on Down: the on-screen keyboard keeps this finger; each finger types on its own.
    bool onTouch(const TouchEvent& event) {
      OutputView* view = viewFor(static_cast<wl_surface*>(event.nativeSurface));
      if (view == nullptr) {
        return false;
      }
      const auto x = static_cast<float>(event.sx);
      const auto y = static_cast<float>(event.sy);
      switch (event.phase) {
      case TouchEvent::Phase::Down:
        m_lastInput = std::chrono::steady_clock::now();
        return keyboardPress(*view, event.id, x, y);
      case TouchEvent::Phase::Motion:
        view->keyboard.move(event.id, x, y);
        break;
      case TouchEvent::Phase::Up:
      case TouchEvent::Phase::Cancel:
        view->keyboard.release(event.id);
        break;
      }
      return true;
    }

    void onPointer(const PointerEvent& event) {
      m_lastInput = std::chrono::steady_clock::now();
      if (event.type == PointerEvent::Type::Enter) {
        // A client sets its cursor on every enter; without it the compositor draws none over the greeter (G0).
        m_wayland.setCursorShape(event.serial, std::to_underlying(CursorShape::Default));
      }
      if (event.type == PointerEvent::Type::Enter || event.type == PointerEvent::Type::Motion) {
        if (event.surface != nullptr) {
          m_pointerView = viewFor(WaylandSurface::wlOf(event.surface));
        }
        m_pointerX = static_cast<float>(event.sx);
        m_pointerY = static_cast<float>(event.sy);
        if (m_pointerView != nullptr) {
          m_pointerView->keyboard.move(OskModel::kMouse, m_pointerX, m_pointerY);
        }
        if (event.type == PointerEvent::Type::Motion) {
          setAwake(true);
          if (!m_pointerMoved) {
            m_pointerMoved = true;
            relayout();
          }
        }
        if (m_pointerView != nullptr && m_pointerView->ryoku == nullptr) {
          m_pointerView->auth.eye().lookAt(m_pointerX, m_pointerY);
          if (m_pointerView->chrome.pointAt(m_pointerX, m_pointerY)) {
            relayout();
          }
        }
        if (m_pointerView != nullptr && m_pointerView == m_menuView) {
          const auto hit = m_pointerView->chrome.hitTest(m_pointerX, m_pointerY);
          const bool row = hit.target == AuthChrome::Target::Item || hit.target == AuthChrome::Target::Person;
          const int hover = row ? hit.index : -1;
          if (hover != m_hover) {
            m_hover = hover;
            relayout();
          }
        }
        return;
      }
      if (event.type == PointerEvent::Type::Axis && m_pointerView != nullptr
          && event.axis == WL_POINTER_AXIS_VERTICAL_SCROLL
          && m_pointerView->chrome.scroll(m_pointerX, m_pointerY, static_cast<float>(event.axisValue))) {
        m_pointerView->surface->requestLayout();
        return;
      }
      if (event.type == PointerEvent::Type::Leave || (event.type == PointerEvent::Type::Button && !event.pressed)) {
        m_peek.released();
        for (auto& view : m_views) {
          view->keyboard.release(OskModel::kMouse);
        }
      }
      if (event.type != PointerEvent::Type::Button
          || !event.pressed
          || event.button != BTN_LEFT
          || m_pointerView == nullptr
          || keyboardPress(*m_pointerView, OskModel::kMouse, m_pointerX, m_pointerY)) {
        return;
      }
      // A finger on the password field needs something to type with; a mouse has a keyboard next to it unless the user
      // asked for a click to open it too.
      if (opensOnPress(m_config.keyboardOpen, event.touch)
          && m_config.keyboard
          && m_pointerView->ryoku == nullptr
          && m_pointerView->auth.capsule().contains(m_pointerX, m_pointerY)
          && !m_pointerView->auth.peekRect().contains(m_pointerX, m_pointerY)) {
        m_pointerView->keyboard.setOpen(true);
      }
      m_pointerView->chrome.dropFocus();
      pressChrome(*m_pointerView, m_pointerView->chrome.hitTest(m_pointerX, m_pointerY));
      relayout();
    }

    void pressChrome(OutputView& view, AuthChrome::Hit hit) {
      const auto toggle = [this, &view](AuthChrome::Menu menu) {
        const bool same = m_menu == menu && m_menuView == &view;
        m_menu = same ? AuthChrome::Menu::None : menu;
        m_menuView = same ? nullptr : &view;
        m_hover = -1;
      };
      switch (hit.target) {
      case AuthChrome::Target::Peek:
        closeMenu();
        m_peekView = &view;
        m_peek.hold(std::nullopt);
        break;
      case AuthChrome::Target::Power:
        toggle(AuthChrome::Menu::Power);
        break;
      case AuthChrome::Target::Session:
        toggle(AuthChrome::Menu::Session);
        break;
      case AuthChrome::Target::People:
        toggle(AuthChrome::Menu::People);
        break;
      case AuthChrome::Target::Person:
        pickPerson(hit.index);
        break;
      case AuthChrome::Target::Keyboard:
        m_menu = AuthChrome::Menu::None;
        m_menuView = nullptr;
        view.keyboard.toggle();
        break;
      case AuthChrome::Target::Item:
        pickItem(hit.index);
        break;
      case AuthChrome::Target::Menu:
      case AuthChrome::Target::Layout: // the login screen has the layout in its island
        return;
      case AuthChrome::Target::None:
        m_menu = AuthChrome::Menu::None;
        m_menuView = nullptr;
        break;
      }
    }

    void pickItem(int index) {
      const auto menu = m_menu;
      m_menu = AuthChrome::Menu::None;
      m_menuView = nullptr;
      m_hover = -1;
      if (index < 0) {
        return;
      }
      const auto i = static_cast<std::size_t>(index);
      if (menu == AuthChrome::Menu::Power) {
        static constexpr std::array<const char*, 3> kMethods{"Suspend", "Reboot", "PowerOff"};
        // Anybody can press this without a password, and it would lose what the person who is logged in has open.
        const auto in = std::ranges::find(m_others, true, &AuthPerson::loggedIn);
        if (i > 0 && in != m_others.end()) {
          setHint(i18n::tr(i == 1 ? "auth.greeter.still-in-restart" : "auth.greeter.still-in-shut-down", "name", in->name), true);
        } else if (i < kMethods.size()) {
          logindCall(kMethods[i]);
        }
      } else if (menu == AuthChrome::Menu::Session && i < m_sessions.size()) {
        m_sessionIndex = i;
      }
    }

    // A new user needs a new PAM conversation: cancel the open one; its reply starts the next (Cancelling).
    void switchUser(const std::string& login) {
      if (m_phase == Phase::Posting || m_phase == Phase::Starting) {
        return;
      }
      m_user = login;
      syncOthers();
      clearPassword();
      m_submitQueued = false;
      m_hint.clear();
      m_hintError = false;
      if (m_phase == Phase::Creating) {
        m_phase = Phase::Superseded;
      } else if (m_phase == Phase::Waiting) {
        m_phase = m_greetd.requestCancelSession() ? Phase::Cancelling : Phase::Idle;
      } else if (m_phase == Phase::Idle && m_greetd.isConnected()) {
        createSession();
      }
    }

    void onGreetdReadable() {
      while (auto response = m_greetd.readMessage()) {
        onGreetdResponse(*response);
      }
      // A closed socket or a frame that does not parse leaves the connection unusable. The greeter exits: the
      // compositor ends the greeter session and greetd starts a new one.
      if (const auto& error = m_greetd.lastError(); error.has_value()) {
        kLog.error("greetd connection lost: {}", error->description);
        m_greetd.disconnect();
      }
    }

    void onGreetdResponse(const GreetdResponse& response) {
      if (m_phase == Phase::Superseded) {
        if (response.type == GreetdResponseType::Error) {
          createSession();
        } else {
          m_phase = m_greetd.requestCancelSession() ? Phase::Cancelling : Phase::Idle;
        }
        return;
      }
      switch (response.type) {
      case GreetdResponseType::AuthMessage:
        if (response.authMessage.type == GreetdAuthMessageType::Secret
            || response.authMessage.type == GreetdAuthMessageType::Visible) {
          m_phase = Phase::Waiting;
          m_failedSessions = 0;
          if (m_hintUntilPrompt) {
            setHint({}, false);
          }
          if (m_submitQueued) {
            postPassword();
          }
        } else {
          // Info and error lines are shown and acknowledged with an empty response, as greetd requires.
          if (!response.authMessage.message.empty()) {
            setHint(response.authMessage.message, response.authMessage.type == GreetdAuthMessageType::Error);
          }
          (void)m_greetd.requestPostAuthData({});
        }
        break;
      case GreetdResponseType::Success:
        if (m_phase == Phase::Cancelling) {
          createSession();
        } else if (m_phase == Phase::Dropping) {
          m_phase = Phase::Idle;
        } else if (m_phase == Phase::Starting) {
          beginExit();
        } else if (m_sessionIndex < m_sessions.size()) {
          writeState("last-user", m_user);
          writeState("last-session", m_sessions[m_sessionIndex].id);
          GreetdSessionCommand command = m_sessions[m_sessionIndex].command;
          // The session compositor holds this greeter's last frame only for a fresh login (output/held_frame.h).
          command.environment.push_back({"ANDROMEDA_LOGIN_HANDOFF", std::to_string(std::time(nullptr))});
          m_phase = m_greetd.requestStartSession(command) ? Phase::Starting : Phase::Idle;
          relayout();
        } else {
          kLog.error("no wayland session is installed");
          setHint(i18n::tr("auth.greeter.no-session"), true);
          ++m_failedSessions;
          m_sessionRetryAt = std::chrono::steady_clock::now() + kSessionRetryDelay;
          m_phase = m_greetd.requestCancelSession() ? Phase::Dropping : Phase::Idle;
        }
        break;
      case GreetdResponseType::Error:
        // After a wrong password greetd's worker has already ended, so a cancel fails although the session is gone.
        if (m_phase == Phase::Cancelling) {
          kLog.info("greetd's session had already ended when it was cancelled: {}", response.error.description);
          createSession();
          break;
        }
        if (response.error.type == GreetdErrorType::AuthError) {
          setHint(i18n::tr("auth.greeter.wrong-password"), true);
          for (auto& view : m_views) {
            if (view->ryoku != nullptr) {
              view->ryoku->playRejected();
            } else {
              view->auth.playRejected();
            }
          }
        } else {
          // greetd's own text names sockets and errno values: it goes to the log, and the screen says what happened.
          const bool retrying = m_phase == Phase::Creating || m_phase == Phase::Dropping;
          if (!retrying) { // a refused session is logged below
            kLog.error("greetd error while {}: {}", phaseName(m_phase), response.error.description);
          }
          setHint(
              i18n::tr(
                  retrying                     ? "auth.greeter.retrying"
                  : m_phase == Phase::Starting ? "auth.greeter.start-failed"
                                               : "auth.greeter.check-failed"
              ),
              true
          );
          // Cleared when the new session asks for the password, so it never sits over a working prompt.
          m_hintUntilPrompt = retrying;
        }
        // A failed create_session leaves no session, so no password could ever be posted: open a new one after a
        // pause (greetd's worker can die with the user session: "unable to send message: ...").
        if (m_phase == Phase::Creating || m_phase == Phase::Dropping) {
          kLog.error("greetd refused a session for '{}': {}", Private{m_user}, response.error.description);
          m_phase = Phase::Idle;
          ++m_failedSessions;
          m_sessionRetryAt = std::chrono::steady_clock::now() + kSessionRetryDelay;
        } else {
          m_phase = m_greetd.requestCancelSession() ? Phase::Cancelling : Phase::Idle;
        }
        break;
      }
    }

    std::string m_user;
    GreeterConfig m_config;
    std::vector<UserEntry> m_users;
    std::vector<SessionEntry> m_sessions;
    std::size_t m_sessionIndex = 0;
    AuthColumn::Status m_status;
    std::unique_ptr<SystemBus> m_systemBus;
    std::unique_ptr<SystemBusPollSource> m_systemBusPoll;
    std::unique_ptr<UPowerService> m_upower;
    std::unique_ptr<PowerProfilesService> m_powerProfiles;
    std::unique_ptr<NetworkLockClient> m_network;
    std::unique_ptr<sdbus::IProxy> m_logind;
    std::unique_ptr<PeopleService> m_people;
    // Everyone but m_user, as the corner shows them.
    std::vector<AuthPerson> m_others;
    // m_user was chosen (--user, a switch, a click), not taken from the last login.
    bool m_picked = false;
    AuthChrome::Menu m_menu = AuthChrome::Menu::None;
    OutputView* m_menuView = nullptr;
    OutputView* m_pointerView = nullptr;
    float m_pointerX = 0.0F;
    float m_pointerY = 0.0F;
    // Minimal shows the island and chrome only after the pointer moves.
    bool m_pointerMoved = false;
    // The timer or alarm of `uid` that rings here.
    struct Ring {
      std::uint32_t uid = 0;
      std::chrono::steady_clock::time_point last;
      bool silenced = false;
    };
    static constexpr std::chrono::seconds kRingEnds{10};
    std::optional<Ring> m_ring;
    bool m_ringPlaying = false;
    ProcessPollSource m_processPoll{process::AsyncProcessManager::instance()};
    std::chrono::steady_clock::time_point m_lastInput = std::chrono::steady_clock::now();
    // Picture layout: the password field and the row show.
    bool m_awake = false;
    static constexpr std::chrono::seconds kRestAfter{10};
    // The power-saver profile is active: the clock motion stops, as on the lock screen.
    bool m_powerSaver = false;
    int m_hover = -1;
    GreetdClient m_greetd;
    Phase m_phase = Phase::Idle;
    std::string m_password;
    // Shows the password on m_peekView while its button is held.
    PasswordPeek m_peek;
    OutputView* m_peekView = nullptr;
    std::string m_hint;
    bool m_hintError = false;
    // The hint reports a session being opened again: the next password prompt clears it.
    bool m_hintUntilPrompt = false;
    bool m_submitQueued = false;
    bool m_sessionStarted = false;
    static constexpr std::chrono::milliseconds kSessionRetryDelay{1000};
    static constexpr int kMaxFailedSessions = 3;
    int m_failedSessions = 0;
    std::optional<std::chrono::steady_clock::time_point> m_sessionRetryAt;
    // Login accepted: the auth column Returns, then the greeter exits and leaves its last frame on screen for the
    // session compositor's held frame (.agent/DESIGN.md "Login transition design").
    bool m_exiting = false;
    std::size_t m_exitsDone = 0;
    std::chrono::steady_clock::time_point m_exitDeadline{};
    void beginExit() {
      if (m_exiting) {
        return;
      }
      m_exiting = true;
      m_exitDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(600);
      for (auto& view : m_views) {
        // Ryoku's granted blast ends on a white flash; the held frame stays on the calm scene (TASK-login L4).
        if (view->ryoku != nullptr) {
          ++m_exitsDone;
        } else {
          view->auth.playAccepted(&view->chrome.layer(), [this] { ++m_exitsDone; });
        }
        view->surface->requestRedraw();
      }
    }
    bool m_trimmed = false;
    bool m_graphicsLost = false;
    WaylandConnection m_wayland;
    GlSharedContext m_gl;
    RenderContext m_render;
    std::vector<std::unique_ptr<OutputView>> m_views;
  };

} // namespace

int runGreeterHost(int argc, char* argv[]) {
  std::string user;
  for (int i = 2; i < argc; ++i) {
    if (std::strcmp(argv[i], "--user") == 0 && i + 1 < argc) {
      user = argv[++i];
    } else {
      std::println(stderr, "usage: andromeda-shell greeter [--user NAME]");
      return 2;
    }
  }
  std::signal(SIGTERM, onSignal);
  std::signal(SIGINT, onSignal);
  andromeda::crash::install("andromeda-greeter", NOCTALIA_VERSION);
  kLog.info("greeter mode start");
  GreeterHost host(std::move(user));
  if (!host.initialize()) {
    return 1;
  }
  return host.run();
}
