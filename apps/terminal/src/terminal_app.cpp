#include "terminal_app.h"
#include "theme_cli.h"
#include "protocols/async_file_writer.h"
#include "protocols/uri.h"
#include "app_launch.h"
#include "i18n/i18n.h"

#include "agent_host.h"
#include "holder_client.h"
#include "kitty_images.h"
#include "app/app_notifier.h"
#include "terminal_control.h"
#include "terminal_window.h"

#include "core/log.h"
#include "tokens/sidebar.h"

#include <gio/gio.h>

#include <algorithm>
#include <filesystem>
#include <memory>
#include <set>
#include <utility>

namespace term {

  namespace {
    constexpr Logger kLog("terminal");
  } // namespace

  TerminalApp::TerminalApp()
      : DeskApp({.id = kAppId,
                 .name = "Terminal",
                 .sharedGl = false,
                 .updateManifest = "https://github.com/Andromeda-Desktop/desktop/releases/latest/download/"
                                   "Andromeda-Terminal-macos-arm64.json"}),
        m_settings(m_dirs),
        m_workspaces({.changed = [this] { workspacesChanged(); },
                      .disconnected = [this] { m_windowWorkspaces.disconnected(); },
                      .reconnected = [this](const std::set<std::uint64_t>& ids) { m_windowWorkspaces.reconnected(ids); }}),
        m_windowWorkspaces({.put = [this](const std::string& name, const std::string& root) {
                              return m_workspaces.put({.name = name, .root = root}, [this](std::uint32_t req, std::optional<std::uint64_t> id) {
                                if (!id) {
                                  m_windowWorkspaces.lost(req);
                                  return;
                                }
                                m_windowWorkspaces.answered(req, *id);
                                workspacesChanged();
                              });
                            },
                            .setSession = [this](std::uint64_t held, std::uint64_t id) { m_workspaces.setSession(held, id); },
                            .close = [this](std::uint64_t id) { m_workspaces.close(id); }}) {
    i18n::Service::instance().addDomain("terminal", ANDROMEDA_TRANSLATIONS_DIR);
    KittyImages::installPngDecoder();
  }

  agent::Host& TerminalApp::agentHost(agent::Kind kind) {
    std::unique_ptr<agent::Host>& host = m_agents.at(static_cast<std::size_t>(kind));
    if (host == nullptr) {
      host = std::make_unique<agent::Host>(kind, [this](std::uint64_t key) {
        for (auto& [window, terminal] : m_windows) {
          terminal->agentChanged(key);
        }
      });
    }
    return *host;
  }

  TerminalApp::~TerminalApp() {
    loop().removeSource(&m_workspaces);
    loop().removeSource(&m_dirs);
  }

  void TerminalApp::startup() {
    // The header's sidebar button; the keyboard path is Action::ToggleSidebar, which the user can rebind.
    commands().add({.id = "view.toggle-sidebar", .label = i18n::tr("terminal.app.show-sidebar"), .group = "View",
                    .enabled = [this] { return activeWindow() != nullptr; },
                    .run = [this] {
                      if (AppWindow* window = activeWindow(); window != nullptr) {
                        window->toggleSidebar();
                      }
                    }});
    loop().addSource(&m_thumbnails);
    m_thumbnails.keepReleasedUntil(loop().renderContext().idleCacheExpiry());
    loop().addSource(&m_dirs);
    loop().addSource(&m_workspaces);
    m_workspaces.connect();
    if (bus() == nullptr) {
      exportControl(nullptr);
    }
  }

  void TerminalApp::exportObjects(SessionBus& bus) { exportControl(&bus); }

  void TerminalApp::gpuLost() { m_thumbnails.abandonGpuResources(); }

  AppWindow& TerminalApp::createWindow() {
    AppWindow& window = addWindow({.appId = info().id, .title = info().name, .width = 820, .height = 520, .sidebarWidth = Tokens::componentSidebarWidth, .material = appMaterial(m_settings.settings().material), .contentCard = true, .sidebarToggle = true, .stripInset = -4.0F});
    if (m_notifier == nullptr) {
      m_notifier = std::make_unique<AppNotifier>(*this);
    }
    if (m_fileActions == nullptr) {
      m_fileActions = std::make_unique<FileActions>(bus());
    }
    // Before the window's sessions open: each one joins the window's workspace.
    m_windowWorkspaces.opened(&window, std::exchange(m_nextWorkspace, std::nullopt));
    m_windows[&window] = std::make_unique<TerminalWindow>(loop(), window, *m_notifier, [this](agent::Kind kind) -> agent::Host& { return agentHost(kind); }, m_thumbnails, m_settings, std::exchange(m_nextOrigins, std::vector<WindowOrigin>{NewShell{}}),
                                                          [this, &window](LayoutSave save) {
                                                            if (save == LayoutSave::Unsaved) m_saved.killed(&window);
                                                            closeWindow(window);
                                                          },
                                                          [this](LayoutSave save) { sessionsChanged(save); },
                                                          [this](const std::string& token, std::vector<WindowOrigin> origins) {
                                                            m_nextOrigins = std::move(origins);
                                                            openWindow(token);
                                                          },
                                                          [this](const std::string& token) { openPreferences(token); },
                                                          [this, &window](const std::string& suggested, auto picked) {
                                                            chooseSaveFile(window, suggested, std::move(picked));
                                                          },
                                                          [this, &window](std::uint64_t heldId, const std::string& dir) {
                                                            m_windowWorkspaces.sessionStarted(&window, heldId, dir);
                                                          });
    m_windows[&window]->setWindows([this] {
      std::vector<TerminalWindow*> out;
      for (const auto& [app, terminal] : m_windows) {
        out.push_back(terminal.get());
      }
      std::ranges::sort(out, {}, &TerminalWindow::windowId);
      return out;
    });
    m_windows[&window]->setUnheld(
        [this, &window] { return workspace_bar::unheldIn(m_workspaces.workspaces(), m_windowWorkspaces.workspaceOf(&window)); });
    m_windows[&window]->setWorkspaceBar(
        [this, &window] {
          return workspace_bar::barFor(m_workspaces.workspaces(), barWindows(), m_windows.at(&window)->windowId());
        },
        [this, &window](std::uint64_t id) {
          for (const auto& [app, terminal] : m_windows) {
            if (terminal->windowId() == id && app != &window) app->activate(window.activationToken());
          }
        },
        [this, &window] { addWorkspace(window); });
    if (auto name = std::exchange(m_nextName, std::nullopt)) m_windows[&window]->renameWindow(std::move(*name));
    m_windows[&window]->setNameChanged([this] { workspacesChanged(); });
    m_windows[&window]->setLayoutChanged([this] { saveLayouts(); });
    m_windows[&window]->setClosedStack([this](ClosedItem item) { pushClosed(std::move(item)); },
                                       [this, &window] { return reopenClosed(window); }, [this] { return !m_closed.empty(); });
    workspacesChanged(); // the other windows' bars gain this one
    m_windows[&window]->setZoomStore(state().get("/terminal/zoom", 0),
                                     [this](int steps) { state().set("/terminal/zoom", steps); });
    m_windows[&window]->setFileActions(m_fileActions.get());
    m_windows[&window]->setFolderHistory(
        [this] { return state().get("/terminal/folders", std::vector<std::string>{}); },
        [this](const std::string& folder) {
          auto folders = state().get("/terminal/folders", std::vector<std::string>{});
          if (!folders.empty() && folders.front() == folder) {
            return;
          }
          std::erase(folders, folder);
          folders.insert(folders.begin(), folder);
          folders.resize(std::min<std::size_t>(folders.size(), 300));
          state().set("/terminal/folders", std::move(folders));
        });
    m_windows[&window]->setPaletteRecent(
        [this] { return state().get("/terminal/palette_recent", std::vector<std::string>{}); },
        [this](std::vector<std::string> recent) { state().set("/terminal/palette_recent", std::move(recent)); });
    saveLayouts();
    return window;
  }

  void TerminalApp::windowClosed(AppWindow& window) {
    if (&window == m_prefsWindow) {
      m_prefs.reset();
      m_prefsWindow = nullptr;
    }
    // A window the user closed with its sessions (not a quit, not emptied by moves or closes) can be reopened.
    if (const auto it = m_windows.find(&window); it != m_windows.end() && m_layoutWrites == LayoutWrites::Live) {
      if (SavedWindow saved = it->second->layout(); !saved.sessions.empty()) {
        pushClosed(std::move(saved));
      }
    }
    // The window's shells and its workspace end with it.
    m_windowWorkspaces.closed(&window);
    m_windows.erase(&window);
    workspacesChanged();
    saveLayouts();
  }

  std::vector<workspace_bar::Window> TerminalApp::barWindows() const {
    std::vector<workspace_bar::Window> shown;
    for (const auto& [app, terminal] : m_windows) {
      shown.push_back({.id = terminal->windowId(), .workspace = m_windowWorkspaces.workspaceOf(app), .name = terminal->windowName()});
    }
    std::ranges::sort(shown, {}, &workspace_bar::Window::id);
    return shown;
  }

  void TerminalApp::workspacesChanged() {
    // The holder's workspace name follows its window's name, so the CLI lists what the bar shows.
    const auto shown = barWindows();
    const auto names = workspace_bar::workspaceNames(shown);
    for (std::size_t i = 0; i < shown.size(); ++i) {
      const auto& table = m_workspaces.workspaces().workspaces;
      const auto it = shown[i].workspace ? std::ranges::find(table, *shown[i].workspace, &holder::WorkspaceInfo::id) : table.end();
      if (it != table.end() && it->name != names[i]) {
        holder::WorkspaceInfo renamed = *it;
        renamed.name = names[i];
        (void)m_workspaces.put(renamed, [](std::uint32_t, std::optional<std::uint64_t>) {});
      }
    }
    for (const auto& [window, terminal] : m_windows) terminal->workspacesChanged();
    if (m_control != nullptr) m_control->emitSignal("WorkspacesChanged");
  }

  void TerminalApp::addWorkspace(AppWindow& from) { openWindow(from.activationToken()); }

  void TerminalApp::shutdown() { m_layoutWrites = LayoutWrites::Kept; }

  void TerminalApp::sessionsChanged(LayoutSave save) {
    if (save == LayoutSave::Saved) {
      saveLayouts();
    }
    if (m_control != nullptr) {
      m_control->emitSignal("SessionsChanged");
    }
  }

  void TerminalApp::saveLayouts() {
    if (m_layoutWrites == LayoutWrites::Kept) {
      return;
    }
    std::vector<std::pair<SavedWindows::Window, SavedWindow>> open;
    for (const auto& [window, terminal] : m_windows) {
      open.emplace_back(window, terminal->layout());
    }
    state().set("/terminal/windows", toJson(m_saved.save(open)));
    nlohmann::json names = nlohmann::json::object();
    for (const auto& [window, terminal] : m_windows) {
      if (const auto id = m_windowWorkspaces.workspaceOf(window); id && terminal->userName()) {
        names[std::to_string(*id)] = *terminal->userName();
      }
    }
    state().set("/terminal/window_names", std::move(names));
  }

  std::vector<SavedWindow> TerminalApp::restorable() {
    if (!m_settings.settings().restoreSessions) return {};
    return windowsFromJson(state().get("/terminal/windows", nlohmann::json::array()));
  }

  void TerminalApp::keepSavedWindows() {
    if (m_windows.empty()) m_saved.wait(restorable());
  }

  void TerminalApp::windowSurfaceLost(AppWindow& window) {
    if (auto it = m_windows.find(&window); it != m_windows.end()) {
      it->second->surfaceLost();
    }
  }

  void TerminalApp::openPath(const std::filesystem::path& path) {
    GError* error = nullptr;
    const std::string uri = uri::fileUri(path.string());
    const auto mint = [this](const std::string& appId) {
      return m_prefsWindow != nullptr ? m_prefsWindow->activationToken(appId) : std::string{};
    };
    if (!app_launch::openUri(uri, mint, &error)) {
      kLog.warn("open {}: {}", uri, error != nullptr ? error->message : "?");
      g_clear_error(&error);
    }
  }

  // One Preferences window per app: a second Ctrl+, raises it.
  void TerminalApp::chooseSaveFile(AppWindow& window, const std::string& suggested,
                                   std::function<void(std::optional<std::filesystem::path>)> picked) {
    if (m_chooser == nullptr) {
      m_chooser = std::make_unique<desk::FileChooser>(bus());
    }
    window.exportHandle([this, suggested, picked = std::move(picked)](const std::string& parent) {
      m_chooser->saveFile(parent, i18n::tr("terminal.app.save-scrollback"), suggested, picked);
    });
  }

  void TerminalApp::openPreferences(const std::string& activationToken) {
    if (m_prefsWindow == nullptr) {
      m_prefsWindow = &addWindow({.appId = info().id, .title = i18n::tr("terminal.app.preferences"), .stateKey = "preferences", .width = 760,
                                  .height = 560, .minWidth = 560, .minHeight = 400});
      m_prefs = std::make_unique<PrefsWindow>(
          *m_prefsWindow, m_settings,
          PrefsWindow::ThemeActions{
              .createWithAgent =
                  [this] {
                    // The instructions are Claude's project memory in the themes folder, so the user writes the first
                    // message: what theme to make. The agent starts once they are on disk; the app outlives the loop
                    // that runs the done.
                    andromeda::writeFileAsync(
                        m_settings.themes().dir() / "CLAUDE.md", themeAgentPrompt(), {},
                        [this, token = m_prefsWindow->activationToken()](bool) {
                          m_nextOrigins = {NewAgent{.kind = agent::Kind::Claude, .cwd = m_settings.themes().dir().string()}};
                          openWindow(token);
                        }
                    );
                  },
              .openFolder =
                  [this] {
                    std::error_code ec;
                    std::filesystem::create_directories(m_settings.themes().dir(), ec);
                    openPath(m_settings.themes().dir());
                  },
              .importPackage =
                  [this] {
                    if (m_chooser == nullptr) {
                      m_chooser = std::make_unique<desk::FileChooser>(bus());
                    }
                    m_prefsWindow->exportHandle([this](const std::string& parent) {
                      if (m_prefs == nullptr) {
                        return;
                      }
                      m_chooser->chooseFolder(parent, i18n::tr("terminal.app.import-theme"), [this](std::optional<std::filesystem::path> folder) {
                        if (folder && m_prefs != nullptr) {
                          m_prefs->importTheme(*folder);
                        }
                      });
                    });
                  },
              .openPath = [this](const std::filesystem::path& path) { openPath(path); }});
      if (!m_prefsWindow->open()) {
        return;
      }
    }
    m_prefsWindow->activate(activationToken);
  }

  void TerminalApp::open(const std::vector<std::string>& uris, const std::string& activationToken) {
    bool opened = false;
    for (const std::string& uri : uris) {
      std::error_code ec;
      const std::string path = pathFromFileUri(uri);
      if (!std::filesystem::is_directory(path, ec)) {
        continue;
      }
      m_nextOrigins = {NewShell{path}};
      keepSavedWindows();
      AppWindow& window = createWindow();
      if (window.open()) {
        window.activate(activationToken);
        opened = true;
      }
    }
    if (!opened) {
      activate(activationToken);
    }
  }

  void TerminalApp::action(const std::string& name, const std::vector<std::string>& parameter,
                           const std::string& activationToken) {
    if (name == "new-window") {
      openWindow(activationToken);
      return;
    }
    if (name != "exec" || parameter.size() < 2) {
      DeskApp::action(name, parameter, activationToken);
      return;
    }
    m_nextOrigins = {NewShell{.cwd = parameter.front(), .argv = {parameter.begin() + 1, parameter.end()}}};
    keepSavedWindows();
    if (AppWindow& window = createWindow(); window.open()) {
      window.activate(activationToken);
    }
  }

  void TerminalApp::pushClosed(ClosedItem item) {
    constexpr std::size_t kKept = 10;
    m_closed.push_front(std::move(item));
    if (m_closed.size() > kKept) {
      m_closed.pop_back();
    }
  }

  bool TerminalApp::reopenClosed(AppWindow& from) {
    if (m_closed.empty()) {
      return false;
    }
    ClosedItem item = std::move(m_closed.front());
    m_closed.pop_front();
    if (auto* saved = std::get_if<SavedWindow>(&item)) {
      m_nextOrigins.clear();
      AppWindow& window = createWindow();
      m_windows.at(&window)->restore(*saved);
      if (window.open()) {
        window.activate(from.activationToken());
      }
      return true;
    }
    const auto& closed = std::get<ClosedSession>(item);
    // Its own window when still open, else the window that asked.
    AppWindow* into = &from;
    for (const auto& [app, terminal] : m_windows) {
      if (terminal->windowId() == closed.window) into = app;
    }
    const std::uint64_t id = m_windows.at(into)->reopenSession(closed);
    for (ClosedItem& other : m_closed) {
      renameClosed(other, closed.id, id);
    }
    if (into != &from) into->activate(from.activationToken());
    return true;
  }

  void TerminalApp::openWindow(const std::string& activationToken) {
    keepSavedWindows();
    AppWindow& window = createWindow();
    if (window.open()) {
      window.activate(activationToken);
    }
  }

  // Each launch opens a window, as in other terminals; the dock raises a running window without a launch.
  void TerminalApp::activate(const std::string& activationToken) {
    if (!windows().empty()) {
      openWindow(activationToken);
      return;
    }
    bool reattached = false;
    // Sessions left running come back in a window per workspace they had (0: none, one window for those).
    std::map<std::uint64_t, std::vector<WindowOrigin>> groups;
    if (const std::vector<std::uint64_t> orphans = holder::listOrphans(); !orphans.empty()) {
      const holder::Workspaces& table = m_workspaces.awaitTable();
      for (const std::uint64_t id : orphans) {
        const auto it = std::ranges::find(table.sessions, id, &holder::SessionInfo::id);
        groups[it != table.sessions.end() ? it->workspace : 0].emplace_back(
            Reattach{it != table.sessions.end() ? *it : holder::SessionInfo{.id = id}}
        );
      }
    }
    // The live shells are what was saved: with some, nothing else is restored.
    m_saved.wait(groups.empty() ? restorable() : std::vector<SavedWindow>{});
    const nlohmann::json names = state().get("/terminal/window_names", nlohmann::json::object());
    for (auto& [workspace, origins] : groups) {
      m_nextOrigins = std::move(origins);
      if (workspace != 0) m_nextWorkspace = workspace;
      // A renamed window keeps its name across an app restart while its shells live on.
      if (const nlohmann::json name = names.value(std::to_string(workspace), nlohmann::json()); workspace != 0 && name.is_string()) {
        m_nextName = name.get<std::string>();
      }
      AppWindow& window = createWindow();
      if (window.open()) {
        window.activate(activationToken);
        reattached = true;
      }
    }
    // Each window that is not open yet still waits, so the saves meanwhile keep it.
    while (const auto saved = m_saved.next()) {
      m_nextOrigins.clear();
      AppWindow& window = createWindow();
      m_windows.at(&window)->restore(*saved);
      if (window.open()) {
        window.activate(activationToken);
        reattached = true;
      }
    }
    if (!reattached) {
      DeskApp::activate(activationToken);
    }
  }

} // namespace term
