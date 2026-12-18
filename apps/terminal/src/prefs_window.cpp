#include "prefs_window.h"

#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "app/app_window.h"
#include "core/input/cursor_shape.h"
#include "core/deferred_call.h"
#include "core/blocking_pool.h"
#ifdef ANDROMEDA_TERM_HOOK_PATH
#include "core/log.h"
#include "core/process/process.h"
#endif
#include "core/input/key_chord.h"
#include "core/input/key_modifiers.h"
#include "design_tokens.h"
#include "terminal_view.h"
#include "ui/builders.h"
#include "core/files/resource_paths.h"
#include "ui/controls/image.h"
#include "ui/controls/pinned.h"
#include "ui/palette.h"
#include "render/animation/animation_manager.h"
#include "render/animation/motion_service.h"
#include "render/scene/shader_scene_node.h"
#include "ui/style.h"

#include <fontconfig/fontconfig.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <cmath>
#include <set>

namespace term {

  namespace {
    std::string materialName(WindowMaterial material) {
    switch (material) {
    case WindowMaterial::Solid: return i18n::tr("terminal.prefs.material-solid");
    case WindowMaterial::Glass: return i18n::tr("terminal.prefs.material-glass");
    case WindowMaterial::GlassSidebar: return i18n::tr("terminal.prefs.material-glass-sidebar");
    case WindowMaterial::GlassContent: return i18n::tr("terminal.prefs.material-glass-content");
    }
    return i18n::tr("terminal.prefs.material-solid");
  }

  } // namespace

  namespace {

    std::string errorLine(int line) {
      return line > 0 ? i18n::tr("terminal.prefs.error-line", "line", line) : std::string();
    }

    std::string lower(std::string_view text) {
      std::string out(text);
      std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      return out;
    }

    std::vector<std::string> monoFamilies() {
      std::set<std::string> seen;
      FcPattern* pattern = FcPatternBuild(nullptr, FC_SPACING, FcTypeInteger, FC_MONO, nullptr);
      FcObjectSet* objects = FcObjectSetBuild(FC_FAMILY, nullptr);
      if (FcFontSet* fonts = FcFontList(nullptr, pattern, objects); fonts != nullptr) {
        for (int i = 0; i < fonts->nfont; ++i) {
          FcChar8* family = nullptr;
          if (FcPatternGetString(fonts->fonts[i], FC_FAMILY, 0, &family) == FcResultMatch) {
            seen.insert(reinterpret_cast<const char*>(family));
          }
        }
        FcFontSetDestroy(fonts);
      }
      FcObjectSetDestroy(objects);
      FcPatternDestroy(pattern);
      std::vector<std::string> out(seen.begin(), seen.end());
      std::ranges::sort(out, [](const std::string& a, const std::string& b) { return lower(a) < lower(b); });
      return out;
    }

    // /etc/shells without duplicates through symlinks (/bin/zsh and /usr/bin/zsh).
    std::vector<std::string> installedShells() {
      std::vector<std::string> out;
      std::set<std::filesystem::path> seen;
      std::ifstream in("/etc/shells");
      for (std::string line; std::getline(in, line);) {
        if (line.empty() || line[0] != '/') {
          continue;
        }
        std::error_code ec;
        const auto real = std::filesystem::canonical(line, ec);
        if (!ec && seen.insert(real).second) {
          out.push_back(line);
        }
      }
      return out;
    }

    std::string tildePath(const std::filesystem::path& path) {
      const char* home = std::getenv("HOME");
      const std::string text = path.string();
      if (home != nullptr && *home != '\0' && text.starts_with(home)) {
        return "~" + text.substr(std::string_view(home).size());
      }
      return text;
    }

    std::unique_ptr<Node> keysLabel(std::string text, float s) {
      return ui::label({.text = std::move(text),
                        .fontSize = Tokens::typeBody.size * s,
                        .color = colorSpecFromRole(ColorRole::Label2)});
    }

  } // namespace

  PrefsWindow::PrefsWindow(AppWindow& window, SettingsStore& store, ThemeActions actions)
      : m_window(window), m_store(store), m_actions(std::move(actions)), m_monoFonts(monoFamilies()), m_shells(installedShells()),
        m_inspector(window,
                    {.title = i18n::tr("terminal.prefs.title"),
                     .searchPlaceholder = i18n::tr("terminal.prefs.search"),
                     .noResults = [](const std::string& query) { return i18n::tr("terminal.prefs.no-results", "query", query); },
                     .groups = [this] { return groups(); },
                     .notices = [this] { return fileNotices(); },
                     .pages = [] {
                       return std::vector<PrefsInspector::Page>{{.id = kKeyboardPane,
                                                                 .title = i18n::tr("terminal.prefs.keyboard"),
                                                                 .hint = i18n::tr("terminal.prefs.shortcuts-help")}};
                     },
                     .preview = [this](Renderer& renderer, float s, float width, float height) {
                       return preview(renderer, s, width, height);
                     },
                     .previewKey = [this] { return m_store.settings().theme; },
                     .firstKey = [this](const KeyboardEvent& event) { return captureKey(event); },
                     .paneChanged = [this] { m_capture = Idle{}; }}) {
    // A control's own callback writes the file: rebuild after it returns, not under it.
    m_storeChanged = m_store.changed().connect([this] { m_inspector.scheduleRefill(); });
#ifdef ANDROMEDA_TERM_HOOK_PATH
    probeHooks();
#endif
  }

#ifdef ANDROMEDA_TERM_HOOK_PATH
  namespace {
    constexpr Logger kLog("terminal");
    constexpr auto kHookTimeout = std::chrono::seconds(10);
    using HookEnv = std::vector<std::pair<std::string, std::optional<std::string>>>; // HookEnv
    // andromeda-term-hook exit codes (term-hook/src/main.rs).
    constexpr int kHookRefused = 3;
    constexpr int kHookNotInstalled = 4;
    constexpr int kHookWriteFailed = 5;
    // Claude Code reads managed settings only from /etc, whatever the install prefix.
    constexpr const char* kClaudeDropIn = "/etc/claude-code/managed-settings.d/50-andromeda.json";

    std::string hookProgram() {
      if (const char* path = std::getenv("ANDROMEDA_TERM_HOOK"); path != nullptr && *path != '\0') {
        return path;
      }
      return ANDROMEDA_TERM_HOOK_PATH;
    }

    void logHook(const process::RunResult& result) {
      kLog.warn("andromeda-term-hook exit {}{}: {}", result.exitCode, result.timedOut ? " (timeout)" : "",
                result.err.substr(0, result.err.find('\n')));
    }

    process::RunResult runHelper(std::vector<std::string> args, const HookEnv& env) {
      process::RunOptions options{.timeout = kHookTimeout};
      for (const auto& [name, value] : env) {
        options.env.push_back({name, value});
      }
      args.insert(args.begin(), hookProgram());
      return process::runSync(args, options);
    }

    // The agents read their config folders from the environment of the shell they start in, not the app's.
    HookEnv loginEnv(const std::string& shell) {
      const process::RunResult result = process::runSyncWithTimeout({shell, "-l", "-c", "env -0"}, kHookTimeout);
      if (!result) {
        kLog.warn("{} -l: exit {}{}; agent chat uses the app environment", shell, result.exitCode,
                  result.timedOut ? " (timeout)" : "");
        return {};
      }
      HookEnv env{{"HOME", std::nullopt}, {"CODEX_HOME", std::nullopt}, {"XDG_CONFIG_HOME", std::nullopt}};
      std::string_view rest = result.out;
      while (!rest.empty()) {
        const std::size_t end = rest.find('\0');
        const std::string_view entry = rest.substr(0, end);
        const std::size_t eq = entry.find('=');
        for (auto& [name, value] : env) {
          if (eq == name.size() && entry.starts_with(name)) {
            value = std::string(entry.substr(eq + 1));
          }
        }
        rest = end == std::string_view::npos ? std::string_view() : rest.substr(end + 1);
      }
      if (!env.front().second) {
        kLog.warn("{} -l sets no HOME; agent chat uses the app environment", shell);
        return {};
      }
      return env;
    }
  } // namespace

  PrefsWindow::HookState PrefsWindow::probeHook(std::string_view agent, const HookEnv& env) {
    const process::RunResult result = runHelper({"status", std::string(agent)}, env);
    if (!result) {
      logHook(result);
      return HookUnknown{i18n::tr(result.timedOut ? "terminal.prefs.agent-timeout" : "terminal.prefs.agent-failed")};
    }
    const std::string_view out = result.out;
    const std::size_t newline = out.find('\n');
    const std::string_view word = out.substr(0, newline);
    std::string path(newline == std::string_view::npos ? std::string_view() : out.substr(newline + 1));
    while (!path.empty() && path.back() == '\n') {
      path.pop_back();
    }
    static constexpr std::array<std::pair<std::string_view, Hook>, 4> kWords{
        {{"missing", Hook::Missing}, {"installed", Hook::Installed}, {"stale", Hook::Stale}, {"foreign", Hook::Foreign}}};
    const auto* it = std::ranges::find(kWords, word, &std::pair<std::string_view, Hook>::first);
    if (it == kWords.end()) {
      kLog.warn("andromeda-term-hook status {}: unknown answer {}", agent, word);
      return HookUnknown{i18n::tr("terminal.prefs.agent-failed")};
    }
    return HookReady{it->second, std::move(path)};
  }

  void PrefsWindow::probeHooks() {
    const std::string shell = m_store.shell();
    BlockingPool::instance().run<HookProbe>(
        m_alive,
        [shell] {
          HookProbe probe{.hooks = {}, .claude = ClaudeHook::Off, .env = loginEnv(shell)};
          for (std::size_t agent = 0; agent < kHookAgents.size(); ++agent) {
            probe.hooks[agent] = probeHook(kHookAgents[agent], probe.env);
          }
          std::error_code error;
          if (std::filesystem::exists(kClaudeDropIn, error)) {
            probe.claude = ClaudeHook::On;
          }
          return probe;
        },
        [this](HookProbe probe) {
          m_hooks = std::move(probe.hooks);
          m_claude = probe.claude;
          m_hookEnv = std::move(probe.env);
          m_inspector.refill();
        });
  }

  void PrefsWindow::checkHook(std::size_t agent) {
    setHook(agent, HookChecking{});
    BlockingPool::instance().run<HookState>(
        m_alive, [agent, env = m_hookEnv] { return probeHook(kHookAgents[agent], env); },
        [this, agent](HookState state) { setHook(agent, std::move(state)); });
  }

  void PrefsWindow::runHook(std::size_t agent, HookChange change) {
    if (std::holds_alternative<HookBusy>(m_hooks[agent]) || std::holds_alternative<HookChecking>(m_hooks[agent])) {
      return;
    }
    setHook(agent, HookBusy{change});
    BlockingPool::instance().run<HookState>(
        m_alive,
        [agent, change, env = m_hookEnv]() -> HookState {
          std::string verb;
          switch (change) {
          case HookChange::Install:
            verb = "install";
            break;
          case HookChange::Uninstall:
            verb = "uninstall";
            break;
          }
          const process::RunResult result = runHelper({verb, std::string(kHookAgents[agent])}, env);
          if (!result) {
            logHook(result);
          }
          HookState now = probeHook(kHookAgents[agent], env);
          if (result) {
            return now;
          }
          if (auto* ready = std::get_if<HookReady>(&now)) {
            // A run killed at the timeout may still have written its change: the probe tells.
            const Hook wanted = change == HookChange::Install ? Hook::Installed : Hook::Missing;
            if (ready->status == Hook::Foreign || (result.timedOut && ready->status == wanted)) {
              return now;
            }
            std::string message;
            if (result.timedOut) {
              message = i18n::tr("terminal.prefs.agent-timeout");
            } else if (result.exitCode == kHookRefused) {
              message = i18n::tr("terminal.prefs.agent-refused");
            } else if (result.exitCode == kHookNotInstalled) {
              message = i18n::tr("terminal.prefs.agent-not-installed");
            } else if (result.exitCode == kHookWriteFailed) {
              message = i18n::tr("terminal.prefs.agent-write-failed", "path", ready->path);
            } else {
              message = i18n::tr("terminal.prefs.agent-failed");
            }
            return HookFailed{change, std::move(*ready), std::move(message)};
          }
          return HookUnknown{i18n::tr(result.exitCode == kHookNotInstalled ? "terminal.prefs.agent-not-installed"
                                                                          : "terminal.prefs.agent-failed")};
        },
        [this, agent](HookState state) { setHook(agent, std::move(state)); });
  }

  void PrefsWindow::setHook(std::size_t agent, HookState state) {
    m_hooks[agent] = std::move(state);
    m_inspector.refill();
  }

  PrefsWindow::Row PrefsWindow::hookRow(std::size_t agent, std::string label) const {
    auto* self = const_cast<PrefsWindow*>(this);
    const std::weak_ptr<const void> alive = m_alive;
    // A control's callback rebuilds the column: run the work after the callback returns.
    const auto later = [alive](std::function<void()> work) {
      return [alive, work = std::move(work)] { DeferredCall::callLaterIfAlive(alive, work); };
    };
    struct Look {
      bool on = false;
      bool enabled = false;
      std::string detail;
      Row::Tone tone = Row::Tone::Plain;
      std::string action;
      std::function<void()> onAction;
    };
    const auto ready = [&](const HookReady& now) {
      Look look;
      switch (now.status) {
      case Hook::Missing:
        look = {.on = false, .enabled = true};
        break;
      case Hook::Installed:
        look = {.on = true, .enabled = true};
        break;
      case Hook::Stale:
        look = {.on = true,
                .enabled = true,
                .detail = i18n::tr("terminal.prefs.agent-stale"),
                .tone = Row::Tone::Warning,
                .action = i18n::tr("terminal.prefs.repair"),
                .onAction = later([self, agent] { self->runHook(agent, HookChange::Install); })};
        break;
      case Hook::Foreign:
        look = {.on = false,
                .enabled = false,
                .detail = i18n::tr(kHookAgents[agent] == "opencode" ? "terminal.prefs.agent-foreign-plugin"
                                                                      : "terminal.prefs.agent-foreign-hooks"),
                .tone = Row::Tone::Warning};
        if (m_actions.openPath && !now.path.empty()) {
          look.action = i18n::tr("terminal.prefs.show-file");
          look.onAction = [self, path = std::filesystem::path(now.path)] { self->m_actions.openPath(path); };
        }
        break;
      }
      return look;
    };
    struct Visit {
      const decltype(ready)& readyLook;
      const decltype(later)& deferred;
      PrefsWindow* self;
      std::size_t agent;
      Look operator()(const HookChecking&) const {
        return {.detail = i18n::tr("terminal.prefs.agent-checking")};
      }
      Look operator()(const HookReady& now) const { return readyLook(now); }
      Look operator()(const HookBusy& busy) const {
        Look look;
        switch (busy.change) {
        case HookChange::Install:
          look = {.on = true, .detail = i18n::tr("terminal.prefs.agent-setting-up")};
          break;
        case HookChange::Uninstall:
          look = {.on = false, .detail = i18n::tr("terminal.prefs.agent-turning-off")};
          break;
        }
        return look;
      }
      Look operator()(const HookFailed& failed) const {
        Look look = readyLook(failed.now);
        look.detail = failed.message;
        look.tone = Row::Tone::Danger;
        look.action = i18n::tr("terminal.prefs.try-again");
        look.onAction = deferred([self = self, agent = agent, change = failed.change] { self->runHook(agent, change); });
        return look;
      }
      Look operator()(const HookUnknown& unknown) const {
        return {.detail = unknown.message,
                .tone = Row::Tone::Danger,
                .action = i18n::tr("terminal.prefs.try-again"),
                .onAction = deferred([self = self, agent = agent] { self->checkHook(agent); })};
      }
    };
    Look look = std::visit(Visit{ready, later, self, agent}, m_hooks[agent]);
    Row row{std::move(label), look.detail, nullptr};
    row.detailTone = look.tone;
    row.control = [self, agent, later, look = std::move(look)](float s, float) -> std::unique_ptr<Node> {
      auto box = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
      if (look.onAction) {
        box->addChild(ui::button({.text = look.action,
                                  .fontSize = Tokens::typeFootnote.size * s,
                                  .variant = ButtonVariant::Ghost,
                                  .radius = Style::scaledRadiusSm(s),
                                  .height = Tokens::sizeControlS * s,
                                  .onClick = look.onAction}));
      }
      box->addChild(ui::toggle({.checked = look.on,
                                .enabled = look.enabled,
                                .scale = s,
                                .onChange = [self, agent, later](bool on) {
                                  later([self, agent, on] {
                                    self->runHook(agent, on ? HookChange::Install : HookChange::Uninstall);
                                  })();
                                }}));
      return box;
    };
    return row;
  }

#endif

  void PrefsWindow::change(const std::function<void(Settings&)>& edit) {
    Settings next = m_store.settings();
    edit(next);
    if (next != m_store.settings()) {
      m_store.update(next);
    }
  }

  void PrefsWindow::setCapture(Capture next) {
    m_capture = std::move(next);
    // Called from a row's click: rebuild after its callback returns, not under it.
    m_inspector.scheduleRefill();
  }

  bool PrefsWindow::captureKey(const KeyboardEvent& event) {
    if (std::holds_alternative<Idle>(m_capture)) {
      return false;
    }
    if (!event.pressed || event.repeat) {
      return true;
    }
    const auto* replacing = std::get_if<Replacing>(&m_capture);
    const Action action = replacing != nullptr ? replacing->action : std::get<Recording>(m_capture).action;
    const std::uint32_t mods = event.modifiers & (KeyMod::Ctrl | KeyMod::Shift | KeyMod::Alt | KeyMod::Super);
    if (mods == 0 && event.sym == XKB_KEY_Escape) {
      setCapture(Idle{});
      return true;
    }
    if (mods == 0 && event.sym == XKB_KEY_BackSpace) {
      setCapture(Idle{});
      change([action](Settings& x) { x.keys.bind(action, {}); });
      return true;
    }
    const bool modifierKey = (event.sym >= XKB_KEY_Shift_L && event.sym <= XKB_KEY_Hyper_R) || event.sym == XKB_KEY_ISO_Level3_Shift
                             || event.sym == XKB_KEY_ISO_Level5_Shift;
    const bool functionKey = event.sym >= XKB_KEY_F1 && event.sym <= XKB_KEY_F24;
    const bool pageKey = mods == KeyMod::Shift
                         && (event.sym == XKB_KEY_Page_Up || event.sym == XKB_KEY_Page_Down || event.sym == XKB_KEY_Home
                             || event.sym == XKB_KEY_End);
    // A plain or Shift-only key belongs to the program in the terminal.
    if (modifierKey || ((mods & (KeyMod::Ctrl | KeyMod::Alt)) == 0 && !functionKey && !pageKey)) {
      return true;
    }
    const Chord chord = chordOf(event.sym, event.unshifted, event.modifiers);
    const std::optional<Action> owner = m_store.settings().keys.actionOf(chord);
    if (owner && *owner != action && (replacing == nullptr || replacing->chord != chord)) {
      setCapture(Replacing{action, chord, *owner});
      return true;
    }
    setCapture(Idle{});
    change([action, chord](Settings& x) { x.keys.bind(action, {chord}); });
    return true;
  }

  void PrefsWindow::importTheme(const std::filesystem::path& folder) {
    auto result = themes::importThemeFolder(folder, m_store.themes().dir());
    if (auto* error = std::get_if<themes::ThemeError>(&result)) {
      m_importError = ImportError{folder.filename().string(), std::move(*error)};
      m_inspector.refill();
      return;
    }
    m_importError.reset();
    m_inspector.refill();
    change([id = std::get<std::string>(result)](Settings& x) { x.theme = id; });
  }

  std::vector<PrefsWindow::Group> PrefsWindow::groups() const {
    const Settings& now = m_store.settings();
    std::vector<Group> out;
    auto* self = const_cast<PrefsWindow*>(this);

    const auto toggle = [self](bool value, std::function<void(Settings&, bool)> set, bool enabled = true) {
      return PrefsInspector::toggle(
          value, [self, set = std::move(set)](bool on) { self->change([&](Settings& x) { set(x, on); }); }, enabled);
    };
    const auto stepper = [self](int value, int min, int max, std::string suffix, std::function<void(Settings&, int)> set,
                                bool enabled = true) {
      return PrefsInspector::stepper(
          value, min, max, std::move(suffix), [self, set = std::move(set)](int v) { self->change([&](Settings& x) { set(x, v); }); },
          enabled);
    };
    const auto segmented = [self](std::vector<std::string> labels, std::size_t selected,
                                  std::function<void(Settings&, std::size_t)> set) {
      return PrefsInspector::segmented(std::move(labels), selected, [self, set = std::move(set)](std::size_t i) {
        self->change([&](Settings& x) { set(x, i); });
      });
    };
    const auto select = [self](std::vector<std::string> options, std::size_t selected,
                               std::function<void(Settings&, std::size_t)> set) {
      return PrefsInspector::select(std::move(options), selected, [self, set = std::move(set)](std::size_t i) {
        self->change([&](Settings& x) { set(x, i); });
      });
    };

    out.push_back({.pane = PrefsInspector::kMain,
                   .title = i18n::tr("terminal.prefs.theme"),
                   .rows = {{i18n::tr("terminal.prefs.theme"), "", [self](float s, float w) { return self->themeTiles(s, w); }, true}},
                   .bare = true,
                   .notices = themeNotices()});
    out.push_back({.pane = PrefsInspector::kMain,
                   .title = i18n::tr("terminal.prefs.window"),
                   .rows = {{i18n::tr("terminal.prefs.window"), "", [self](float s, float w) { return self->materialTiles(s, w); }, true}},
                   .bare = true});
    out.push_back({PrefsInspector::kMain,
                   i18n::tr("terminal.prefs.sidebar"),
                   {{i18n::tr("terminal.prefs.floating-sidebar"), i18n::tr("terminal.prefs.floating-sidebar-hint"),
                     toggle(now.floatingSidebar, [](Settings& x, bool on) { x.floatingSidebar = on; })}}});
    // Text
    {
      std::vector<std::string> fonts{i18n::tr("terminal.prefs.font-default", "name", std::string(Tokens::fontMono).substr(0, std::string(Tokens::fontMono).find(',')))};
      std::size_t selected = 0;
      for (const auto& family : m_monoFonts) {
        if (family == now.font) {
          selected = fonts.size();
        }
        fonts.push_back(family);
      }
      if (!now.font.empty() && selected == 0) {
        selected = fonts.size();
        fonts.push_back(now.font); // set by hand to a font fontconfig does not list as mono
      }
      out.push_back({PrefsInspector::kMain,
                     i18n::tr("terminal.prefs.text"),
                     {{i18n::tr("terminal.prefs.font"), "", select(fonts, selected, [fonts](Settings& x, std::size_t i) {
                         x.font = i == 0 ? std::string() : fonts[i];
                       })},
                      {i18n::tr("terminal.prefs.size"), "",
                       stepper(now.fontSize, SettingsLimits::kFontSizeMin, SettingsLimits::kFontSizeMax, " px",
                               [](Settings& x, int v) { x.fontSize = v; })},
                      {i18n::tr("terminal.prefs.bright-bold"), i18n::tr("terminal.prefs.bright-bold-hint"),
                       toggle(now.boldIsBright, [](Settings& x, bool on) { x.boldIsBright = on; })},
                      {i18n::tr("terminal.prefs.padding"), i18n::tr("terminal.prefs.padding-hint"),
                       stepper(now.padding, SettingsLimits::kPaddingMin, SettingsLimits::kPaddingMax, " px",
                               [](Settings& x, int v) { x.padding = v; })}}});
    }

    out.push_back({PrefsInspector::kMain,
                   i18n::tr("terminal.prefs.cursor"),
                   {{i18n::tr("terminal.prefs.cursor-shape"), i18n::tr("terminal.prefs.cursor-hint"),
                     segmented({i18n::tr("terminal.prefs.cursor-block"), i18n::tr("terminal.prefs.cursor-bar"), i18n::tr("terminal.prefs.cursor-underline")}, static_cast<std::size_t>(now.cursor),
                               [](Settings& x, std::size_t i) { x.cursor = static_cast<CursorShape>(i); })},
                    {i18n::tr("terminal.prefs.blink"), "", toggle(now.cursorBlink, [](Settings& x, bool on) { x.cursorBlink = on; })},
                    {i18n::tr("terminal.prefs.focus-outline"), i18n::tr("terminal.prefs.focus-outline-hint"),
                     toggle(now.focusRing, [](Settings& x, bool on) { x.focusRing = on; })}}});

    // Terminal
    out.push_back({PrefsInspector::kMain,
                   i18n::tr("terminal.prefs.terminal"),
                   {{i18n::tr("terminal.prefs.scrollback"), i18n::tr("terminal.prefs.scrollback-hint"),
                     stepper(now.scrollbackMb, SettingsLimits::kScrollbackMin, SettingsLimits::kScrollbackMax, " MB",
                             [](Settings& x, int v) { x.scrollbackMb = v; })},
                    {i18n::tr("terminal.prefs.unlimited-scrollback"), i18n::tr("terminal.prefs.unlimited-scrollback-hint"),
                     toggle(now.scrollback == Scrollback::Unlimited,
                            [](Settings& x, bool on) { x.scrollback = on ? Scrollback::Unlimited : Scrollback::Limited; })},
                    {i18n::tr("terminal.prefs.copy-on-select"), i18n::tr("terminal.prefs.copy-on-select-hint"),
                     toggle(now.copyOnSelect, [](Settings& x, bool on) { x.copyOnSelect = on; })},
                    {i18n::tr("terminal.prefs.focus-follows-mouse"), i18n::tr("terminal.prefs.focus-follows-mouse-hint"),
                     toggle(now.focusFollowsMouse, [](Settings& x, bool on) { x.focusFollowsMouse = on; })},
                    {i18n::tr("terminal.prefs.scroll-speed"), i18n::tr("terminal.prefs.scroll-speed-hint"),
                     stepper(now.scrollRows, SettingsLimits::kScrollRowsMin, SettingsLimits::kScrollRowsMax, " rows",
                             [](Settings& x, int v) { x.scrollRows = v; })},
                    {i18n::tr("terminal.prefs.bell"), "", segmented({i18n::tr("terminal.prefs.bell-flash"), i18n::tr("terminal.prefs.bell-sound"), i18n::tr("terminal.prefs.bell-off")}, static_cast<std::size_t>(now.bell),
                                           [](Settings& x, std::size_t i) { x.bell = static_cast<Bell>(i); })}}});

    // Sessions
    {
      std::vector<std::string> shells{i18n::tr("terminal.prefs.login-shell", "name", defaultShell())};
      std::size_t selected = 0;
      for (const auto& shell : m_shells) {
        if (shell == now.shell) {
          selected = shells.size();
        }
        shells.push_back(shell);
      }
      if (!now.shell.empty() && selected == 0) {
        selected = shells.size();
        shells.push_back(now.shell);
      }
      out.push_back({PrefsInspector::kMain,
                     i18n::tr("terminal.prefs.sessions"),
                     {{i18n::tr("terminal.prefs.shell"), i18n::tr("terminal.prefs.shell-hint"), select(shells, selected, [shells](Settings& x, std::size_t i) {
                         x.shell = i == 0 ? std::string() : shells[i];
                       })},
                      {i18n::tr("terminal.prefs.start-dir"), "",
                       segmented({i18n::tr("terminal.prefs.start-home"), i18n::tr("terminal.prefs.start-current")}, static_cast<std::size_t>(now.startDir),
                                 [](Settings& x, std::size_t i) { x.startDir = static_cast<StartDir>(i); })},
                      {i18n::tr("terminal.prefs.restore-sessions"), i18n::tr("terminal.prefs.restore-sessions-hint"),
                       toggle(now.restoreSessions, [](Settings& x, bool on) { x.restoreSessions = on; })}}});
    }

#ifdef ANDROMEDA_TERM_HOOK_PATH
    // Agent chat
    {
      Group chat{PrefsInspector::kMain,
                 i18n::tr("terminal.prefs.agent-chat"),
                 {}};
      std::string claudeDetail;
      switch (m_claude) {
      case ClaudeHook::Checking:
        claudeDetail = i18n::tr("terminal.prefs.agent-checking");
        break;
      case ClaudeHook::On:
        claudeDetail = i18n::tr("terminal.prefs.agent-claude-hint");
        break;
      case ClaudeHook::Off:
        claudeDetail = i18n::tr("terminal.prefs.agent-claude-missing");
        break;
      }
      chat.rows.push_back({"Claude Code", std::move(claudeDetail),
                           [on = m_claude == ClaudeHook::On](float s, float) -> std::unique_ptr<Node> {
                             return ui::toggle({.checked = on, .enabled = false, .scale = s});
                           }});
      chat.rows.push_back(hookRow(0, "Codex"));
      chat.rows.push_back(hookRow(1, "agy"));
      chat.rows.push_back(hookRow(2, "opencode"));
      chat.footer = i18n::tr("terminal.prefs.agent-chat-hint");
      out.push_back(std::move(chat));
    }
#endif

    // Notifications
    out.push_back({PrefsInspector::kMain,
                   i18n::tr("terminal.prefs.notifications"),
                   {{i18n::tr("terminal.prefs.notify-long"), "",
                     toggle(now.notifyLong, [](Settings& x, bool on) { x.notifyLong = on; })},
                    {i18n::tr("terminal.prefs.notify-seconds"), "",
                     stepper(now.notifySeconds, SettingsLimits::kNotifyMin, SettingsLimits::kNotifyMax, " s",
                             [](Settings& x, int v) { x.notifySeconds = v; }, now.notifyLong)},
                    {i18n::tr("terminal.prefs.notify-unfocused"), "",
                     toggle(now.notifyUnfocusedOnly, [](Settings& x, bool on) { x.notifyUnfocusedOnly = on; },
                            now.notifyLong)}}});

    // Keyboard
    {
      const std::size_t bound = std::ranges::count_if(actionTable(), [&](const ActionInfo& info) { return !now.keys.chords(info.action).empty(); });
      out.push_back({PrefsInspector::kMain,
                     i18n::tr("terminal.prefs.keyboard"),
                     {{i18n::tr("terminal.prefs.shortcuts"), "", [self, n = bound](float s, float) -> std::unique_ptr<Node> {
                         const float w = Tokens::sizeControlL * s;
                         const float h = Tokens::sizeControlS * s;
                         auto link = ui::row({.align = FlexAlign::Center,
                                              .justify = FlexJustify::End,
                                              .gap = Tokens::spaceP4 * s,
                                              .width = w,
                                              .height = h});
                         link->addChild(keysLabel(std::to_string(n), s));
                         link->addChild(ui::glyph({.glyph = "chevron-right",
                                                   .glyphSize = Tokens::sizeSymbolInline * s,
                                                   .color = colorSpecFromRole(ColorRole::Label3)}));
                         return ui::inputArea({.cursorShape = ::CursorShape::Pointer,
                                               .width = w,
                                               .height = h,
                                               .onClick = [self](const InputArea::PointerData&) { self->m_inspector.showPane(kKeyboardPane); }},
                                              std::move(link));
                       }}}});
      const auto labelOf = [](Action action) {
        const auto table = actionTable();
        const auto it = std::ranges::find(table, action, &ActionInfo::action);
        return it == table.end() ? std::string() : std::string(it->label);
      };
      Group group{kKeyboardPane, "", {}};
      for (const ActionInfo& info : actionTable()) {
        const Action action = info.action;
        std::string combo = now.keys.label(action, " ");
        std::string prompt;
        if (const auto* r = std::get_if<Recording>(&m_capture); r != nullptr && r->action == action) {
          prompt = i18n::tr("terminal.prefs.type-shortcut");
        } else if (const auto* q = std::get_if<Replacing>(&m_capture); q != nullptr && q->action == action) {
          prompt = i18n::tr("terminal.prefs.used-by", "name", labelOf(q->other));
        }
        const bool active = !prompt.empty();
        if (!active && combo.empty()) {
          prompt = i18n::tr("terminal.prefs.none");
        }
        group.rows.push_back(
            {.label = std::string(info.label),
             .control = [combo = std::move(combo), prompt = std::move(prompt), active](float s, float w) -> std::unique_ptr<Node> {
               if (!prompt.empty()) {
                 return ui::label({.text = prompt,
                                   .fontSize = Tokens::typeBody.size * s,
                                   .color = colorSpecFromRole(active ? ColorRole::AccentText : ColorRole::Label2),
                                   .maxWidth = w * 0.6F,
                                   .maxLines = 1,
                                   .ellipsize = TextEllipsize::End});
               }
               auto caps = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s});
               for (std::string_view rest = combo; !rest.empty();) {
                 const auto space = rest.find(' ');
                 caps->addChild(ui::keycap({.text = std::string(rest.substr(0, space)), .scale = s}));
                 rest = space == std::string_view::npos ? std::string_view() : rest.substr(space + 1);
               }
               return caps;
             },
             .onClick = [self, action] { self->setCapture(Recording{action}); }});
      }
      out.push_back(std::move(group));
      if (now.keys != Keybindings{}) {
        out.push_back({kKeyboardPane,
                       "",
                       {{i18n::tr("terminal.prefs.restore-shortcuts"), "", [self](float s, float) -> std::unique_ptr<Node> {
                           return ui::button({.text = i18n::tr("terminal.prefs.restore"),
                                              .fontSize = Tokens::typeFootnote.size * s,
                                              .variant = ButtonVariant::Ghost,
                                              .radius = Style::scaledRadiusSm(s),
                                              .height = Tokens::sizeControlS * s,
                                              .onClick = [self] {
                                                self->m_capture = Idle{};
                                                self->change([](Settings& x) { x.keys = Keybindings{}; });
                                              }});
                         }}}});
      }
    }
    if (m_actions.openPath) {
      out.push_back({PrefsInspector::kMain,
                     i18n::tr("terminal.prefs.settings-file"),
                     {{m_store.path().filename().string(), tildePath(m_store.path()), [self](float s, float) -> std::unique_ptr<Node> {
                         return ui::button({.text = i18n::tr("terminal.prefs.open"),
                                            .fontSize = Tokens::typeFootnote.size * s,
                                            .variant = ButtonVariant::Ghost,
                                            .radius = Style::scaledRadiusSm(s),
                                            .height = Tokens::sizeControlS * s,
                                            .onClick = [self] { self->m_actions.openPath(self->m_store.path()); }});
                       }}}});
    }
    return out;
  }

  std::function<void()> PrefsWindow::opener(std::filesystem::path path) const {
    if (!m_actions.openPath) {
      return nullptr;
    }
    return [this, path = std::move(path)] { m_actions.openPath(path); };
  }

  std::vector<PrefsInspector::Notice> PrefsWindow::fileNotices() const {
    std::vector<PrefsInspector::Notice> out;
    if (const auto* invalid = std::get_if<SettingsStore::Invalid>(&m_store.fileState())) {
      out.push_back({.title = i18n::tr("terminal.prefs.file-error", "name", m_store.path().filename().string()),
                     .detail = errorLine(invalid->error.line) + invalid->error.message + i18n::tr("terminal.prefs.last-good-settings"),
                     .action = i18n::tr("terminal.prefs.show-file"),
                     .onAction = opener(m_store.path())});
    }
    return out;
  }

  std::vector<PrefsInspector::Notice> PrefsWindow::themeNotices() const {
    std::vector<PrefsInspector::Notice> out;
    if (m_importError) {
      out.push_back({.title = i18n::tr("terminal.prefs.import-failed", "name", m_importError->folder),
                     .detail = errorLine(m_importError->error.line) + m_importError->error.message + ".",
                     .action = i18n::tr("terminal.prefs.try-again"),
                     .onAction = m_actions.importPackage});
    }
    for (const themes::ThemeEntry& entry : m_store.themes().entries()) {
      if (const auto* invalid = std::get_if<themes::ThemeEntry::Invalid>(&entry.state)) {
        out.push_back({.title = i18n::tr("terminal.prefs.theme-error", "name", entry.id),
                       .detail = errorLine(invalid->error.line) + invalid->error.message
                                 + (invalid->lastGood ? i18n::tr("terminal.prefs.last-good-theme") : "."),
                       .action = invalid->error.line > 0 ? i18n::tr("terminal.prefs.show-file") : i18n::tr("terminal.prefs.show-folder"),
                       .onAction = opener(invalid->error.line > 0 ? m_store.themes().dir() / entry.id / "theme.toml"
                                                                  : m_store.themes().dir() / entry.id)});
      }
    }
    return out;
  }

  std::unique_ptr<Node> PrefsWindow::preview(Renderer& renderer, float s, float width, float height) const {
    const Settings& now = m_store.settings();
    const themes::ThemeSpec theme = themes::resolveTheme(now.theme, m_store.themes());
    const std::string family = gridFont(now, theme);
    const float size = static_cast<float>(now.fontSize) * s;
    const ThemePalette colors = themes::themePalette(theme);
    const bool scene = themes::hasScene(theme);
    const float radius = Style::scaledRadius(Tokens::componentWindowCardRadius, s);
    // The card stands for the main pane: the theme's scene under its tint, or the grid's glass alpha.
    auto box = ui::column({.align = FlexAlign::Stretch,
                           .fill = fixedColorSpec(withAlpha(colors.view, scene ? Tokens::componentTerminalSceneTint
                                                                               : backgroundAlpha(now, theme))),
                           .radius = radius,
                           .border = colorSpecFromRole(ColorRole::Separator),
                           .borderWidth = Style::borderWidth * s,
                           .clipChildren = scene,
                           .width = width,
                           .height = height});
    if (scene) {
      box->setClipRadii(Radii{radius, radius, radius, radius});
      // One still frame: the preview runs no scene clock.
      std::unique_ptr<Node> backdrop;
      const auto& source = std::get<themes::ThemePackage>(theme).backdrop;
      if (const auto* picture = std::get_if<themes::ThemePackage::Picture>(&source)) {
        auto image = std::make_unique<Image>();
        image->setFit(ImageFit::Cover);
        (void)image->setSourceFile(renderer, picture->path, static_cast<int>(std::ceil(std::max(width, height))));
        image->setSize(width, height);
        backdrop = std::move(image);
      } else {
        auto shader = std::make_unique<ShaderSceneNode>();
        shader->setSource(std::get<themes::ThemePackage::Shader>(source).source);
        shader->setColors(colors.view, colors.label1, colors.accent, !isResolvedLightTheme());
        shader->setFrameSize(width, height);
        backdrop = std::move(shader);
      }
      backdrop->setParticipatesInLayout(false);
      backdrop->setZIndex(-1);
      box->addChild(std::move(backdrop));
    }
    box->setPadding(Tokens::spaceP16 * s, Tokens::spaceP24 * s);
    const float meta = Tokens::typeFootnote.size * s;
    const float inner = std::max(0.0F, width - Tokens::spaceP24 * s * 2.0F);
    // A line longer than the card is cut at the text edge, as the terminal cuts it.
    const auto line = [&](std::vector<std::pair<std::string, Color>> runs) {
      auto row = ui::row({.gap = 0.0F, .clipChildren = true, .width = inner});
      for (auto& [text, color] : runs) {
        row->addChild(ui::label({.text = std::move(text),
                                 .fontSize = size,
                                 .fontFamily = family,
                                 .color = fixedColorSpec(color),
                                 .maxLines = 1}));
      }
      box->addChild(std::move(row));
    };
    // The prompt's context line: a band with the path and branch, the last command's result at the end.
    const auto context = [&](std::string result, bool first) {
      const float h = std::round(size * Tokens::typeMono.line / Tokens::typeMono.size);
      auto pill = [&] {
        return ui::row({.align = FlexAlign::Center,
                        .gap = Tokens::spaceP4 * s,
                        .paddingH = Tokens::spaceP8 * s,
                        .fill = fixedColorSpec(lerpColor(colors.view, colors.label1, 0.04F)),
                        .radius = Style::scaledRadius(Tokens::radiusR8, s),
                        .minHeight = h});
      };
      if (!first) {
        box->addChild(ui::box({.height = size * 1.4F}));
      }
      auto row = ui::row({.align = FlexAlign::Center, .minHeight = h});
      auto band = pill();
      band->addChild(ui::label({.text = "~/src/desktop ", .fontSize = size, .fontFamily = family, .color = fixedColorSpec(colors.ansi[4])}));
      band->addChild(ui::label({.text = "main", .fontSize = size, .fontFamily = family, .color = fixedColorSpec(colors.label2)}));
      row->addChild(std::move(band));
      if (!result.empty()) {
        row->addChild(ui::column({.flexGrow = 1.0F}));
        auto tail = pill();
        tail->addChild(ui::label({.text = std::move(result), .fontSize = meta, .color = fixedColorSpec(colors.label2)}));
        row->addChild(std::move(tail));
      }
      box->addChild(std::move(row));
    };
    // The prompt as the shell integration draws it: the brand mark, then the command.
    const auto prompt = [&](std::string command, const Color& ink) {
      auto row = ui::row({.align = FlexAlign::Center, .gap = 0.0F, .clipChildren = true, .width = inner});
      auto mark = std::make_unique<Image>();
      mark->setSize(size, size);
      mark->setForegroundTint(fixedColorSpec(colors.accent));
      (void)mark->setSourceFile(renderer, paths::assetPath("amark.svg").string(), static_cast<int>(std::lround(size)));
      row->addChild(std::move(mark));
      row->addChild(ui::label({.text = " " + std::move(command), .fontSize = size, .fontFamily = family,
                               .color = fixedColorSpec(ink), .maxLines = 1}));
      box->addChild(std::move(row));
    };
    const char* cursor = now.cursor == CursorShape::Bar ? "▏" : now.cursor == CursorShape::Underline ? "▁" : "█";
    context("2.4 s", true);
    prompt("cargo test -p service", colors.label1);
    line({{"   Compiling service v0.4.1 (/src/desktop/service)", colors.label2}});
    line({{"test service::accepts_signed_index ... ", colors.label1}, {"ok", colors.ansi[2]}});
    line({{"warning", colors.ansi[3]}, {": unused import ", colors.label1}, {"`std::io`", colors.ansi[6]}});
    line({{"test service::resumes_partial ... ", colors.label1}, {"FAILED", colors.ansi[1]}});
    context("exit 101 · 0.8 s", false);
    prompt("git log --oneline -2", colors.label1);
    line({{"e1e5790", colors.ansi[3]}, {" Terminal themes show their own colours", colors.label1}});
    line({{"4873f2d", colors.ansi[3]}, {" Terminal theme Import…", colors.label1}});
    context("", false);
    prompt(cursor, colors.accent);

    box->addChild(ui::column({.flexGrow = 1.0F}));
    std::string name = now.theme;
    for (const themes::ThemeChoice& choice : themes::themeChoices(m_store.themes())) {
      if (choice.id == now.theme) {
        name = choice.name;
      }
    }
    const std::string fontName = now.font.empty() ? std::string(Tokens::fontMono).substr(0, std::string(Tokens::fontMono).find(',')) : now.font;
    auto status = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
    const float dot = Tokens::spaceP8 * s;
    status->addChild(ui::column({.fill = fixedColorSpec(colors.accent), .radius = dot / 2.0F, .width = dot, .height = dot}));
    status->addChild(ui::label({.text = name, .fontSize = meta, .fontWeight = FontWeight::SemiBold, .color = fixedColorSpec(colors.label1)}));
    status->addChild(ui::label({.text = "·  " + fontName + " " + std::to_string(now.fontSize) + "  ·  "
                                    + std::string(materialName(now.material)),
                                .fontSize = meta,
                                .fontWeight = FontWeight::Medium,
                                .color = fixedColorSpec(colors.label2),
                                .maxLines = 1,
                                .ellipsize = TextEllipsize::End,
                                .flexGrow = 1.0F}));
    box->addChild(std::move(status));
    return box;
  }

  std::unique_ptr<Node> PrefsWindow::materialTiles(float s, float width) {
    constexpr std::array kMaterials{WindowMaterial::Solid, WindowMaterial::Glass, WindowMaterial::GlassSidebar,
                                    WindowMaterial::GlassContent};
    const float gap = Tokens::spaceP12 * s;
    const float tileW = std::floor((width - gap) / 2.0F);
    const float tileH = std::round(tileW * Tokens::componentTerminalWindowTileAspect);
    const float inset = Tokens::spaceP8 * s;
    const WindowMaterial current = m_store.settings().material;
    const Color& ground = colorForRole(ColorRole::SolidThin);
    const auto wall = [&](ColorRole role) { return lerpColor(colorForRole(role), ground, 0.35F); };
    const std::array<GradientStop, 4> wallpaper{GradientStop{0.0F, wall(ColorRole::TermBlue)},
                                                GradientStop{0.45F, wall(ColorRole::TermMagenta)},
                                                GradientStop{0.75F, wall(ColorRole::TermYellow)},
                                                GradientStop{1.0F, wall(ColorRole::TermCyan)}};
    const float tint = Style::glassMaterial(glass::Kind::Sheet).tint;
    const float r = Style::scaledRadiusSm(s);
    const float bar = std::max(2.0F, std::round(Tokens::spaceP4 * s * 0.75F));
    const auto stroke = [&](float w, float alpha) {
      return ui::column({.fill = colorSpecFromRole(ColorRole::Label3, alpha), .radius = bar / 2.0F, .width = w, .height = bar});
    };
    auto grid = ui::column({.gap = gap, .width = width});
    std::unique_ptr<Flex> row;
    for (const WindowMaterial material : kMaterials) {
      if (!row) {
        row = ui::row({.gap = gap, .width = width});
      }
      const std::string name = materialName(material);
      const bool on = material == current;
      const float innerW = tileW - inset * 2.0F;
      const float sideW = std::round(innerW * Tokens::componentTerminalWindowTileSidebar);
      const float pad = Tokens::spaceP4 * s;
      auto window = ui::row({.width = innerW, .height = tileH - inset * 2.0F});
      auto side = ui::column({.align = FlexAlign::Start,
                              .gap = pad,
                              .padding = pad,
                              .fill = colorSpecFromRole(ColorRole::SolidThin, glassSidebar(material) ? tint : 1.0F),
                              .fillHeight = true,
                              .width = sideW});
      side->setRadii(Radii{r, 0.0F, 0.0F, r});
      side->addChild(stroke(sideW - pad * 2.0F, 1.0F));
      side->addChild(stroke((sideW - pad * 2.0F) * 0.6F, 0.6F));
      auto main = ui::column({.align = FlexAlign::Start,
                              .gap = pad,
                              .padding = pad,
                              .fill = colorSpecFromRole(ColorRole::SolidRegular, glassContent(material) ? tint : 1.0F),
                              .fillHeight = true,
                              .flexGrow = 1.0F});
      main->setRadii(Radii{0.0F, r, r, 0.0F});
      const float mainW = innerW - sideW - pad * 2.0F;
      main->addChild(stroke(mainW * 0.7F, 1.0F));
      main->addChild(stroke(mainW * 0.45F, 0.6F));
      window->addChild(std::move(side));
      window->addChild(std::move(main));
      auto swatch = ui::column({.align = FlexAlign::Start,
                                .padding = inset,
                                .radius = Style::scaledRadiusSm(s),
                                .width = tileW,
                                .height = tileH},
                               std::move(window));
      swatch->setFillGradient(GradientDirection::Horizontal, wallpaper);
      row->addChild(PrefsInspector::tile(std::move(swatch), name, on, s, tileW, tileH, true,
                         [this, material](const InputArea::PointerData&) {
                           change([material](Settings& x) { x.material = material; });
                         }));
      if (row->children().size() == 2) {
        grid->addChild(std::move(row));
      }
    }
    return grid;
  }

  std::unique_ptr<Node> PrefsWindow::themeTiles(float s, float width) {
    const std::vector<themes::ThemeChoice> choices = themes::themeChoices(m_store.themes());
    const std::size_t kPerRow = width / s >= Tokens::componentPrefsColumnWide - Tokens::spaceP32 ? 4 : 3;
    const float gap = Tokens::spaceP8 * s;
    const float tileW = std::floor((width - gap * static_cast<float>(kPerRow - 1)) / static_cast<float>(kPerRow));
    const float tileH = std::round(tileW * Tokens::componentTerminalThemeTileAspect);
    const std::string& current = m_store.settings().theme;
    auto grid = ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP12 * s, .width = width});
    std::unique_ptr<Flex> row;
    for (std::size_t i = 0; i < choices.size(); ++i) {
      if (i % kPerRow == 0) {
        if (row) {
          grid->addChild(std::move(row));
        }
        row = ui::row({.gap = gap, .width = width});
      }
      const themes::ThemeChoice& choice = choices[i];
      const ThemePalette colors = themes::themePalette(choice.spec);
      auto swatch = ui::column({.align = FlexAlign::Start,
                                .gap = Tokens::spaceP2 * s,
                                .padding = Tokens::spaceP8 * s,
                                .fill = fixedColorSpec(colors.view),
                                .radius = Style::scaledRadiusSm(s),
                                .width = tileW,
                                .height = tileH});
      auto prompt = ui::row({.gap = 0.0F});
      for (const auto& [text, color] : {std::pair{"❯ ", colors.accent}, std::pair{"ls", colors.label1}}) {
        prompt->addChild(ui::label({.text = text,
                                    .fontSize = Tokens::typeFootnote.size * s,
                                    .fontFamily = std::string(Tokens::fontMono),
                                    .color = fixedColorSpec(color)}));
      }
      swatch->addChild(std::move(prompt));
      auto range = ui::row({.gap = Tokens::spaceP2 * s});
      for (int i = 1; i <= 6; ++i) {
        range->addChild(ui::column({.fill = fixedColorSpec(colors.ansi[i]),
                                    .radius = Tokens::spaceP4 * s,
                                    .width = Tokens::spaceP8 * s,
                                    .height = Tokens::spaceP8 * s}));
      }
      swatch->addChild(std::move(range));
      row->addChild(PrefsInspector::tile(std::move(swatch), choice.name, choice.id == current, s, tileW, tileH, false,
                         [this, id = choice.id](const InputArea::PointerData&) {
                           change([id](Settings& x) { x.theme = id; });
                         }));
    }
    if (choices.size() % kPerRow == 0) {
      grid->addChild(std::move(row));
      row = ui::row({.gap = gap, .width = width});
    }
    row->addChild(PrefsInspector::addTile(i18n::tr("terminal.prefs.add-theme"), s, tileW, tileH, [this](const InputArea::PointerData& at) {
      enum : std::int32_t { kCreate = 1, kImport, kFolder };
      m_window.openContextMenu({{.id = kCreate, .label = i18n::tr("terminal.prefs.create-with-claude"), .glyph = "robot"},
                                {.id = kImport, .label = i18n::tr("terminal.prefs.import"), .glyph = "file-import"},
                                {.id = kFolder, .label = i18n::tr("terminal.prefs.open-themes-folder"), .glyph = "folder"}},
                               at.sceneX, at.sceneY, [this](std::int32_t item) {
                                 const auto& action = item == kCreate   ? m_actions.createWithAgent
                                                      : item == kImport ? m_actions.importPackage
                                                                        : m_actions.openFolder;
                                 if (action) {
                                   action();
                                 }
                               }, AppWindow::ContextMenuOrigin::Button);
    }));
    grid->addChild(std::move(row));

    // The selection ring is one node over the grid, so a new pick moves it from the old tile (P1 lens travel).
    const auto at = std::ranges::find(choices, current, &themes::ThemeChoice::id);
    std::optional<std::size_t> selected;
    if (at != choices.end()) {
      selected = static_cast<std::size_t>(at - choices.begin());
    }
    return m_inspector.withSelectionRing(std::move(grid),
                                         {.width = width,
                                          .tileW = tileW,
                                          .tileH = tileH,
                                          .perRow = kPerRow,
                                          .rows = (choices.size() + kPerRow) / kPerRow, // the Add theme tile included
                                          .gap = gap,
                                          .rowGap = Tokens::spaceP12 * s},
                                         selected, s);
  }

} // namespace term
