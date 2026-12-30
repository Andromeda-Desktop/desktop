#include "player_app.h"
#include "clock_text.h"
#include "cover_art.h"
#include "cut_panel.h"
#include "library_search.h"
#include "library_sidebar.h"
#include "per_file_state.h"
#include "track_names.h"
#include "track_panel.h"

#include "app/file_chooser.h"
#include "protocols/uri.h"
#include "stage.h"
#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/files/media_info.h"
#include "core/input/key_modifiers.h"
#include "core/input/key_symbols.h"
#include "core/log.h"
#include "core/sys/sys.h"
#include "i18n/i18n.h"
#if !defined(__APPLE__)
#include "idle-inhibit-unstable-v1-client-protocol.h"
#include "mpris_server.h"
#include "wayland/dsk_surface_client.h"
#include "wayland/surface.h"
#include <wayland-client-core.h>
#include "wayland/wayland_connection.h"
#endif
#include "music_library.h"
#include "now_playing_page.h"
#include "render/backend/render_backend.h"
#include "render/core/texture_manager.h"
#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/slider.h"
#include "ui/controls/status_row.h"
#include "ui/controls/progress_bar.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "tokens/empty.h"
#include "tokens/player.h"
#include "tokens/sidebar.h"
#if defined(__APPLE__)
#include "media_session_macos.h"
#include "video_surface_macos.h"
#else
#include "video_surface.h"
#include "wayland/toplevel_surface.h"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <iterator>
#include <limits>
#include <random>
#include <utility>
#include <glib.h>
#include "core/input/input_codes.h"
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {
  constexpr Logger kLog("player");
  constexpr std::uint32_t kDoubleClickMs = 400;
  constexpr auto kToastTime = std::chrono::seconds(5);
  constexpr auto kToastTimeToAct = std::chrono::seconds(10);
  constexpr double kResumeMinimum = 10.0; // seconds in before a position is worth keeping
  // Audio up to this long is a song and starts from its beginning; a talk, a book or a mix goes on where it was left.
  constexpr double kSongLongest = 20.0 * 60.0;
  constexpr std::int64_t kSaveEvery = 5;  // seconds of playback between saves
  constexpr std::size_t kMostClips = 60;  // frames kept for the Up next strip, 230 KB each
  constexpr int kFrameSecond = 5;         // where the strip's frame comes from when a length is unknown
  constexpr float kQueueWidth = 288.0F;
  constexpr float kQueueBeside = 620.0F; // the least width that holds a page and Up next
  constexpr auto kLoadHold = std::chrono::milliseconds(300);

  std::string pathFromUri(const std::string& uri) {
    if (uri.starts_with("file://")) {
      return uri::pathFromFileUri(uri).value_or(uri);
    }
    return uri;
  }

  // The content: fills what the window gives it and places its children on every layout pass, so the video pane and
  // the controls follow an interactive resize, which only relayouts the scene.
  std::vector<std::string> decodeDocuments(std::span<const std::string> uris) {
    std::vector<std::string> paths;
    paths.reserve(uris.size());
    for (const auto& item : uris) {
      if (paths.emplace_back(pathFromUri(item)).empty()) {
        return {};
      }
    }
    return paths;
  }
} // namespace

PlayerApp::PlayerApp(ResolveOpen resolveOpen)
    : DeskApp({.id = kAppId,
               .name = "Player",
               .updateManifest = "https://github.com/Andromeda-Desktop/desktop/releases/latest/download/"
                                 "Andromeda-Player-macos-arm64.json"}),
      m_resolveOpen(std::move(resolveOpen)) {
  acceptDocumentOpens([this](const auto& uris) { return openSelection(uris, {}); });
  i18n::Service::instance().addDomain("player", ANDROMEDA_TRANSLATIONS_DIR);
}

PlayerApp::~PlayerApp() {
  m_openLifetime.reset();
  m_request.reset();
  m_deadline.stop();
  // Each video must go before its host window.
  for (auto& view : m_sessions) {
    view->releaseInhibitor();
    view->m_session.detach();
    view->m_session.clearVideo();
  }
  destroyWindows();
}

PlayerWindow::PlayerWindow(PlayerApp& app) : m_app(app) {
  m_session.attach(app.loop().pollLoop(), [this](bool seeked) { onPlayerChanged(seeked); });
}

PlayerWindow& PlayerApp::addSession() {
  return *m_sessions.emplace_back(std::make_unique<PlayerWindow>(*this));
}

PlayerWindow* PlayerApp::owner(AppWindow* window) const {
  if (window != nullptr) {
    for (const auto& view : m_sessions) {
      if (view->m_window == window || view->m_pip == window || view->m_mini == window) {
        return view.get();
      }
    }
  }
  return nullptr;
}

PlayerWindow& PlayerApp::focused() const {
  auto* target = owner(activeWindow());
  return target != nullptr ? *target : *m_selected;
}

void PlayerApp::select(PlayerWindow& target) {
  m_deferredSelect = nullptr;
  if (m_request) {
    cancelOpen();
  }
  m_selected = &target;
#if defined(__APPLE__)
  if (m_media != nullptr) {
    m_media->select(target.mpv());
  }
#else
  if (m_mpris != nullptr) {
    m_mpris->select(target.mpv());
  }
#endif
}

#if defined(__APPLE__)
void PlayerApp::syncDisplayAwake() {
  if (m_media != nullptr) {
    m_media->setKeepDisplayAwake(std::ranges::any_of(m_sessions, [](const auto& session) { return session->m_keepAwake; }));
  }
}
#endif

void PlayerApp::playbackStarted(PlayerWindow& started) {
  if (&started != m_selected) {
    if (m_request) {
      m_deferredSelect = &started;
    } else {
      select(started);
    }
  }
  for (const auto& session : m_sessions) {
    if (session.get() == &started || session->m_pendingOpen || session->m_keepPlaying) {
      continue;
    }
    if (const auto& s = session->mpv().state(); !s.paused && !s.idle && !s.eof) {
      session->mpv().setPaused(true);
    }
  }
}

void PlayerApp::shutdown() {
  cancelOpen();
  for (const auto& view : m_sessions) {
    view->saveResume();
    view->saveQueue(true);
  }
  m_watchedStore->flush();
}

void PlayerApp::activate(const std::string& activationToken) {
  m_selected->restoreQueue();
  if (m_selected->m_mini != nullptr) { // asked for by name it is the player, not the small window on top of it
    if (m_selected->m_window != nullptr) {
      m_selected->m_window->activate(activationToken);
    } else {
      m_selected->leaveMini(activationToken);
    }
    return;
  }
  DeskApp::activate(activationToken);
}

AppWindow& PlayerApp::createWindow() {
  return m_selected->createWindow();
}

void PlayerApp::windowClosed(AppWindow& window) {
  auto* view = owner(&window);
  if (view == nullptr) {
    return;
  }
  if (view == m_preparing) {
    m_preparing = nullptr;
    cancelOpen();
  } else if (!view->m_pendingOpen) {
    cancelOpen();
  }
  view->windowClosed(window);
  if (view->anyWindow() != nullptr || m_sessions.size() == 1) {
    return;
  }
  if (m_selected == view) {
    const auto candidate = [view](const auto& session) {
      return session.get() != view && !session->m_pendingOpen && session->anyWindow() != nullptr;
    };
    auto it = std::ranges::find_if(m_sessions, [&candidate](const auto& session) {
      const auto& s = session->mpv().state();
      return candidate(session) && !s.paused && !s.idle && !s.eof;
    });
    if (it == m_sessions.end()) {
      it = std::ranges::find_if(m_sessions, candidate);
    }
    // If every host is closing, keep the selected engine alive until MPRIS is torn down.
    if (it == m_sessions.end()) {
      return;
    }
    select(**it);
  }
  if (m_deferredSelect == view) {
    m_deferredSelect = nullptr;
  }
  std::erase_if(m_sessions, [view](const auto& session) { return session.get() == view; });
}

void PlayerApp::windowSurfaceLost(AppWindow& window) {
  cancelOpen();
  if (auto* view = owner(&window)) {
    view->windowSurfaceLost(window);
  }
}

void PlayerApp::startup() {
  commands().setGroupTitle("Playback", i18n::tr("player.menu.playback"));
  loop().addSource(&m_watcher);
  m_settings.emplace("player", m_watcher, parsePlayerSettings, writePlayerSettings);
  adoptPlayerState(*m_settings, state());
  m_settingsEdited = m_settings->edited().connect([this](const PlayerSettings& before) {
    if (before == m_settings->settings()) {
      return;
    }
    for (const auto& view : m_sessions) {
      view->applySubtitleStyle();
      if (view->m_window != nullptr) {
        view->m_window->refreshPopover();
      }
    }
  });
  m_queueStore = std::make_unique<StateStore>(state().path().parent_path() / "queue.json");
  m_selected = &addSession();
#if defined(__APPLE__)
  m_media = std::make_unique<MediaSessionMacos>(m_selected->mpv());
#else
  if (bus() != nullptr) {
    m_mpris = MprisServer::tryCreate(
        *bus(), m_selected->mpv(),
        MprisServer::Actions{
            .raise = [this] {
              if (m_selected->m_window == nullptr && m_selected->m_mini != nullptr) {
                m_selected->leaveMini();
                return;
              }
              if (auto* window = m_selected->m_window) {
                window->activate(window->activationToken());
              }
            },
            .present = [this](const std::string& token) {
              if (quitting()) {
                return;
              }
              // The playing surface is PiP while it hosts video. Fall back
              // only to this session's main window if PiP is not yet presented.
              auto* host = m_selected->anyWindow();
              auto* main = m_selected->m_window;
              const auto live = [](AppWindow* window) {
                return window != nullptr && window->isOpen() && window->surface()->hasPresented();
              };
              if (live(host)) {
                host->activate(token);
              } else if (host != main && live(main)) {
                main->activate(token);
              }
            },
            .quit = [this] { quit(0); },
            .openUri = [this](const std::string& uri) {
              cancelOpen();
              m_selected->play(std::array{pathFromUri(uri)});
            },
            .nowPlaying = [this]() -> const NowPlaying& { return m_selected->nowPlaying(); },
            .shuffle = [this](bool on) { m_selected->toggleShuffle(on); },
        }
    );
  }
#endif
  const char* music = g_get_user_special_dir(G_USER_DIRECTORY_MUSIC);
  const std::filesystem::path root = music != nullptr ? music : std::filesystem::path(g_get_home_dir()) / "Music";
  m_library = std::make_unique<MusicLibrary>(root, std::filesystem::path(g_get_user_cache_dir()) / "andromeda/player/library.json");
  m_musicWatch.emplace(m_watcher, [this] { scanLibrary(); }, [this] { return m_library->scanning(); });
  m_musicWatch->start(root);
  startVideos();
  startLibrary();
  const auto available = [this] { return !focused().m_pendingOpen; };
  // While a video is cut, its keys are for the pieces.
  const auto ready = [this] { return focused().ready(); };
  // The plain arrows and letters belong to a library page while it is shown; the alternates work there too.
  commands().add({.id = "player.play-pause", .label = i18n::tr("player.commands.player-play-pause"), .group = "Playback",
                  .shortcut = KeyChord{.sym = XKB_KEY_space, .modifiers = 0}, .enabled = ready,
                  .run = [this] { focused().mpv().togglePause(); }});
  commands().add({.id = "player.forward", .label = i18n::tr("player.commands.player-forward"), .group = "Playback",
                  .shortcut = KeyChord{.sym = XKB_KEY_Right, .modifiers = 0}, .enabled = ready,
                  .run = [this] { focused().mpv().seekBy(10.0); },
                  .alternate = KeyChord{.sym = XKB_KEY_Right, .modifiers = KeyMod::Ctrl}});
  // mpv volume-max is 130; the level is saved across launches (onPlayerChanged).
  commands().add({.id = "player.volume-up", .label = i18n::tr("player.commands.player-volume-up"), .group = "Playback",
                  .shortcut = KeyChord{.sym = XKB_KEY_Up, .modifiers = 0}, .enabled = available,
                  .run = [this] { focused().mpv().setVolume(std::min(130.0, focused().mpv().state().volume + 5.0)); },
                  .alternate = KeyChord{.sym = XKB_KEY_Up, .modifiers = KeyMod::Ctrl}});
  commands().add({.id = "player.volume-down", .label = i18n::tr("player.commands.player-volume-down"), .group = "Playback",
                  .shortcut = KeyChord{.sym = XKB_KEY_Down, .modifiers = 0}, .enabled = available,
                  .run = [this] { focused().mpv().setVolume(std::max(0.0, focused().mpv().state().volume - 5.0)); },
                  .alternate = KeyChord{.sym = XKB_KEY_Down, .modifiers = KeyMod::Ctrl}});
  commands().add({.id = "player.back", .label = i18n::tr("player.commands.player-back"), .group = "Playback",
                  .shortcut = KeyChord{.sym = XKB_KEY_Left, .modifiers = 0}, .enabled = ready,
                  .run = [this] { focused().mpv().seekBy(-10.0); },
                  .alternate = KeyChord{.sym = XKB_KEY_Left, .modifiers = KeyMod::Ctrl}});
  commands().add({.id = "go.back", .label = i18n::tr("player.commands.go-back"), .group = "Go",
                  .shortcut = KeyChord{.sym = XKB_KEY_Left, .modifiers = KeyMod::Alt},
                  .enabled = [this] { return focused().canGoBack(); },
                  .run = [this] { focused().libraryBack(); }});
  commands().add({.id = "go.forward", .label = i18n::tr("player.commands.go-forward"), .group = "Go",
                  .shortcut = KeyChord{.sym = XKB_KEY_Right, .modifiers = KeyMod::Alt},
                  .enabled = [this] { return focused().canGoForward(); }, .run = [this] { focused().libraryForward(); }});
  commands().add({.id = "file.open", .label = i18n::tr("player.commands.file-open"), .group = "File",
                  .shortcut = KeyChord{.sym = XKB_KEY_o, .modifiers = KeyMod::Ctrl},
                  .enabled = [this] { return focused().m_window != nullptr && focused().ready(); },
                  .run = [this] { focused().chooseFiles(); }});
  commands().add({.id = "edit.find", .label = i18n::tr("player.commands.edit-find"), .group = "Edit",
                  .shortcut = KeyChord{.sym = XKB_KEY_f, .modifiers = KeyMod::Ctrl},
                  .enabled = [this] { return focused().ready() && focused().m_sidebar != nullptr; }, .run = [this] { focused().focusSearch(); }});
  commands().add({.id = "view.toggle-sidebar", .label = i18n::tr("desk.window.sidebar"), .group = "View",
                  .shortcut = KeyChord{.sym = XKB_KEY_F9, .modifiers = 0},
                  .enabled = [this] { return focused().m_window != nullptr && focused().m_sidebar != nullptr; },
                  .run = [this] { focused().m_window->toggleSidebar(); }});
  commands().add({.id = "player.next", .label = i18n::tr("player.commands.player-next"), .group = "Playback",
                  .shortcut = KeyChord{.sym = XKB_KEY_n, .modifiers = 0}, .enabled = ready,
                  .run = [this] { focused().mpv().next(); }});
  commands().add({.id = "player.previous", .label = i18n::tr("player.commands.player-previous"), .group = "Playback",
                  .shortcut = KeyChord{.sym = XKB_KEY_b, .modifiers = 0}, .enabled = ready,
                  .run = [this] { focused().mpv().previous(); }});
  commands().add({.id = "view.up-next", .label = i18n::tr("player.up-next.title"), .group = "View",
                  .shortcut = KeyChord{.sym = XKB_KEY_u, .modifiers = 0},
                  .enabled = [this] { return focused().ready() && (focused().queued() || focused().mpv().state().queueCount > 1); },
                  .run = [this] { focused().toggleUpNext(); },
                  .alternate = KeyChord{.sym = XKB_KEY_u, .modifiers = KeyMod::Ctrl}});
  commands().add({.id = "view.lyrics", .label = i18n::tr("player.lyrics.title"), .group = "View",
                  .shortcut = KeyChord{.sym = XKB_KEY_l, .modifiers = 0},
                  .enabled = [this] { return focused().ready() && !focused().mpv().state().idle && !focused().mpv().state().hasVideo; },
                  .run = [this] {
                    PlayerWindow& view = focused();
                    if (view.m_mini != nullptr && activeWindow() == view.m_mini) {
                      view.toggleMiniLyrics();
                    } else {
                      view.toggleLyrics();
                    }
                  },
                  .alternate = KeyChord{.sym = XKB_KEY_l, .modifiers = KeyMod::Ctrl}});
  commands().add({.id = "player.shuffle", .label = i18n::tr("player.commands.player-shuffle"), .group = "Playback",
                  .shortcut = KeyChord{.sym = XKB_KEY_s, .modifiers = 0},
                  .enabled = [this] { return focused().ready() && focused().mpv().state().queueCount > 1; },
                  .run = [this] { focused().toggleShuffle(!focused().mpv().state().shuffled); },
                  .alternate = KeyChord{.sym = XKB_KEY_s, .modifiers = KeyMod::Ctrl}});
  commands().add({.id = "player.repeat", .label = i18n::tr("player.commands.player-repeat"), .group = "Playback",
                  .shortcut = KeyChord{.sym = XKB_KEY_r, .modifiers = 0},
                  .enabled = [this] { return focused().ready() && !focused().mpv().state().idle; },
                  .run = [this] { focused().cycleRepeat(); },
                  .alternate = KeyChord{.sym = XKB_KEY_r, .modifiers = KeyMod::Ctrl}});
  commands().add({.id = "view.pip", .label = i18n::tr("player.commands.view-pip"), .group = "View",
                  .shortcut = KeyChord{.sym = XKB_KEY_p, .modifiers = 0}, .enabled = ready,
                  .run = [this] { focused().requestPip(); }});
  commands().add({.id = "player.subtitles", .label = i18n::tr("player.commands.player-subtitles"), .group = "Playback",
                  .shortcut = KeyChord{.sym = XKB_KEY_c, .modifiers = 0}, .enabled = ready,
                  .run = [this] { focused().mpv().cycleSubtitles(); }});
  commands().add({.id = "player.subtitles-earlier", .label = i18n::tr("player.commands.player-subtitles-earlier"), .group = "Playback",
                  .shortcut = KeyChord{.sym = XKB_KEY_z, .modifiers = 0}, .enabled = ready,
                  .run = [this] { focused().nudgeSubtitles(-SubtitleTiming::kStep); }});
  commands().add({.id = "player.subtitles-later", .label = i18n::tr("player.commands.player-subtitles-later"), .group = "Playback",
                  .shortcut = KeyChord{.sym = XKB_KEY_z, .modifiers = KeyMod::Shift}, .enabled = ready,
                  .run = [this] { focused().nudgeSubtitles(SubtitleTiming::kStep); }});
  commands().add({.id = "view.fullscreen", .label = i18n::tr("player.commands.view-fullscreen"), .group = "View",
                  .shortcut = KeyChord{.sym = XKB_KEY_f, .modifiers = 0}, .enabled = available,
                  .run = [this] { focused().toggleFullscreen(); }});
  commands().add({.id = "view.leave-fullscreen", .label = i18n::tr("player.commands.view-leave-fullscreen"), .group = "View",
                  .shortcut = KeyChord{.sym = XKB_KEY_Escape, .modifiers = 0},
                  .enabled = [this] { return focused().m_window != nullptr && focused().m_window->fullscreen(); },
                  .run = [this] { focused().toggleFullscreen(); }});
  commands().add({.id = "player.mute", .label = i18n::tr("player.commands.player-mute"), .group = "Playback",
                  .shortcut = KeyChord{.sym = XKB_KEY_m, .modifiers = 0}, .enabled = available,
                  .run = [this] { focused().mpv().toggleMute(); },
                  .alternate = KeyChord{.sym = XKB_KEY_m, .modifiers = KeyMod::Ctrl | KeyMod::Shift}});
  commands().add({.id = "video.cut", .label = i18n::tr("player.cut.title"), .group = "File",
                  .shortcut = KeyChord{.sym = XKB_KEY_x, .modifiers = 0}, .enabled = [this] { return focused().canCut(); },
                  .run = [this] { focused().startCut(); },
                  .alternate = KeyChord{.sym = XKB_KEY_x, .modifiers = KeyMod::Ctrl}});
}

void PlayerApp::scanLibrary() {
  m_library->scan([this, before = m_library->playlists()] {
    const bool lists = m_library->playlists() != before;
    for (const auto& view : m_sessions) {
      if (!view->m_pendingOpen) {
        view->libraryChanged();
        if (lists && view->m_window != nullptr && view->m_sidebar != nullptr) {
          view->m_window->rebuildSidebar();
        }
      }
    }
  }, [this] { m_musicWatch->follow(m_library->folders()); });
}

void PlayerApp::playlistsChanged(std::function<void()> then) {
  // The row, the menu or the field that asked is still on the way out of its handler.
  DeferredCall::callLater([this, then = std::move(then), alive = std::weak_ptr<const void>(m_openLifetime)] {
    if (alive.expired()) {
      return;
    }
    for (const auto& view : m_sessions) {
      if (!view->m_pendingOpen) {
        view->libraryChanged();
        if (view->m_window != nullptr && view->m_sidebar != nullptr) {
          view->m_window->rebuildSidebar();
        }
      }
    }
    if (then) {
      then();
    }
  });
}

void PlayerApp::playlistMoved(const std::filesystem::path& from, const std::filesystem::path& to) {
  for (const auto& view : m_sessions) {
    for (auto* levels : {&view->m_levels, &view->m_forward}) {
      for (auto& level : *levels) {
        if (level.page.has_value() && level.page->kind == LibraryPage::Kind::Playlist && level.page->key == from.native()) {
          level.page->key = to.native();
        }
      }
    }
  }
}

void PlayerWindow::requestPip() {
  DeferredCall::callLaterIfAlive(m_alive, [this] { togglePip(); });
}

void PlayerWindow::toggleFullscreen() {
  if (m_window != nullptr) {
    m_window->toggleFullscreen();
  }
}

PlayerApp::Hosts PlayerApp::committedHosts() const {
  Hosts hosts;
  for (const auto& view : m_sessions) {
    if (!view->m_pendingOpen) {
      for (auto* host : {view->m_window, view->m_pip, view->m_mini}) {
        if (host == nullptr) {
          continue;
        }
        if (!host->isOpen()) {
          return {}; // An incomplete roster cannot establish that every host is remote.
        }
        hosts.push_back(host);
      }
    }
  }
  return hosts;
}

void PlayerApp::cancelOpen() {
  auto cancelled = std::exchange(m_request, {});
  if (cancelled) {
    cancelled->mapOrder.cancel();
    if (cancelled->terminal) cancelled->terminal(false);
  }
  m_deadline.stop();
  if (auto* pending = std::exchange(m_preparing, nullptr)) {
    pending->mpv().stop();
    if (pending->m_window != nullptr) {
      closeWindow(*pending->m_window);
    } else {
      pending->m_session.clearVideo();
      // A failed preparation can cancel from its own engine callback. Keep the
      // controller alive until libmpv and its callback have returned.
      DeferredCall::callLaterIfAlive(m_openLifetime, [this] {
        std::erase_if(m_sessions, [this](const auto& session) {
          return session.get() != m_preparing && session->m_pendingOpen && session->m_window == nullptr;
        });
      });
    }
  }
  if (auto* deferred = std::exchange(m_deferredSelect, nullptr)) {
    select(*deferred);
  }
}

document_open_bus::Callbacks PlayerApp::documentOpenCallbacks() {
#if defined(__APPLE__)
  return {};
#else
  if (m_resolveOpen) return {}; // The scripted resolver is never a real registration provider.
  return {
      .registration = [this] {
        auto hosts = committedHosts();
        if (quitting() || m_selected == nullptr || hosts.empty() || m_selected->anyWindow() == nullptr) {
          return std::string{};
        }
        auto* native = WaylandSurface::fromWl(m_selected->anyWindow()->wlSurface());
        auto* dsk = native != nullptr ? native->dsk() : nullptr;
        auto* display = loop().wayland().display();
        auto registration = std::make_shared<std::string>();
        if (dsk == nullptr || display == nullptr || !dsk->registerDocumentReceiver(
                [registration](std::string value) { *registration = std::move(value); }
            ) || wl_display_roundtrip(display) < 0 || hosts != committedHosts()) {
          return std::string{};
        }
        return *registration;
      },
      .guardedOpen = [this](
                         const std::vector<std::string>& uris, const std::string& token, std::function<void(bool)> terminal
                       ) {
        auto hosts = committedHosts();
        if (quitting() || uris.empty() || token.empty() || m_selected == nullptr || hosts.empty() || m_selected->anyWindow() == nullptr) {
          terminal(false);
          return;
        }
        // Do not run the candidate transaction re-entrantly inside the bus method.
        DeferredCall::callLaterIfAlive(m_openLifetime, [this, uris, token, hosts = std::move(hosts), terminal] {
          if (quitting() || hosts != committedHosts()) {
            terminal(false);
            return;
          }
          cancelOpen();
          m_request = std::make_shared<OpenRequest>();
          m_request->hosts = hosts;
          m_request->terminal = terminal;
          m_deadline.start(std::chrono::seconds(15), [this] { cancelOpen(); });
          resolved(
              {
                  .decision = Decision::GuardedRemote,
                  .observeMap = [this](AppWindow& candidate, const std::string& originalToken, auto receipt) {
                    auto* native = WaylandSurface::fromWl(candidate.wlSurface());
                    auto* dsk = native != nullptr ? native->dsk() : nullptr;
                    auto* display = loop().wayland().display();
                    auto armed = std::make_shared<bool>(false);
                    return dsk != nullptr && display != nullptr && dsk->observeDocumentOpen(
                               originalToken, [armed](bool result) { *armed = result; }, std::move(receipt)
                           ) && wl_display_roundtrip(display) >= 0 && *armed;
                  },
              },
              uris, token
          );
        });
      },
  };
#endif
}

void PlayerApp::open(const std::vector<std::string>& uris, const std::string& activationToken) {
  cancelOpen();
  if (quitting() || uris.empty()) {
    return;
  }
#if !defined(__APPLE__)
  // The regular executable has no resolver until the compositor supplies proof.
  // The resolver borrows these hosts only during submission; it never receives paths.
  if (m_resolveOpen && activeWindow() != nullptr) {
    auto submitted = std::make_shared<OpenRequest>();
    submitted->hosts = committedHosts();
    if (submitted->hosts.empty()) {
      kLog.debug("open: no committed host to resolve against; using the legacy route");
      openSelection(uris, activationToken);
      return;
    }
    m_request = submitted;
    m_deadline.start(std::chrono::seconds(2), [this] { cancelOpen(); });
    m_resolveOpen(submitted->hosts, [this, request = std::weak_ptr(submitted), uris, activationToken](Resolution result) {
      const auto current = request.lock();
      if (current && current == m_request && current->stage == OpenRequest::Stage::Resolving && !quitting()) {
        resolved(std::move(result), uris, activationToken);
      }
    });
    return;
  }
#endif
  openSelection(uris, activationToken);
}

void PlayerApp::resolved(Resolution result, const std::vector<std::string>& uris, const std::string& token) {
  if (m_request->hosts != committedHosts() || (result.decision == Decision::Local) != result.localSlot.has_value()) {
    cancelOpen();
    return;
  }
  if (result.decision == Decision::Legacy) {
    cancelOpen();
    openSelection(uris, token);
    return;
  }
  const bool guarded = result.decision == Decision::GuardedRemote;
  if ((!guarded && !result.confirm)
      || (!guarded && result.decision != Decision::Local && result.decision != Decision::AllRemote)
      || guarded != static_cast<bool>(result.observeMap)
      || (guarded && token.empty())
      || (result.localSlot && *result.localSlot >= m_request->hosts.size())) {
    cancelOpen();
    return;
  }

  // Experimental native Files route only. Preflight the whole batch off the UI
  // thread: a stalled FIFO can block libmpv. Not a guarantee against later changes.
  m_request->stage = OpenRequest::Stage::Checking;
  m_request->confirm = std::move(result.confirm);
  m_request->observeMap = std::move(result.observeMap);
  auto paths = decodeDocuments(uris);
  const std::vector<std::filesystem::path> asked(paths.begin(), paths.end());
  BlockingPool::instance().run<bool>(
      asked, m_request,
      [paths] {
        return !paths.empty() && std::ranges::all_of(paths, [](const std::filesystem::path& path) {
          std::error_code ec;
          return path.is_absolute() && std::filesystem::is_regular_file(path, ec);
        });
      },
      [this, request = std::weak_ptr(m_request), paths, slot = result.localSlot, token](bool regular) {
        const auto current = request.lock();
        if (!current || current != m_request) {
          return;
        }
        if (!regular || quitting() || current->hosts != committedHosts()) {
          kLog.debug("discarding unavailable or stale document batch");
          cancelOpen();
          return;
        }
        if (!slot) {
          current->stage = OpenRequest::Stage::Preparing;
          prepare(paths, token);
          return;
        }
        confirmLocal(*slot, paths, token);
      });
}

void PlayerApp::confirmLocal(std::size_t slot, const std::vector<std::string>& paths, const std::string& token) {
  // The same live surface can have moved while its documents were checked.
  m_request->stage = OpenRequest::Stage::Confirming;
  auto confirm = std::move(m_request->confirm);
  confirm([this, request = std::weak_ptr(m_request), slot, paths, token](bool valid) {
    const auto current = request.lock();
    if (!current || current != m_request) {
      return;
    }
    cancelOpen();
    if (!valid || quitting() || current->hosts != committedHosts()) {
      return;
    }
    auto* host = current->hosts[slot];
    auto* view = owner(host);
    // Only a pristine, selected main can be reused without a second handoff.
    // Never guess another slot or displace a live queue.
    if (view != nullptr && view == m_selected && view->m_window == host && view->m_pip == nullptr && view->m_mini == nullptr
        && !view->mpv().ready() && view->play(paths) && host->isOpen()) {
      host->activate(token);
    }
  });
}

void PlayerApp::prepare(std::span<const std::string> paths, const std::string& token) {
  // For this prerequisite, only one committed session can be the predecessor.
  // An active MPRIS selection alone cannot choose among independent sessions.
  const auto hasOtherSession = std::ranges::any_of(m_sessions, [this](const auto& session) {
    if (session.get() == m_selected || session->m_pendingOpen || session->anyWindow() == nullptr) return false;
    // Use the live pause property rather than an asynchronous property cache.
    return !m_request->observeMap || !session->mpv().parkedForHandoff();
  });
  if (paths.empty() || hasOtherSession || !m_selected->anyWindow() || !m_selected->anyWindow()->isOpen()) {
    cancelOpen();
    return;
  }
  m_request->predecessor = m_selected;
  m_request->predecessorMedia = m_selected->mpv().state().media.ticket();
  m_request->activationToken = token;
  auto& target = addSession();
  m_preparing = &target;
  target.m_pendingOpen = true;
  if (!target.play(paths, MpvPlayer::LoadMode::PrepareHandoff)) {
    cancelOpen();
    return;
  }
  m_deadline.start(std::chrono::seconds(15), [this] { cancelOpen(); });
}

void PlayerApp::onPrepared(PlayerWindow& target) {
  if (&target != m_preparing) {
    return;
  }
  auto& engine = target.mpv();
  if (engine.handoff() == MpvPlayer::Handoff::Loading || engine.handoff() == MpvPlayer::Handoff::Loaded) {
    return;
  }
  if (engine.handoff() != MpvPlayer::Handoff::Ready || !m_request) {
    cancelOpen();
    return;
  }
  if (m_request->stage == OpenRequest::Stage::Preparing) {
    m_request->stage = OpenRequest::Stage::Confirming;
    auto confirm = std::move(m_request->confirm);
    if (!confirm && m_request->observeMap) {
      // Preparation alone opens only the holding root. A compositor receipt
      // remains mandatory before touching either audible transport.
      finishPrepared(true);
      return;
    }
    confirm([this, lifetime = std::weak_ptr(m_openLifetime), request = std::weak_ptr(m_request)](bool valid) {
      DeferredCall::callLaterIfAlive(lifetime, [this, request, valid] {
        const auto current = request.lock();
        if (current && current == m_request && m_preparing != nullptr) {
          finishPrepared(valid);
        }
      });
    });
  }
}

bool PlayerApp::otherSessionsParked() const {
  return std::ranges::all_of(m_sessions, [this](const auto& session) {
    return session.get() == m_selected || session->m_pendingOpen || session->anyWindow() == nullptr
        || session->mpv().parkedForHandoff();
  });
}

bool PlayerApp::currentPrepared(const OpenRequest& request, const PlayerWindow& target) const {
  return m_request.get() == &request && m_preparing == &target && !quitting()
      && m_selected != nullptr && request.predecessor == m_selected && m_selected->anyWindow() && m_selected->anyWindow()->isOpen()
      && m_selected->mpv().state().media.current(request.predecessorMedia)
      && request.hosts == committedHosts() && target.mpv().handoff() == MpvPlayer::Handoff::Ready
      && (request.stage != OpenRequest::Stage::AwaitingMap || otherSessionsParked());
}

void PlayerApp::finishPrepared(bool valid) {
#if defined(__APPLE__)
  (void)valid;
  cancelOpen();
#else
  const auto request = m_request;
  auto& target = *m_preparing;
  if (!valid || !currentPrepared(*request, target) || target.m_session.video() == nullptr) {
    cancelOpen();
    return;
  }
  auto& window = target.createWindow();
  if (!window.open()) {
    if (request == m_request) cancelOpen();
    return;
  }
  auto* surface = window.surface();
  surface->holdRender(true);
  if (!currentPrepared(*request, target)) {
    if (request == m_request) cancelOpen();
    return;
  }
  if (request->observeMap) {
    request->stage = OpenRequest::Stage::AwaitingMap;
    auto observe = std::move(request->observeMap);
    // Register first. Map a neutral holding root, without attaching the
    // prepared video or touching the original playback. No second activation.
    if (!request->mapOrder.submit() || !observe(
            window, request->activationToken,
            [this, lifetime = std::weak_ptr(m_openLifetime), request = std::weak_ptr(m_request),
             candidate = &window, surface](bool accepted) {
              DeferredCall::callLaterIfAlive(lifetime, [this, request, candidate, surface, accepted] {
                const auto current = request.lock();
                if (current && current == m_request && current->stage == OpenRequest::Stage::AwaitingMap) {
                  mappedPrepared(accepted, candidate, surface);
                }
              });
            }
        )
        || !currentPrepared(*request, target)) {
      if (request == m_request) cancelOpen();
      return;
    }
    window.activate(request->activationToken);
    surface->holdRender(false);
    return;
  }

  // The existing non-installed hidden-preparation fixture does not exercise
  // compositor authorization. Installed guarded delivery must not use it.
  if (!target.m_session.video()->reparent(window.wlSurface()) || !currentPrepared(*request, target)
      || !target.mpv().finishHandoffFrom(m_selected->mpv())) {
    if (request == m_request) cancelOpen();
    return;
  }
  commitPrepared(target, window);
  window.activate(request->activationToken);
  surface->holdRender(false);
#endif
}

void PlayerApp::mappedPrepared(bool accepted, AppWindow* mapped, Surface* surface) {
#if defined(__APPLE__)
  (void)accepted;
  (void)mapped;
  (void)surface;
  cancelOpen();
#else
  const auto request = m_request;
  auto& target = *m_preparing;
  const bool current = currentPrepared(*request, target) && target.m_window == mapped
      && mapped != nullptr && mapped->isOpen() && mapped->surface() == surface && target.m_session.video() != nullptr;
  if (!request->mapOrder.accept(accepted, current) || !target.m_session.video()->reparent(mapped->wlSurface())
      || !currentPrepared(*request, target) || mapped->surface() != surface
      || !target.mpv().finishHandoffFrom(m_selected->mpv())) {
    if (request == m_request) cancelOpen();
    return;
  }
  commitPrepared(target, *mapped);
#endif
}

void PlayerApp::commitPrepared(PlayerWindow& target, AppWindow& window) {
  m_deadline.stop();
  m_preparing = nullptr;
  auto committed = std::exchange(m_request, {});
  target.m_pendingOpen = false;
  select(target);
  target.updateSidebar();
  window.requestRebuild();
  if (committed && committed->terminal) committed->terminal(true);
}

bool PlayerApp::openSelection(const std::vector<std::string>& uris, const std::string& activationToken) {
  auto paths = decodeDocuments(uris);
  if (quitting() || paths.empty()) {
    return false;
  }
  if (windows().empty()) {
    DeskApp::activate(activationToken);
    auto* opened = activeWindow();
    return !quitting() && opened != nullptr && opened->isOpen() && m_selected->play(paths);
  }

  // closeWindow is deferred. A cancelled candidate can still have keyboard focus,
  // but must never consume a later Open's activation token or receive its files.
  const auto eligible = [this](AppWindow* host) {
    auto* view = owner(host);
    return view != nullptr && !view->m_pendingOpen && host->isOpen();
  };
  auto* window = activeWindow();
  if (!eligible(window)) {
    window = nullptr;
    for (const auto& host : windows()) {
      if (eligible(host.get()) && (window == nullptr || host->focusOrder() >= window->focusOrder())) {
        window = host.get();
      }
    }
  }
  if (window == nullptr) {
    return false;
  }
  window->activate(activationToken);
  auto* view = owner(window);
  return !quitting() && view != nullptr && !view->m_pendingOpen && window->isOpen() && view->play(paths);
}

void PlayerApp::action(const std::string& name, const std::vector<std::string>& parameter, const std::string& activationToken) {
  auto& candidate = focused();
  auto& view = candidate.m_pendingOpen ? *m_selected : candidate;
  if (name == "seek" && !parameter.empty()) {
    view.mpv().seekTo(std::strtod(parameter.front().c_str(), nullptr));
    return;
  }
  if (name == "library.play-album" && !parameter.empty()) {
    view.playAlbum(parameter.front(), parameter.size() > 1 ? parameter[1] : std::string());
    return;
  }
  if (name == "library.show-album" && !parameter.empty() && m_library != nullptr) {
    if (const MusicAlbum* album = m_library->findAlbum(parameter.front())) {
      view.showView(PlayerWindow::LibraryView::Albums);
      view.openLevel(albumPage(*m_library, *album));
    }
    return;
  }
  if (name == "library.show-section" && !parameter.empty() && view.libraryShown()) {
    view.showSection(parameter.front());
    return;
  }
  if (name == "video.add-clip" && !parameter.empty()) {
    view.addClips(parameter);
    return;
  }
  if (name == "library.search" && !parameter.empty() && view.libraryShown()) {
    view.searchLibrary(parameter.front());
    view.syncSearch();
    return;
  }
  if (name == "library.show-playlist" && !parameter.empty() && m_library != nullptr) {
    if (const MusicPlaylist* list = m_library->findPlaylist(parameter.front())) {
      view.showPlaylist(static_cast<std::size_t>(list - m_library->playlists().data()));
    }
    return;
  }
  if (name == "library.play-playlist" && !parameter.empty()) {
    view.playPlaylist(parameter.front(), 0);
    return;
  }
  DeskApp::action(name, parameter, activationToken);
}

AppWindow& PlayerWindow::createWindow() {
  if (!m_pendingOpen) {
    m_app.cancelOpen();
  }
  AppWindow& window = m_app.addWindow({
      .appId = m_app.info().id,
      .title = m_app.info().name,
      .width = 960,
      .height = 600,
      .minWidth = 320,
      .minHeight = 240,
      .navigation = true,
      .sidebarWidth = Tokens::componentSidebarWidth,
      .transparentContent = true,
      .headerWhenFullscreen = false,
      .contentFollowsSize = true,
  });
  m_window = &window;
  m_toast.emplace(window.animations(), [this] { m_window->invalidate(); }, [this] { syncToast(); });
  if (!m_pendingOpen) {
    updateSidebar();
  }
  window.setContentBuilder([this](Renderer& renderer, float width, float height) { return buildContent(renderer, width, height); });
  window.setLayoutCallback([this] {
    registerDrops();
    placeVideo();
    syncCapsuleGlass();
    syncCaptionPosition();
    if (std::exchange(m_syncHover, false)) {
      m_window->input().syncPointerHover(); // the new page came under a still pointer
    }
  });
  window.setHeaderAccessoryBuilder([this] {
    const float s = m_window->uiScale();
    const float side = Tokens::sizeControlM * s;
    auto tools = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .minWidth = side});
    tools->addChild(ui::button({.glyph = std::string("folder-open"), .glyphSize = Tokens::sizeSymbol * s, .variant = ButtonVariant::Ghost,
                                .tooltip = i18n::tr("player.empty.open"), .radius = side / 2.0F, .width = side, .height = side,
                                .onClick = [this] { chooseFiles(); }}));
    return tools;
  });
  window.setActiveCallback([this](bool active) {
    if (active && !mpv().state().hasVideo) {
      m_app.refreshWatching(); // a file may have gone while another window had the keyboard
    }
  });
  m_pictureWake = m_app.m_pictures->subscribePendingUpload([this] { picturesChanged(); });
  window.setFirstKeyHandler([this](const KeyboardEvent& event) { return m_window != nullptr && libraryKey(event); });
  return window;
}

void PlayerWindow::toast(std::string text, std::string actionLabel, std::function<void()> action) {
  if (m_toast.has_value()) {
    m_soundToast = false;
    const auto time = action ? kToastTimeToAct : kToastTime;
    m_toast->show(std::move(text), std::move(actionLabel), std::move(action));
    m_toastTimer.start(time, [this] { m_toast->hide(); });
    syncToast();
  }
}

// Out of the current event: the button of the message it replaces may be what runs.
void PlayerWindow::syncToast() {
  DeferredCall::callLaterIfAlive(m_alive, [this] {
    if (m_window == nullptr) {
      return;
    }
    m_window->updateInPlace([this](Renderer& renderer) {
      const std::unique_ptr<Node> old = m_toast->sync(renderer);
      m_window->input().forgetDetached(); // while the old capsule still lives
    });
  });
}

void PlayerWindow::windowClosed(AppWindow& window) {
  if (&window == m_mini) {
    miniClosed();
    return;
  }
  if (&window != m_window && &window != m_pip) {
    return;
  }
  // The inhibitor and the video belong to the closing surface; they move to the window that stays, if any.
#if defined(__APPLE__)
  const bool wasVideoHost = &window == videoHost();
#endif
  releaseInhibitor();
  if (&window == m_window) {
    dropCut(false);
  }
  forgetControls(window);
  if (&window == m_pip) {
    m_pip = nullptr;
  } else {
    saveResume();
    m_toastTimer.stop();
    m_toast->close();
    m_toast.reset();
    m_window = nullptr;
    m_searchInput = nullptr;
  }
  AppWindow* host = videoHost();
#if defined(__APPLE__)
  if (wasVideoHost && m_session.video() != nullptr
      && (host == nullptr || host->surface() == nullptr || !m_session.video()->reparent(*host->surface()))) {
#else
  if (m_session.video() != nullptr && (host == nullptr || !m_session.video()->reparent(host->wlSurface()))) {
#endif
    m_session.clearVideo();
  }
  if (host != nullptr) {
    host->requestRebuild();
  }
  updateInhibit();
}

// The inhibitor and the video subsurface are Wayland objects that die with the connection: drop them while it lives.
// A reconnect creates them again on the next frame.
void PlayerWindow::windowSurfaceLost(AppWindow& window) {
  if (&window == m_mini) {
    m_miniView = nullptr;
    return;
  }
  forgetControls(window);
  if (&window == videoHost()) {
    releaseInhibitor();
    m_session.clearVideo();
    if (m_cut != nullptr) {
      m_cut->preview.clearVideo();
    }
  }
}

AppWindow* PlayerWindow::videoHost() const { return m_pip != nullptr ? m_pip : m_window; }

AppWindow* PlayerWindow::anyWindow() const { return videoHost() != nullptr ? videoHost() : m_mini; }

void PlayerWindow::releaseInhibitor() {
#if defined(__APPLE__)
  m_keepAwake = false;
  m_app.syncDisplayAwake();
#else
  if (m_inhibitor != nullptr) {
    zwp_idle_inhibitor_v1_destroy(m_inhibitor);
    m_inhibitor = nullptr;
  }
#endif
}

void PlayerWindow::togglePip() {
  m_app.cancelOpen(); // A paired host is changing; the previous locality query is stale.
  if (m_pip != nullptr) {
    // Restore this session's host, not another window selected by DeskApp::activate.
    if (m_window == nullptr) {
      AppWindow& main = createWindow();
      if (!main.open()) {
        m_app.closeWindow(main);
        return;
      }
    }
#if defined(__APPLE__)
    if (m_session.video() != nullptr && (m_window->surface() == nullptr || !m_session.video()->reparent(*m_window->surface()))) {
      return;
    }
#endif
    m_app.closeWindow(*m_pip);
    return;
  }
  if (m_mini != nullptr) {
    leaveMini();
    return;
  }
  if (!mpv().state().idle && !mpv().state().hasVideo) {
    openMini();
    return;
  }
  if (m_session.video() == nullptr || mpv().state().idle) {
    return;
  }
  AppWindow& pip = m_app.addWindow({
      .appId = m_app.info().id + ".PiP",
      .title = i18n::tr("player.pip.title"),
      .stateKey = "pip",
      .width = static_cast<std::uint32_t>(Tokens::componentPlayerPipWidth),
      .height = static_cast<std::uint32_t>(Tokens::componentPlayerPipHeight),
      .minWidth = 192,
      .minHeight = 108,
      .transparentContent = true,
      .header = false,
      .contentFollowsSize = true,
  });
  resetControls();
  previewAt(std::nullopt);
  m_pip = &pip;
  syncVideoWindow();
  if (!mpv().state().paused) {
    m_controlsVisible = false;
    m_controlsMix = 0.0F;
  }
  mpv().setSubtitleCeiling();
  pip.setContentBuilder([this](Renderer& /*renderer*/, float width, float height) { return buildPipContent(width, height); });
  pip.setLayoutCallback([this] { placeVideo(); });
  if (!pip.open()) {
    m_app.closeWindow(pip);
    return;
  }
  releaseInhibitor();
#if defined(__APPLE__)
  if (pip.surface() == nullptr || !m_session.video()->reparent(*pip.surface())) {
    // The old renderer and plane are still usable. Close the failed host and let its close handler restore layout.
    m_app.closeWindow(pip);
    return;
  }
  placeVideo();
#else
  if (!m_session.video()->reparent(pip.wlSurface())) {
    m_session.clearVideo();
  }
#endif
  kLog.debug("picture in picture on");
  if (m_window != nullptr) {
    m_window->requestRebuild();
  }
  updateInhibit();
}

void PlayerWindow::letMove(InputArea& area, AppWindow& window, float scale, Moves moves) {
  struct Press {
    std::uint32_t serial = 0;
    float x = 0.0F;
    float y = 0.0F;
    bool moved = false;
  };
  auto press = std::make_shared<Press>();
  area.setOnPress([press](const InputArea::PointerData& data) {
    if (data.button == BTN_LEFT && data.pressed) {
      *press = {.serial = data.serial, .x = data.localX, .y = data.localY};
    }
  });
  area.setOnCancel([press] { *press = {}; });
  area.setOnMotion([press, scale, input = &area, host = &window, motion = std::move(moves.motion)](const InputArea::PointerData& data) {
    if (input->pressed() && !press->moved && press->serial != 0
        && std::hypot(data.localX - press->x, data.localY - press->y) > Tokens::spaceP4 * scale) {
      press->moved = true;
      host->beginMove(press->serial);
      return;
    }
    motion();
  });
  area.setOnClick([press, click = std::move(moves.click), twice = std::move(moves.twice),
                   last = std::uint32_t{0}](const InputArea::PointerData& data) mutable {
    if (data.button != BTN_LEFT || press->moved) {
      return;
    }
    click();
    if (last != 0 && data.time - last < kDoubleClickMs) {
      last = 0;
      twice();
      return;
    }
    last = data.time;
  });
}

// A video is its window: a click plays or pauses, and the second click of two undoes the first.
PlayerWindow::Moves PlayerWindow::videoMoves(std::function<void()> twice) {
  return {.click = [this] {
            if (m_cut != nullptr) {
              toggleCutPlay();
            } else {
              mpv().togglePause();
            }
          },
          .twice = std::move(twice),
          .motion = [this] { showControls(); }};
}

std::unique_ptr<Node> PlayerWindow::buildPipContent(float width, float height) {
  const auto& st = mpv().state();
  const float s = std::min({m_pip->uiScale(), width / (Tokens::sizeControlL * 3.0F + Tokens::spaceP8 * 4.0F),
                            height / (Tokens::sizeControlL + Tokens::sizeControlM + Tokens::spaceP8 * 3.0F + Tokens::spaceP12)});
  auto area = ui::inputArea({.width = width, .height = height});
  letMove(*area, *m_pip, s, videoMoves([this] { requestPip(); }));
  area->setOnEnter([this](const auto&) { showControls(); });

  auto controls = ui::node({.out = &m_pipControls, .width = width, .height = height,
                            .opacity = m_controlsMix, .visible = m_controlsVisible || m_controlsMix > 0.0F, .hitTestVisible = m_controlsVisible});
  const float side = Tokens::sizeControlL * s;
  const float small = Tokens::sizeControlM * s;
  const float gap = Tokens::spaceP8 * s;
  const auto button = [&](Button** out, const char* glyph, const char* label, float x, float y, float size,
                          std::function<void()> action) {
    auto base = ui::box({.radius = size / 2.0F, .width = size, .height = size});
    base->setGlassFill(glass::Kind::Shape);
    base->setPosition(x, y);
    controls->addChild(std::move(base));
    auto control = ui::button({.out = out, .glyph = glyph, .glyphSize = (size == small ? Tokens::sizeSymbol : Tokens::sizeSymbolL) * s,
                               .controlHeight = size, .variant = ButtonVariant::Ghost, .tooltip = i18n::tr(label),
                               .minWidth = size, .maxWidth = size, .padding = 0.0F, .radius = size / 2.0F,
                               .width = size, .height = size, .onClick = std::move(action)});
    control->setPosition(x, y);
    controls->addChild(std::move(control));
  };
  button(nullptr, "x", "player.pip.close", gap, gap, small, [this] {
    mpv().setPaused(true);
    requestPip();
  });
  button(nullptr, "picture-in-picture-off", "player.pip.restore", small + gap * 2.0F, gap, small,
         [this] { requestPip(); });
  const float x = (width - side) * 0.5F;
  const float y = std::max((height - side) * 0.5F, small + gap + Tokens::spaceP4 * s);
  button(nullptr, "rewind-backward-10", "player.commands.player-back", x - side - gap, y, side,
         [this] { mpv().seekBy(-10.0); });
  button(&m_pipPlayButton, st.paused || st.eof ? "player-play-filled" : "player-pause-filled",
         "player.commands.player-play-pause", x, y, side, [this] { mpv().togglePause(); });
  button(nullptr, "rewind-forward-10", "player.commands.player-forward", x + side + gap, y, side,
         [this] { mpv().seekBy(10.0); });
  const float inset = Tokens::spaceP12 * s;
  auto progress = std::make_unique<ProgressBar>();
  m_pipProgress = progress.get();
  progress->setPosition(inset, height - inset - Tokens::spaceP4 * s);
  progress->setSize(width - 2.0F * inset, Tokens::spaceP4 * s);
  progress->setFill(colorSpecFromRole(ColorRole::Label1));
  progress->setTrack(colorSpecFromRole(ColorRole::Fill2));
  progress->setRadius(Tokens::spaceP2 * s);
  controls->addChild(std::move(progress));
  area->addChild(std::move(controls));
  updatePipProgress();
  return area;
}

void PlayerWindow::updatePipProgress() {
  if (m_pipProgress == nullptr || !m_controlsVisible) {
    return;
  }
  const auto progress = mpv().state().progress();
  m_shownPipProgress = progress.key();
  m_pipProgress->setVisible(progress.duration > 0.0);
  m_pipProgress->setProgress(static_cast<float>(progress.fraction()));
}

std::string PlayerWindow::resumeKey(const std::string& path) {
  gchar* sum = g_compute_checksum_for_string(G_CHECKSUM_SHA1, path.c_str(), -1);
  std::string out = std::format("/resume/{}", sum);
  g_free(sum);
  return out;
}

void PlayerWindow::keepForFile(const std::string& pointer, nlohmann::json value) {
  keepPerFile(m_app.state(), pointer, std::move(value), [this] {
    WatchedAt watched;
    for (const WatchHistory::Entry& entry : m_app.m_watched.entries()) {
      watched.emplace(resumeKey(entry.path).substr(std::string_view("/resume/").size()), entry.at);
    }
    return watched;
  });
}

bool PlayerWindow::play(std::span<const std::string> paths, MpvPlayer::LoadMode mode) {
  if (paths.empty() || paths.front().empty()) {
    return false;
  }
  const auto& path = paths.front();
  if (!mpv().initialize()) {
    kLog.warn("libmpv is not available");
    return false;
  }
  dropCut(true);
  restoreSubtitleStyle();
  restoreVolume();
  saveResume();
  m_resume = {};
  m_clips.clear();
  m_folderRequest.cancel();
  m_folder = {};
  mpv().setAutoAdvance(m_app.state().get<bool>("/player/play-next", true));
  const MusicTrack* track = trackOf(path);
  const bool song = track != nullptr && track->duration > 0.0 && track->duration <= kSongLongest;
  const WatchHistory::Entry* seen = m_app.m_watched.find(path);
  const double start = song ? 0.0 : m_app.state().get<double>(resumeKey(path) + "/pos", seen != nullptr && !seen->done ? seen->position : 0.0);
  kLog.info("play {} from {:.1f} s", path, start);
  m_savedAtSecond = -1;
  // vo=libmpv needs the render context before the file opens its video output, or mpv turns video off.
#if defined(__APPLE__)
  if (!m_app.loop().renderContext().ensureGl()) {
    return false;
  }
  if (!placeVideo() && !std::ranges::all_of(paths, [](const std::string& item) {
        return MusicLibrary::hasAudioExtension(item);
      })) {
    return false;
  }
#else
  if (mode == MpvPlayer::LoadMode::PrepareHandoff) {
    auto video = std::make_unique<VideoSurface>(m_app.loop().wayland(), m_app.loop().gl(), mpv());
    if (!video->initializeStaged()) {
      return false;
    }
    m_session.setVideo(std::move(video));
  } else {
    placeVideo();
  }
#endif
  const bool music = std::ranges::all_of(paths, [](const std::string& item) { return MusicLibrary::hasAudioExtension(item); });
  if (music) {
    mpv().resetModes();
  }
  if (m_app.quitting() || !m_session.openDocuments(paths, start, mode)) {
    return false;
  }
  if (paths.size() == 1 && mode == MpvPlayer::LoadMode::ReplaceAndPlay && FolderQueue::hasVideoExtension(path)) {
    findFolder(path);
  }
  if (music) {
    m_queue.start({paths.begin(), paths.end()}, {});
    m_queueAt = 0;
    m_queueAlbumGain = false;
  } else {
    m_queue.clear();
  }
  queueChanged();
  return true;
}

// mpv starts at 100. The saved level goes in before the first file, however it was opened; from then on it is saved.
void PlayerWindow::restoreVolume() {
  if (!m_volumeRestored) {
    m_volumeRestored = true;
    mpv().setVolume(std::clamp(m_app.state().get<double>("/player/volume", 100.0), 0.0, 130.0));
  }
}

void PlayerWindow::findFolder(const std::string& path) {
  if (!path.starts_with('/')) {
    return;
  }
  BlockingPool::instance().run<FolderQueue>(
      path, m_alive, [path] { return FolderQueue::around(path); },
      [this, path, ticket = m_folderRequest.begin()](FolderQueue folder) {
        if (m_folderRequest.current(ticket)) {
          m_folderOf = path;
          m_folder = std::move(folder);
          joinFolder();
        }
      });
}

void PlayerWindow::joinFolder() {
  const MpvPlayer::State& s = mpv().state();
  if (m_folder.empty() || s.idle || s.path != m_folderOf || s.queueCount != 1) {
    return;
  }
  const FolderQueue folder = std::exchange(m_folder, {});
  kLog.info("{} more videos in the folder", folder.before.size() + folder.after.size());
  mpv().surround(folder.before, folder.after, [this](const std::string& path) {
    saveResume(); // the file before it, up to where it was left just now
    return m_app.state().get<double>(resumeKey(path) + "/pos", 0.0);
  });
}

void PlayerWindow::playAlbum(const std::string& title, const std::string& artist) {
  const MusicAlbum* album = m_app.m_library != nullptr ? m_app.m_library->findAlbum(title, artist) : nullptr;
  if (album == nullptr) {
    kLog.warn("no album {}", Private{title});
    return;
  }
  playAlbumAt(static_cast<std::size_t>(album - m_app.m_library->albums().data()), 0);
}

void PlayerWindow::playPlaylist(const std::string& name, std::size_t start) {
  const MusicPlaylist* list = m_app.m_library != nullptr ? m_app.m_library->findPlaylist(name) : nullptr;
  if (list == nullptr || list->entries.empty()) {
    kLog.warn("no playlist {}", Private{name});
    return;
  }
  playPlaylistAt(static_cast<std::size_t>(list - m_app.m_library->playlists().data()), start);
}

void PlayerWindow::playPlaylistAt(std::size_t index, std::size_t start, bool shuffled) {
  const auto& playlists = m_app.m_library->playlists();
  if (index >= playlists.size()) {
    return;
  }
  std::vector<std::string> paths;
  for (const auto& entry : playlists[index].entries) {
    paths.push_back(entry.string());
  }
  // A playlist mixes albums: per-track gain.
  playQueue(std::move(paths), false, start, playlists[index].name, shuffled);
}

void PlayerWindow::saveResume() {
  if (m_pendingOpen) {
    return;
  }
  savePlaceInSong();
  // From the last loaded state: after Stop or an error end mpv is idle and has dropped the path.
  const ResumePlace& r = m_resume;
  if (r.path.empty() || r.duration <= 0.0) {
    return;
  }
  const std::string key = resumeKey(r.path);
  const bool song = r.duration <= kSongLongest && MusicLibrary::hasAudioExtension(r.path);
  const bool done = r.eof || r.position > r.duration - WatchHistory::tail(r.duration);
  if (r.video && !song && r.path.starts_with('/')) {
    const WatchHistory::Entry* known = m_app.m_watched.find(r.path);
    if (done || r.position >= kResumeMinimum) {
      m_app.noteWatched({.path = r.path, .position = r.position, .length = r.duration, .at = std::time(nullptr), .done = done});
    } else if (known != nullptr && !known->done) {
      m_app.forgetWatched(r.path); // begun again from its start
    }
  }
  if (done || song || r.position < kResumeMinimum) {
    keepForFile(key, nullptr);
  } else {
    keepForFile(key, {{"pos", r.position}, {"at", static_cast<std::int64_t>(std::time(nullptr))}});
  }
  kLog.debug("resume {} at {:.1f} s", r.path, r.position);
}

void PlayerWindow::onPlayerChanged(bool seeked) {
  if (m_pendingOpen) {
    m_app.onPrepared(*this);
    if (m_pendingOpen) {
      return;
    }
  }
  const MpvPlayer::State& s = mpv().state();
  if (m_cut != nullptr) {
    cutBesidePlayer();
  }
  syncVideoWindow();
  if (!s.idle) {
    m_resume.follow({.path = s.path, .position = s.position, .duration = s.duration, .eof = s.eof, .video = s.hasVideo}, s.positionKnown);
  }
  if (m_app.m_selected == this && m_volumeRestored && std::abs(m_app.state().get<double>("/player/volume", 100.0) - s.volume) > 0.5) {
    m_app.state().set("/player/volume", s.volume);
  }
  if (s.path.empty() && holdsLastFile()) {
    return;
  }
  if (!s.idle && s.path != m_nowPlayingPath) {
    m_nowPlayingPath = s.path;
    mpv().setSubtitleDelay(m_app.state().get<double>(subtitleKey(), 0.0));
    // mpv reports the new path before its media-title: the library knows the title already.
    const MusicTrack* track = playingTrack();
    kLog.info("now playing {}", Private{track != nullptr && !track->title.empty() ? track->title : s.path});
    previewAt(std::nullopt);
    m_timelineDuration = -1.0;
    m_bufferPixel = -1;
    m_shownProgress.reset();
  }
  // The title, the tags and the cover can arrive after the path.
  if (m_nowPage != nullptr && !s.idle && nowPlaying() != m_nowPage->song()) {
    m_window->updateInPlace([this](Renderer&) { syncNowPlaying(); });
  }
  syncPlayingRow();
  syncQueue();
  syncMini(seeked);
  syncLyrics();
  joinFolder();
  syncUpNext();
#if defined(__APPLE__)
  if (m_app.m_selected == this && m_app.m_media != nullptr) {
    m_app.m_media->update(seeked);
  }
#else
  if (m_app.m_selected == this && m_app.m_mpris != nullptr) {
    m_app.m_mpris->update(seeked);
  }
#endif
  if (!s.paused && !s.idle) {
    if (const auto second = static_cast<std::int64_t>(s.position) / kSaveEvery; second != m_savedAtSecond) {
      m_savedAtSecond = second;
      saveResume();
    }
  }
  updateInhibit();
  if (s.hasVideo != m_lastHasVideo) {
    m_lastHasVideo = s.hasVideo;
    if (!s.hasVideo) {
      m_app.refreshWatching();
    }
    updateSidebar();
    if (m_window != nullptr) {
      m_window->requestRebuild();
    }
  }
  if (s.idle != m_lastIdle || (s.queueCount > 1) != m_lastQueued) {
    m_lastIdle = s.idle;
    m_lastQueued = s.queueCount > 1;
    if (m_window != nullptr) {
      m_window->requestRebuild();
    }
    showControls();
  }
  if (m_toast.has_value() && std::exchange(m_soundFails, s.soundFails) != s.soundFails && s.soundless) {
    m_toast->show(i18n::tr("player.sound.none"), i18n::tr("player.sound.retry"), [this] { mpv().setPaused(false); });
    m_toastTimer.start(kToastTime, [this] { m_toast->hide(); });
    m_soundToast = true;
    syncToast();
  } else if (m_soundToast && m_toastTimer.active() && !s.soundless) {
    m_toastTimer.stop();
    m_toast->hide();
  }
  const bool hasNext = s.queuePos + 1 < s.queueCount;
  if (m_nextButton != nullptr && m_nextButton->enabled() != hasNext) {
    m_nextButton->setEnabled(hasNext);
    m_window->invalidate();
  }
  if (const bool playing = !s.paused && !s.idle && !s.eof; playing != m_lastPlaying) {
    m_lastPlaying = playing;
    if (playing) {
      m_app.playbackStarted(*this);
    }
  }
  if (s.paused != m_lastPaused || s.eof != m_lastEof) {
    m_lastPaused = s.paused;
    m_lastEof = s.eof;
    if (s.paused) {
      saveResume();
    }
    showControls();
    const auto* glyph = s.paused || s.eof ? "player-play" : "player-pause";
    if (m_playButton != nullptr) {
      m_playButton->setGlyph(m_immersive ? std::string(glyph) + "-filled" : glyph);
      m_window->invalidate();
    }
    if (m_pipPlayButton != nullptr) {
      m_pipPlayButton->setGlyph(std::string(glyph) + "-filled");
      m_pip->invalidate();
    }
  }
  if (m_immersive && m_cut == nullptr) {
    syncTimeline();
    updateCapsule();
  }
  if (seeked) {
    m_shownProgress.reset();
  }
  updateTransport();
}

bool PlayerWindow::holdsLastFile() {
  const MpvPlayer::State& s = mpv().state();
  if (s.idle || (!s.path.empty() && s.duration > 0.0)) {
    m_loadHold.stop();
    m_load = Load::Done;
  } else if (m_load == Load::Done) {
    m_load = Load::Held;
    m_loadHold.start(kLoadHold, [this] {
      m_load = Load::Slow;
      onPlayerChanged(false);
    });
  }
  return m_load == Load::Held;
}

void PlayerWindow::updateTransport() {
  const MpvPlayer::State& s = mpv().state();
  const auto progress = s.progress();
  const auto progressKey = progress.key();
  if (m_pipProgress != nullptr && m_controlsVisible && !mpv().seekPending() && progressKey != m_shownPipProgress) {
    updatePipProgress();
    m_pip->invalidate();
  }
  if (holdsLastFile()) {
    return;
  }
  if (m_window != nullptr && m_seek != nullptr && m_seek->enabled() != s.canScrub()) {
    m_seek->setEnabled(s.canScrub());
    m_window->invalidate();
  }
  // Update once per second during playback, but never coalesce the end of playback.
  if (m_window == nullptr || m_seek == nullptr || m_seek->dragging() || mpv().seekPending()
      || (progressKey == m_shownProgress && s.canScrub() == m_shownSeekable)) {
    return;
  }
  m_shownProgress = progressKey;
  m_shownSeekable = s.canScrub();
  if (m_time != nullptr) {
    m_time->setText(clock(progress.elapsed()));
    m_remaining->setText(m_immersive ? "/ " + clock(s.duration) : "-" + clock(s.duration - progress.elapsed()));
  }
  m_seek->setValue(progress.fraction());
  m_window->invalidate();
}

void PlayerWindow::updateInhibit() {
  const MpvPlayer::State& s = m_cut != nullptr ? m_cut->preview.engine().state() : mpv().state();
  // Video in front only; audio alone never keeps the screen on (docs/apps.md §5).
  AppWindow* host = videoHost();
  const bool want = host != nullptr && s.hasVideo && !s.paused && !s.idle && !s.eof;
#if defined(__APPLE__)
  // The activity is process-wide, so a minimized or hidden video window gives it up here.
  m_keepAwake = want && host->surface() != nullptr && !host->surface()->state().suspended;
  m_app.syncDisplayAwake();
#else
  if (const int inputs = (host != nullptr) | s.hasVideo << 1 | s.paused << 2 | s.idle << 3 | s.eof << 4;
      inputs != m_inhibitInputs) {
    m_inhibitInputs = inputs;
    kLog.debug("inhibit want={} video={} paused={} idle={} eof={} manager={}", want, s.hasVideo, s.paused, s.idle, s.eof,
               m_app.loop().wayland().idleInhibitManager() != nullptr);
  }
  zwp_idle_inhibit_manager_v1* manager = m_app.loop().wayland().idleInhibitManager();
  if (want && m_inhibitor == nullptr && manager != nullptr && host->wlSurface() != nullptr) {
    m_inhibitor = zwp_idle_inhibit_manager_v1_create_inhibitor(manager, host->wlSurface());
    kLog.debug("idle inhibited");
  } else if (!want && m_inhibitor != nullptr) {
    zwp_idle_inhibitor_v1_destroy(m_inhibitor);
    m_inhibitor = nullptr;
    kLog.debug("idle released");
  }
#endif
}

bool PlayerWindow::placeVideo() {
  const bool placed = placeVideo(m_session);
  if (m_cut != nullptr) {
    (void)placeVideo(m_cut->preview);
  }
  return placed;
}

bool PlayerWindow::placeVideo(PlayerSession& session) {
  AppWindow* host = videoHost();
#if defined(__APPLE__)
  if (host == nullptr || !session.engine().ready() || host->surface() == nullptr) {
    return false;
  }
  if (session.video() == nullptr) {
    if (!m_app.loop().renderContext().ensureGl()) {
      kLog.warn("macOS video EGL is unavailable");
      return false;
    }
    session.setVideo(std::make_unique<VideoSurface>(m_app.loop().gl(), session.engine()));
    if (!session.video()->initialize(*host->surface())) {
      kLog.warn("no macOS video output");
      session.clearVideo();
      return false;
    }
  }
#else
  if (host == nullptr || !session.engine().ready() || host->wlSurface() == nullptr) {
    return false;
  }
  if (session.video() == nullptr) {
    session.setVideo(std::make_unique<VideoSurface>(m_app.loop().wayland(), m_app.loop().gl(), session.engine()));
    if (!session.video()->initialize(host->wlSurface())) {
      kLog.warn("no video output");
      session.clearVideo();
      return false;
    }
  }
#endif
#if defined(__APPLE__)
  if (!session.video()->owns(*host->surface())) {
    return false;
  }
#endif
  const AppWindow::Rect r = host->contentRect();
  const float scale = host->surface() != nullptr ? host->surface()->effectiveBufferScale() : 1.0F;
  session.video()->setGeometry(static_cast<std::int32_t>(std::lround(r.x)), static_cast<std::int32_t>(std::lround(r.y)),
                       static_cast<std::int32_t>(std::lround(r.width)), static_cast<std::int32_t>(std::lround(r.height)),
                       scale);
  return true;
}

void PlayerWindow::showMenu(Button& anchor, std::vector<ContextMenuControlEntry> entries, std::function<void(std::int32_t)> pick) {
  float x = 0.0F;
  float y = 0.0F;
  Node::mapToScene(&anchor, 0.0F, 0.0F, x, y);
  if (m_window == videoHost()) {
    showControls();
  }
  m_window->openContextMenu(std::move(entries), x, y,
      [this, pick = std::move(pick), ticket = mpv().state().media.ticket()](std::int32_t id) {
        if (m_window != nullptr && mpv().state().media.current(ticket) && !mpv().state().idle) {
          pick(id);
        }
      });
}

void PlayerWindow::openChapters() {
  const auto& st = mpv().state();
  if (m_window == nullptr || m_chaptersButton == nullptr || !st.canSeek() || st.chapters.empty()) {
    return;
  }
  std::vector<ContextMenuControlEntry> entries;
  std::vector<double> times;
  for (std::size_t i = 0; i < st.chapters.size(); ++i) {
    const auto& chapter = st.chapters[i];
    const bool current = chapter.start <= st.position && (i + 1 == st.chapters.size() || st.chapters[i + 1].start > st.position);
    times.push_back(chapter.start);
    entries.push_back({.id = static_cast<std::int32_t>(i),
                       .label = chapter.title.empty() ? i18n::tr("player.transport.chapter", "number", i + 1) : chapter.title,
                       .shortcut = clock(chapter.start), .enabled = st.canSeekTo(chapter.start),
                       .checkmark = true, .toggleState = current ? 1 : 0});
  }
  showMenu(*m_chaptersButton, std::move(entries), [this, times = std::move(times)](std::int32_t id) {
    if (mpv().state().canSeek() && id >= 0 && static_cast<std::size_t>(id) < times.size()) {
      mpv().seekTo(times[static_cast<std::size_t>(id)]);
    }
  });
}

void PlayerWindow::openPlayback() {
  const auto& st = mpv().state();
  if (m_window == nullptr || m_moreButton == nullptr || st.idle) {
    return;
  }
  static constexpr std::array rates{MpvPlayer::kMinRate, 0.75, 1.0, 1.25, 1.5, 1.75, MpvPlayer::kMaxRate};
  constexpr std::int32_t repeatOff = -1;
  constexpr std::int32_t repeatOne = -2;
  constexpr std::int32_t keepPlaying = -3;
  constexpr std::int32_t repeatAll = -4;
  constexpr std::int32_t playNext = -5;
  constexpr std::int32_t openFiles = -6;
  using Repeat = MpvPlayer::Repeat;
  const bool queue = st.queueCount > 1;
  const auto all = i18n::tr("player.transport.all");
  const bool nextFollows = m_app.state().get<bool>("/player/play-next", true);
  const auto off = i18n::tr("player.subtitles-off");
  const auto one = i18n::tr("player.transport.one");
  std::vector<ContextMenuControlEntry> entries{{.label = i18n::tr("player.menu.playback"), .header = true}};
  std::vector<ContextMenuControlEntry> speeds;
  for (double speed : rates) {
    speeds.push_back({.id = static_cast<std::int32_t>(speeds.size()), .label = std::format("{}×", speed),
                      .checkmark = true, .toggleState = st.speed == speed ? 1 : 0});
  }
  entries.push_back({.label = i18n::tr("player.transport.speed"), .shortcut = std::format("{}×", st.speed),
                     .hasSubmenu = true, .children = std::move(speeds), .glyph = "clock"});
  std::vector<ContextMenuControlEntry> repeats{
      {.id = repeatOff, .label = off, .checkmark = true, .toggleState = st.repeat == Repeat::Off ? 1 : 0},
      {.id = repeatOne, .label = one, .checkmark = true, .toggleState = st.repeat == Repeat::One ? 1 : 0}};
  if (queue) {
    repeats.push_back({.id = repeatAll, .label = all, .checkmark = true, .toggleState = st.repeat == Repeat::All ? 1 : 0});
  }
  entries.push_back({.label = i18n::tr("player.transport.repeat"), .shortcut = st.repeat == Repeat::One ? one : st.repeat == Repeat::All ? all : off,
                     .hasSubmenu = true, .children = std::move(repeats), .glyph = "repeat"});
  if (queue) {
    entries.push_back({.id = playNext, .label = i18n::tr("player.transport.play-next"), .checkmark = true,
                       .toggleState = nextFollows ? 1 : 0, .glyph = "player-skip-forward"});
  }
  entries.push_back({.id = keepPlaying, .label = i18n::tr("player.transport.keep-playing"), .checkmark = true,
                     .toggleState = m_keepPlaying ? 1 : 0, .glyph = "player-play"});
  if (m_window->contentCards()) {
    entries.push_back({.separator = true});
    entries.push_back({.id = openFiles, .label = i18n::tr("player.empty.open"), .glyph = "folder-open"}); // no header holds it
  }
  std::vector<std::string> outputs;
  if (!st.outputs.empty()) {
    entries.push_back({.separator = true});
    entries.push_back({.label = i18n::tr("player.transport.output"), .header = true});
    for (const auto& output : st.outputs) {
      entries.push_back({.id = static_cast<std::int32_t>(rates.size() + outputs.size()),
                         .label = output.id == "auto" ? i18n::tr("player.transport.default")
                              : output.description.empty() ? output.id : output.description,
                         .checkmark = true, .toggleState = output.id == st.output ? 1 : 0});
      outputs.push_back(output.id);
    }
  }
  showMenu(*m_moreButton, std::move(entries), [this, nextFollows, outputs = std::move(outputs)](std::int32_t id) {
    if (id == repeatOff || id == repeatOne || id == repeatAll) {
      mpv().setRepeat(id == repeatOne ? Repeat::One : id == repeatAll ? Repeat::All : Repeat::Off);
    } else if (id == playNext) {
      m_app.state().set("/player/play-next", !nextFollows);
      mpv().setAutoAdvance(!nextFollows);
    } else if (id == openFiles) {
      chooseFiles();
    } else if (id == keepPlaying) {
      m_keepPlaying = !m_keepPlaying;
    } else if (id >= 0) {
      const auto index = static_cast<std::size_t>(id);
      if (index < rates.size()) {
        mpv().setSpeed(rates[index]);
      } else if (index - rates.size() < outputs.size()) {
        mpv().setOutput(outputs[index - rates.size()]);
      }
    }
  });
}

void PlayerWindow::restoreSubtitleStyle() {
  if (!m_styleRestored) {
    applySubtitleStyle();
  }
}

void PlayerWindow::applySubtitleStyle() {
  using Caption = MpvPlayer::SubtitleStyle;
  Caption style = m_app.m_settings->settings().subtitles;
  if (style.edge == Caption::Edge::Background && !mpv().subtitleBoxSupported()) {
    style.edge = Caption::Edge::Default;
  }
  m_styleRestored = mpv().setSubtitleStyle(style);
}

LayoutRect PlayerWindow::controlsRect() const {
  const float s = m_window->uiScale();
  LayoutRect rect{.width = m_controlsBar->width(), .height = m_controlsBar->height()};
  Node::absolutePosition(m_controlsBar, rect.x, rect.y);
  if (!m_immersive) {
    rect.x += Style::spaceMd * s;
    rect.width = std::max(0.0F, rect.width - 2.0F * Style::spaceMd * s);
  }
  return rect;
}

bool PlayerWindow::queueCoversPage() const {
  return queueShown() && m_stage != nullptr && m_window != nullptr && m_stage->width() < kQueueBeside * m_window->uiScale();
}

void PlayerWindow::toggleUpNext() {
  if (m_playingBar != nullptr) {
    toggleQueue();
    return;
  }
  if (m_window == nullptr || m_controlsBar == nullptr || !m_immersive || mpv().state().queue.size() < 2) {
    return;
  }
  if (m_upNext != nullptr) {
    m_window->closePopover();
    return;
  }
  showControls();
  const float width = Tokens::componentPlayerCapsuleWidth;
  // Deferred: a press in the strip ends in a change that may build the strip again, or close it.
  const auto later = [this](std::function<void()> run) {
    DeferredCall::callLaterIfAlive(m_alive, [this, run = std::move(run)] {
      if (m_window != nullptr && m_upNext != nullptr) {
        run();
      }
    });
  };
  const UpNextPanel::Actions actions{
      .play = [this, later](std::size_t index) {
        later([this, index] {
          if (std::cmp_not_equal(index, mpv().state().queuePos)) {
            saveResume();
            mpv().playAt(index);
          }
        });
      },
      .shuffle = [this, later] { later([this] {
        toggleShuffle(!mpv().state().shuffled);
      }); },
      .repeat = [this, later] { later([this] {
        cycleRepeat();
      }); },
      .close = [this, later] { later([this] { m_window->closePopover(); }); },
      .gone = [this, alive = std::weak_ptr(m_alive)](const UpNextPanel* panel) {
        if (!alive.expired() && m_upNext == panel) {
          m_upNext = nullptr;
        }
      },
  };
  m_window->openPopover(controlsRect(), width, UpNextPanel::panelHeight(),
      [this, width, actions](float scale) {
        const auto& st = mpv().state();
        m_upNextQueue = st.queue.empty() ? std::vector<std::string>{st.path} : st.queue;
        auto panel = std::make_unique<UpNextPanel>(scale, width, m_upNextQueue, actions);
        m_upNext = panel.get();
        for (std::size_t i = 0; i < m_upNextQueue.size(); ++i) {
          if (const auto clip = m_clips.find(m_upNextQueue[i]); clip != m_clips.end()) {
            panel->show(i, clip->second);
          }
        }
        panel->setPlaying(st.queuePos);
        panel->setModes(st.shuffled, st.repeat);
        // The strip is made once its popover has a size: only then is there anything to load for.
        DeferredCall::callLaterIfAlive(m_alive, [this] { loadClips(); });
        return panel;
      },
      AppPopover::Side::Above, [this](bool open) {
        if (m_upNextButton != nullptr) {
          m_upNextButton->setHoveredVisual(open);
        }
      });
}

void PlayerWindow::syncUpNext() {
  if (m_upNext == nullptr || m_window == nullptr) {
    return;
  }
  const auto& st = mpv().state();
  if (st.idle || st.queue.size() < 2) {
    m_window->closePopover();
    return;
  }
  if (st.queue != m_upNextQueue) {
    m_window->refreshPopover();
    return;
  }
  const bool moved = m_upNext->setPlaying(st.queuePos);
  if (m_upNext->setModes(st.shuffled, st.repeat) || moved) {
    m_window->invalidatePopover();
  }
}

// One frame after another, from the playing video on, while the strip is open.
void PlayerWindow::loadClips() {
  if (m_upNext == nullptr || m_clipBusy || m_clips.size() >= kMostClips) {
    return;
  }
  const std::size_t count = m_upNextQueue.size();
  const auto first = static_cast<std::size_t>(std::max<std::int64_t>(mpv().state().queuePos, 0));
  std::string path;
  for (std::size_t i = 0; i < count && path.empty(); ++i) {
    if (const std::string& next = m_upNextQueue[(first + i) % count]; !m_clips.contains(next)) {
      path = next;
    }
  }
  if (path.empty()) {
    return;
  }
  m_clipBusy = true;
  BlockingPool::instance().run<UpNextPanel::Clip>(
      path, m_alive,
      [path] {
        using Clip = UpNextPanel::Clip;
        Clip clip{.seconds = readMediaInfo(path).seconds.value_or(0.0)};
        // A tenth in: past a black start or a title card.
        const int second = clip.seconds > 0.0 ? static_cast<int>(std::min(clip.seconds / 10.0, 3600.0)) : kFrameSecond;
        clip.pixels = MpvPlayer::preview(path, second, Clip::kWidth, Clip::kHeight);
        if (clip.pixels.empty() && second > 0) {
          clip.pixels = MpvPlayer::preview(path, 0, Clip::kWidth, Clip::kHeight);
        }
        sys::releaseFreeHeap(); // what the decoder of this frame freed
        return clip;
      },
      [this, path](UpNextPanel::Clip clip) {
        m_clipBusy = false;
        kLog.debug("strip: {} bytes of picture, {:.0f} s long, {}", clip.pixels.size(), clip.seconds, Private{path});
        const UpNextPanel::Clip& known = m_clips.insert_or_assign(path, std::move(clip)).first->second;
        if (m_upNext != nullptr && m_window != nullptr) {
          for (std::size_t i = 0; i < m_upNextQueue.size(); ++i) {
            if (m_upNextQueue[i] == path) {
              m_upNext->show(i, known);
            }
          }
          m_window->invalidatePopover();
        }
        loadClips();
      });
}

void PlayerWindow::openTracks() {
  const auto& state = mpv().state();
  if (m_window == nullptr || m_tracksButton == nullptr || m_controlsBar == nullptr || state.idle) {
    return;
  }
  using Kind = MpvPlayer::TrackKind;
  using Track = MpvPlayer::Track;
  constexpr std::int32_t kOff = -1;
  const auto note = [](const TrackName& name) -> std::string {
    switch (name.note) {
    case TrackName::Note::None: return {};
    case TrackName::Note::Text: return name.text;
    case TrackName::Note::Forced: return i18n::tr("player.tracks.forced");
    case TrackName::Note::Sdh: return i18n::tr("player.tracks.sdh");
    case TrackName::Note::Channels:
      switch (name.channels) {
      case 1: return i18n::tr("player.tracks.mono");
      case 2: return i18n::tr("player.tracks.stereo");
      case 6: return "5.1";
      case 8: return "7.1";
      default: return i18n::tr("player.tracks.channels", "count", name.channels);
      }
    }
    return {};
  };
  TrackPanel::Lists lists;
  std::vector<std::pair<Kind, std::int64_t>> choices;
  const auto append = [&](std::vector<ContextMenuControlEntry>& rows, Kind kind) {
    std::vector<Track> list;
    for (const bool external : {false, true}) {
      std::ranges::copy_if(state.tracks, std::back_inserter(list),
                           [&](const Track& t) { return t.kind == kind && t.external == external; });
    }
    const std::vector<TrackName> names = nameTracks(list);
    for (std::size_t i = 0; i < list.size(); ++i) {
      const Track& track = list[i];
      const TrackName& name = names[i];
      choices.emplace_back(kind, track.id);
      std::string label = name.label.empty() ? i18n::tr("player.tracks.number", "id", track.id) : name.label;
      if (name.number != 0) {
        label = i18n::tr("player.tracks.numbered", "name", label, "id", name.number);
      }
      rows.push_back({.id = static_cast<std::int32_t>(choices.size()), .label = std::move(label),
                      .shortcut = note(name), .checkmark = true, .toggleState = track.selected ? 1 : 0});
    }
  };
  const bool subOn = std::ranges::any_of(state.tracks, [](const Track& t) {
    return t.kind == Kind::Subtitle && t.selected;
  });
  lists.subtitles.push_back({.id = kOff, .label = i18n::tr("player.subtitles-off"), .checkmark = true,
                             .toggleState = subOn ? 0 : 1});
  append(lists.subtitles, Kind::Subtitle);
  lists.timing = subOn;
  std::vector<ContextMenuControlEntry> audio;
  append(audio, Kind::Audio);
  if (m_window == videoHost()) {
    showControls();
  }
  // The menu stands 8 over the controls with its end on theirs, and over the subtitles too where their timing can be
  // set and the window has the room: they are what one looks at then.
  const float s = m_window->uiScale();
  const LayoutRect content = m_window->contentRect();
  const auto anchor = [this, s, content, timing = subOn, lift = std::make_shared<float>(0.0F)](std::optional<float> height = std::nullopt) {
    LayoutRect rect = controlsRect();
    if (height.has_value() && timing) {
      constexpr float kTwoLines = 0.16F; // of the picture
      const float room = rect.y - content.y - (*height + 2.0F * Tokens::spaceP8) * s;
      *lift = std::clamp(kTwoLines * content.height, 0.0F, std::max(0.0F, room));
    }
    rect.y -= *lift;
    return rect;
  };
  lists.layout = TrackPanel::layoutFor(audio.size(), content.width / s);
  if (lists.layout != TrackPanel::Layout::SubtitlesOnly) {
    lists.audio = std::move(audio);
  }
  TrackPanel::fit(lists, (anchor().y - content.y) / s - 2.0F * Tokens::spaceP8);
  const float width = TrackPanel::panelWidth(lists.layout, TrackPanel::Page::Tracks);
  const float height = TrackPanel::panelHeight(lists, TrackPanel::Page::Tracks);
  const LayoutRect bar = anchor(height);
  const auto ticket = state.media.ticket();
  auto page = std::make_shared<TrackPanel::Page>(TrackPanel::Page::Tracks);
  auto direction = std::make_shared<int>(0);
  const auto pick = [this, page, direction, layout = lists.layout, height, anchor, ticket,
                     choices = std::move(choices)](std::int32_t id) {
    DeferredCall::callLaterIfAlive(m_alive, [this, id, page, direction, layout, height, anchor, ticket, choices] {
      if (m_window == nullptr || !m_window->popoverOpen()) {
        return;
      }
      if (!mpv().state().media.current(ticket) || mpv().state().idle || m_tracksButton == nullptr
          || m_controlsBar == nullptr) {
        m_window->closePopover();
        return;
      }
      if (id == TrackPanel::kAppearance || id == TrackPanel::kBack) {
        *page = id == TrackPanel::kAppearance ? TrackPanel::Page::Appearance : TrackPanel::Page::Tracks;
        *direction = id == TrackPanel::kAppearance ? 1 : -1;
        m_window->resizePopover(anchor(), TrackPanel::panelWidth(layout, *page),
                                *page == TrackPanel::Page::Tracks ? height : TrackPanel::panelHeight({}, *page),
                                AppPopover::Content::Replaced);
        return;
      }
      m_window->closePopover();
      if (id == TrackPanel::kAdd) {
        chooseSubtitle();
      } else if (id == kOff) {
        mpv().selectTrack(Kind::Subtitle, 0);
      } else if (id > 0 && static_cast<std::size_t>(id) <= choices.size()) {
        const auto [kind, trackId] = choices[static_cast<std::size_t>(id) - 1];
        mpv().selectTrack(kind, trackId);
      }
    });
  };
  const auto apply = [this](MpvPlayer::SubtitleStyle next) {
    if (m_window == nullptr || mpv().state().idle || !mpv().setSubtitleStyle(next)) {
      return false;
    }
    PlayerSettings settings = m_app.m_settings->settings();
    settings.subtitles = next;
    m_app.m_settings->update(settings);
    m_window->invalidatePopover();
    return true;
  };
  // Only the first build after Back puts the lens on the Appearance row; a later rebuild (theme) starts plain.
  m_window->openPopover(bar, width, height,
      [this, page, direction, lists = std::move(lists), pick, apply](float scale) {
        return std::make_unique<TrackPanel>(scale, *page, std::exchange(*direction, 0), lists, mpv().subtitleStyle(),
                                            mpv().subtitleBoxSupported(), pick, apply,
                                            SubtitleTiming::Host{.delay = [this] { return mpv().state().subtitleDelay; },
                                                                 .set = [this](double delay) { delaySubtitles(delay); },
                                                                 .now = [this] { return mpv().timeNow(); },
                                                                 .changed = [this] { m_window->invalidatePopover(); }});
      },
      AppPopover::Side::Above, [this](bool open) {
        if (m_tracksButton != nullptr) {
          m_tracksButton->setHoveredVisual(open);
        }
      });
}

std::string PlayerWindow::subtitleKey() const {
  return "/subtitle-delay" + resumeKey(mpv().state().path).substr(std::string_view("/resume").size());
}

// The film keeps it, for the next time.
void PlayerWindow::delaySubtitles(double delay) {
  if (mpv().state().path.empty()) {
    return;
  }
  mpv().setSubtitleDelay(delay);
  keepForFile(subtitleKey(), delay == 0.0 ? nlohmann::json(nullptr) : nlohmann::json(delay));
  kLog.debug("subtitles: {:.1f} s later", delay);
}

void PlayerWindow::nudgeSubtitles(double by) {
  const MpvPlayer::State& st = mpv().state();
  if (st.idle || !std::ranges::any_of(st.tracks, [](const auto& t) { return t.kind == MpvPlayer::TrackKind::Subtitle && t.selected; })) {
    return;
  }
  delaySubtitles(SubtitleTiming::fitted(st.subtitleDelay + by));
  toast(i18n::tr("player.timing.told", "timing", SubtitleTiming::text(st.subtitleDelay)));
}

void PlayerWindow::chooseSubtitle() {
  if (m_chooser == nullptr) {
    m_chooser = std::make_unique<desk::FileChooser>(m_app.bus());
  }
  m_window->exportHandle([this, ticket = mpv().state().media.ticket()](const std::string& parent) {
    if (m_window == nullptr || m_chooser == nullptr || !mpv().state().media.current(ticket)) {
      return;
    }
    ++m_choosingSubtitle;
    m_chooser->openFile(parent, i18n::tr("player.tracks.add"), [this, ticket](std::optional<std::filesystem::path> path) {
      --m_choosingSubtitle;
      if (m_window != nullptr && m_window == videoHost()) {
        showControls();
      }
      if (path && m_window != nullptr && mpv().state().media.current(ticket)) {
        mpv().addSubtitle(path->string());
      }
    });
  });
}

void PlayerWindow::forgetControls(AppWindow& window) {
  if (&window == videoHost()) {
    resetControls();
  }
  if (&window == m_pip) {
    m_pipControls = nullptr;
    m_pipProgress = nullptr;
    m_pipPlayButton = nullptr;
  } else if (&window == m_window) {
    if (std::exchange(m_dropSurface, nullptr) != nullptr && window.surface() != nullptr) {
      m_app.loop().display().clearDropTarget(*window.surface());
    }
    clearTransport();
    m_sidebar = nullptr;
    mpv().setSubtitleCeiling();
    m_choosingSubtitle = 0;
    m_chooser.reset();
  }
}

// A video fills its window: the header gives way to the controls that float on it, and a window of a free size takes the
// shape of the picture, so no black bands show beside it.
void PlayerWindow::syncVideoWindow() {
  if (m_window == nullptr) {
    return;
  }
  const bool video = videoShown();
#if !defined(__APPLE__)
  m_window->setContentCards(video);
#endif
  if (!video) {
    if (std::exchange(m_shapedFor, 0.0F) > 0.0F) {
      m_window->returnSize();
    }
    return;
  }
  // Only for a new shape: a size the user gives the window stays.
  if (const float aspect = mpv().shape().aspect(); aspect > 0.0F && aspect != m_shapedFor && m_window->isOpen()) {
    m_shapedFor = aspect;
    (void)m_window->borrowShape(aspect);
  }
  if (m_videoTop != nullptr && videoTop() != m_videoTopShows) {
    m_window->requestRebuild();
  }
}

bool PlayerWindow::videoShown() const {
  const MpvPlayer::State& st = mpv().state();
  return !st.idle && st.hasVideo && m_pip == nullptr;
}

PlayerWindow::VideoTop PlayerWindow::videoTop() const {
  const MpvPlayer::State& st = mpv().state();
  return {.name = st.path.starts_with('/') ? std::filesystem::path(st.path).stem().string() : st.title, .back = canGoBack()};
}

// The name with Back, and the buttons of the window, over a video.
std::unique_ptr<Node> PlayerWindow::buildVideoTop(float scale) {
  constexpr float kTop = 14.0F;
  constexpr float kShade = 0.55F; // white text on it stays readable over a white picture
  const float side = Tokens::sizeControlM * scale;
  const auto pill = [&] {
    auto row = ui::row({.align = FlexAlign::Center, .height = side});
    row->setPaletteTone(PaletteTone::Dark);
    row->setFill(fixedColorSpec(rgba(0.0F, 0.0F, 0.0F, Style::reduceTransparency() ? 1.0F : kShade)));
    row->setRadius(side / 2.0F);
    return row;
  };
  auto top = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale, .paddingH = Tokens::spaceP16 * scale,
                      .opacity = m_controlsMix, .visible = m_controlsVisible || m_controlsMix > 0.0F});
  top->setHitTestVisible(m_controlsVisible);
  m_videoTop = top.get();
  m_videoTopShows = videoTop();
  top->setPosition(0.0F, kTop * scale);
  auto buttons = pill();
  buttons->setPadding(0.0F, Tokens::spaceP4 * scale);
  buttons->setFlexShrink(0.0F);
  buttons->addChild(m_window->buildWindowButtons());
  const bool left = Style::windowButtonsLeft();
  if (left) {
    top->addChild(std::move(buttons));
  }
  const auto& [title, back] = m_videoTopShows;
  const float text = Tokens::typeBody.size * scale;
  const float inset = Tokens::spaceP12 * scale;
  auto name = pill();
  name->setFlexShrink(1.0F);
  name->setClipChildren(true);
  if (back) {
    name->addChild(ui::button({.text = title, .glyph = std::string("chevron-left"), .fontSize = text, .glyphSize = Tokens::sizeSymbol * scale,
                               .controlHeight = side, .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("player.commands.go-back"),
                               .paddingV = 0.0F, .paddingRight = inset, .paddingLeft = Tokens::spaceP8 * scale, .gap = Tokens::spaceP4 * scale,
                               .radius = side / 2.0F, .height = side, .onClick = [this] { libraryBack(); }}));
  } else if (!title.empty()) {
    name->setPadding(0.0F, inset);
    name->addChild(ui::label({.text = title, .fontSize = text, .fontWeight = FontWeight::SemiBold, .maxLines = 1,
                              .ellipsize = TextEllipsize::End}));
  } else {
    name->setVisible(false);
  }
  top->addChild(std::move(name));
  top->addChild(ui::node({.flexGrow = 1.0F}));
  if (!left) {
    top->addChild(std::move(buttons));
  }
  return top;
}

void PlayerWindow::clearTransport() {
  m_videoTop = nullptr;
  m_cue = nullptr;
  m_cueImage = nullptr;
  m_cueText = nullptr;
  previewAt(std::nullopt);
  m_timelineDuration = -1.0;
  m_bufferPixel = -1;
  m_immersive = false;
  if (m_cut != nullptr) {
    m_cut->panel = nullptr;
    m_cut->frame = nullptr;
  }
  m_capsuleFill = nullptr;
#if defined(__APPLE__)
  m_capsuleContents = nullptr;
#endif
  m_time = m_remaining = m_volumeText = nullptr;
  m_seek = m_volumeSlider = nullptr;
  m_controlsBar = nullptr;
  m_playingBar = nullptr;
  m_queuePane = nullptr;
  m_stage = m_page = nullptr;
  m_pane = nullptr;
  m_libraryPage = nullptr;
  m_libraryPane = nullptr;
  m_nowPage = nullptr;
  m_playButton = m_nextButton = m_tracksButton = nullptr;
  m_chaptersButton = m_moreButton = m_volumeButton = m_upNextButton = nullptr;
  m_shownProgress.reset();
}

void PlayerWindow::resetControls() {
  m_hideControls.stop();
  if (m_controlsAnim != 0 && videoHost() != nullptr) {
    videoHost()->animations().cancel(m_controlsAnim);
  }
  m_controlsAnim = 0;
  m_controlsMix = 1.0F;
  m_controlsVisible = true;
}

void PlayerWindow::showControls() {
  AppWindow* host = videoHost();
  if (host == nullptr) {
    return;
  }
  if (!m_controlsVisible) {
    fadeControls(*host, true);
  }
  if ((host != m_pip && !host->fullscreen() && !videoShown()) || m_cut != nullptr || mpv().state().paused || mpv().state().idle) {
    m_hideControls.stop();
    return;
  }
  m_hideControls.start(std::chrono::milliseconds(Tokens::componentPlayerControlsHideMs), [this, host] {
    if (host != videoHost() || mpv().state().paused || mpv().state().idle || (host != m_pip && !host->fullscreen() && !videoShown())) {
      return;
    }
    if (host == m_window && (m_choosingSubtitle > 0 || (m_seek != nullptr && m_seek->dragging()))) {
      return;
    }
    const auto overControls = [bar = host == m_pip ? m_pipControls : m_controlsBar, top = m_videoTop](const Node* node) {
      for (; node != nullptr; node = node->parent()) {
        if (node == bar || node == top) {
          return true;
        }
      }
      return false;
    };
    if (host->contextMenuOpen() || host->popoverOpen() || overControls(host->input().hoveredArea())
        || (InputDispatcher::focusVisible() && overControls(host->input().focusedArea()))
        || (host == m_window && m_volumeSlider != nullptr && m_volumeSlider->dragging())) {
      showControls();
      return;
    }
    fadeControls(*host, false);
  });
}

void PlayerWindow::fadeControls(AppWindow& host, bool in) {
  m_controlsVisible = in;
  refitPane(host);
  if (!in) {
    previewAt(std::nullopt);
  } else {
    syncCaptionPosition();
    syncTimeline();
    updatePipProgress();
  }
  auto* target = &host;
  // Controls on their way out do not take the pointer: where it comes to them it is over the video, and they come back.
  for (Node* controls : {target == m_window ? m_videoTop : nullptr, target == m_pip ? m_pipControls : m_controlsBar}) {
    if (controls != nullptr) {
      controls->setHitTestVisible(in);
    }
  }
  m_controlsAnim = host.animations().drive(
      m_controlsAnim, m_controlsMix, in ? 1.0F : 0.0F, Style::spring(in ? Tokens::springFade : Tokens::springFadeOut),
      [this, target](float v) {
        m_controlsMix = v;
        if (m_videoTop != nullptr && target == m_window) {
          m_videoTop->setVisible(m_controlsVisible || v > 0.0F);
          m_videoTop->setOpacity(v);
        }
        if (Node* bar = target == m_pip ? m_pipControls : m_controlsBar) {
          bar->setVisible(m_controlsVisible || v > 0.0F);
          bar->setOpacity(v);
          if (target == m_window && m_immersive) {
            syncCapsuleGlass(true);
          }
        }
        target->invalidate();
      },
      [this, target] {
        m_controlsAnim = 0;
        syncCaptionPosition();
        refitPane(*target);
      });
  host.invalidate();
}

bool PlayerWindow::paneReservesBar() const {
  const MpvPlayer::State& st = mpv().state();
  if (st.idle || (st.hasVideo && m_pip == nullptr)) {
    return false;
  }
  return m_pip != nullptr || m_controlsVisible || m_controlsMix > 0.0F;
}

void PlayerWindow::refitPane(AppWindow& host) {
  const bool reserves = paneReservesBar();
  if (&host != m_window || reserves == m_paneReservesBar) {
    return;
  }
  m_paneReservesBar = reserves;
  if (m_stage != nullptr) {
    m_stage->markLayoutDirty();
    host.invalidate();
  }
}

namespace {
  constexpr int kFirstPlaylist = 100; // sidebar ids: the sections are LibraryView values

  // Of a level of the library's history.
  constexpr auto isSearch = [](const auto& level) {
    return level.page.has_value() && level.page->kind == LibraryPage::Kind::Search;
  };
} // namespace

bool PlayerWindow::hasLibrary() const {
  return m_app.m_library != nullptr
      && (!m_app.m_library->tracks().empty() || !m_app.m_library->playlists().empty() || m_app.m_videos->count() > 0
          || !m_app.m_watching.empty());
}

bool PlayerWindow::libraryShown() const { return hasLibrary() && !mpv().state().hasVideo; }

bool PlayerWindow::nowPlayingEmpty() const { return !m_levels.back().page.has_value() && mpv().state().idle; }

const PlayerWindow::LibraryLevel& PlayerWindow::shownLevel() const {
  if (!nowPlayingEmpty()) {
    return m_levels.back();
  }
  return m_levels.size() > 1 ? m_levels[m_levels.size() - 2] : m_idleLevel;
}

PlayerWindow::LibraryView PlayerWindow::shownView() const {
  const LibraryLevel& shown = shownLevel();
  if (!shown.page.has_value()) {
    return LibraryView::NowPlaying;
  }
  // What a search found belongs to no section, and what was opened from it neither.
  if (std::ranges::any_of(m_levels, isSearch)) {
    return LibraryView::Search;
  }
  switch (m_levels.front().page.value_or(*shown.page).kind) {
  case LibraryPage::Kind::Home:
  case LibraryPage::Kind::Watching:
  case LibraryPage::Kind::Lately: return LibraryView::Home;
  case LibraryPage::Kind::Videos: return LibraryView::Videos;
  case LibraryPage::Kind::Albums:
  case LibraryPage::Kind::Album: return LibraryView::Albums;
  case LibraryPage::Kind::Artists:
  case LibraryPage::Kind::Artist: return LibraryView::Artists;
  case LibraryPage::Kind::Songs: return LibraryView::Songs;
  case LibraryPage::Kind::Playlists:
  case LibraryPage::Kind::Playlist: return LibraryView::Playlists;
  case LibraryPage::Kind::Search: return LibraryView::Search;
  }
  return LibraryView::Albums;
}

bool PlayerWindow::canGoBack() const {
  if (m_cut != nullptr) {
    return true;
  }
  if (mpv().state().hasVideo) {
    return m_pip == nullptr && hasLibrary();
  }
  return libraryShown() && m_levels.size() > (nowPlayingEmpty() ? 2U : 1U);
}

bool PlayerWindow::canGoForward() const {
  return m_cut == nullptr && libraryShown() && !m_forward.empty() && (m_forward.back().page.has_value() || !mpv().state().idle);
}

// Makes the level on screen the newest one before the history changes.
void PlayerWindow::dropEmptyNowPlaying() {
  if (!nowPlayingEmpty()) {
    return;
  }
  m_levels.pop_back();
  if (m_levels.empty()) {
    m_levels.push_back(std::exchange(m_idleLevel, {}));
  }
}

void PlayerWindow::libraryChanged() {
  const auto lost = [this](const LibraryLevel& level) {
    return level.page.has_value() && !pageIndex(*m_app.m_library, *level.page).has_value();
  };
  std::erase_if(m_levels, lost);
  std::erase_if(m_forward, lost);
  const LibraryPage start = startPage();
  if (m_levels.empty()) {
    m_levels.push_back({.page = start});
  }
  if (!m_sectionPicked && m_levels.size() == 1 && m_levels.front().page.has_value()) {
    m_levels.front().page = start;
  }
  for (auto* levels : {&m_levels, &m_forward}) {
    for (LibraryLevel& level : *levels) {
      if (level.page.has_value() && level.page->kind == LibraryPage::Kind::Home && !HomePage::any(m_app.media())) {
        level.page = start;
      }
    }
  }
  if (m_idleLevel.page.has_value()) {
    m_idleLevel.page = start;
  }
  nowPlayingChanged();
  if (m_window == nullptr) {
    return;
  }
  syncVideoWindow();
  if (m_libraryPage != nullptr) {
    m_libraryPage->savePlace();
  }
  if (libraryShown() != (m_sidebar != nullptr)) {
    updateSidebar();
    m_window->requestRebuild();
    return;
  }
  if (m_sidebar != nullptr && sections() != m_sections) {
    m_window->rebuildSidebar();
  }
  if (m_pane != nullptr) {
    // At once: the page on screen still counts in the old library.
    m_window->updateInPlace([this](Renderer&) { fillPane(); });
    m_window->refreshNavigation();
  }
}

void PlayerWindow::updateSidebar() {
  if (m_window == nullptr) {
    return;
  }
  // Video gets the whole window; music and the library get the sections.
  if (!libraryShown()) {
    m_sidebar = nullptr;
    m_searchInput = nullptr;
    m_window->setSidebarBuilder(nullptr);
    return;
  }
  m_window->setSidebarBuilder([this](Renderer&, float width, float height) -> std::unique_ptr<Node> {
    std::vector<LibrarySidebar::Entry> entries;
    const auto section = [&](LibraryView view, const char* symbol, const char* name) {
      entries.push_back({.id = static_cast<int>(view), .symbol = symbol, .name = i18n::tr(name)});
    };
    const float s = m_window->uiScale();
    m_rail = LibrarySidebar::isRail(s, width);
    m_sections = sections();
    const bool music = std::ranges::contains(m_sections, LibraryView::Playlists);
    for (const LibraryView view : m_sections) {
      switch (view) {
      case LibraryView::Home: section(view, "home", "player.home.title"); break;
      case LibraryView::Albums: section(view, "disc", "player.library.albums"); break;
      case LibraryView::Artists: section(view, "microphone-2", "player.library.artists"); break;
      case LibraryView::Songs: section(view, "music", "player.library.songs"); break;
      case LibraryView::Videos: section(view, "movie", "player.library.videos"); break;
      case LibraryView::Playlists:
        if (m_rail) { // else they have their own list
          section(view, "playlist", "player.library.playlists");
        }
        break;
      case LibraryView::NowPlaying:
      case LibraryView::Search: break;
      }
    }
    LibrarySidebar::Playlists lists{.shown = music, .create = [this] { newPlaylist({}); },
                                    .menu = [this](int id, float x, float y) { playlistMenu(static_cast<std::size_t>(id - kFirstPlaylist), x, y); }};
    for (const MusicPlaylist& list : m_app.m_library->playlists()) {
      lists.entries.push_back({.id = kFirstPlaylist + static_cast<int>(lists.entries.size()), .symbol = "playlist", .name = list.name,
                               .detail = std::to_string(list.entries.size())});
    }
    auto sidebar = std::make_unique<LibrarySidebar>(s, width, std::move(entries), std::move(lists), shownRow(), [this](int id) {
      if (id >= kFirstPlaylist) {
        showPlaylist(static_cast<std::size_t>(id - kFirstPlaylist));
      } else {
        const auto view = static_cast<LibraryView>(id);
        rememberSection(view);
        showView(view);
      }
      m_window->sidebarChosen();
    });
    m_sidebar = sidebar.get();
    sidebar->setMinWidth(width); // its rows reach across the pane
    auto side = ui::column({.align = FlexAlign::Stretch, .width = width, .height = height});
    m_searchInput = nullptr;
    side->addChild(m_rail ? buildSearchIcon(s) : buildSearch(s));
    // The first row is 8 under the search field, not a sidebar's padding under it.
    const float pad = Tokens::componentSidebarPadding * s;
    m_sidebar->setPadding(Tokens::spaceP8 * s, pad, pad, pad);
    auto scroll = ui::scrollView({.contentScale = s, .viewportPaddingH = 0.0F, .viewportPaddingV = 0.0F,
                                  .radius = 0.0F, .flexGrow = 1.0F});
    scroll->clearFill();
    scroll->clearBorder();
    scroll->content()->addChild(std::move(sidebar));
    side->addChild(std::move(scroll));
    return side;
  });
}

void PlayerWindow::showView(LibraryView view) {
  LibraryLevel level;
  switch (view) {
  case LibraryView::NowPlaying: level.page.reset(); break;
  case LibraryView::Home: level.page = {.kind = LibraryPage::Kind::Home}; break;
  case LibraryView::Videos: level.page = {.kind = LibraryPage::Kind::Videos}; break;
  case LibraryView::Albums: level.page = {.kind = LibraryPage::Kind::Albums}; break;
  case LibraryView::Artists: level.page = {.kind = LibraryPage::Kind::Artists}; break;
  case LibraryView::Songs: level.page = {.kind = LibraryPage::Kind::Songs}; break;
  case LibraryView::Playlists: level.page = {.kind = LibraryPage::Kind::Playlists}; break;
  case LibraryView::Search: return; // no section to pick
  }
  m_sectionPicked = true;
  m_levels.clear();
  m_levels.push_back(std::move(level));
  m_forward.clear();
  swapPage();
}

int PlayerWindow::shownRow() const {
  const LibraryView view = shownView();
  if (view == LibraryView::Playlists && !m_rail) {
    const auto list = std::ranges::find_if(m_levels.rbegin(), m_levels.rend(), [](const LibraryLevel& level) {
      return level.page.has_value() && level.page->kind == LibraryPage::Kind::Playlist;
    });
    const auto index = list != m_levels.rend() ? pageIndex(*m_app.m_library, *list->page) : std::nullopt;
    return index.has_value() ? kFirstPlaylist + static_cast<int>(*index) : static_cast<int>(view);
  }
  return static_cast<int>(view);
}

void PlayerWindow::showPlaylist(std::size_t index) {
  const auto& playlists = m_app.m_library->playlists();
  if (index >= playlists.size()) {
    return;
  }
  m_sectionPicked = true;
  m_levels.clear();
  m_levels.push_back({.page = LibraryPage{.kind = LibraryPage::Kind::Playlist, .key = playlists[index].file.native()}});
  m_forward.clear();
  swapPage();
}

PlayerWindow::Songs PlayerWindow::songsOf(std::optional<std::size_t> index) const {
  if (m_libraryPane == nullptr) {
    return {};
  }
  if (index.has_value()) {
    const std::filesystem::path* song = m_libraryPane->songAt(*index);
    return song != nullptr ? Songs{*song} : Songs{};
  }
  Songs out;
  for (std::size_t i = 0; const std::filesystem::path* song = m_libraryPane->songAt(i); ++i) {
    out.push_back(*song);
  }
  return out;
}

namespace {
  // Menu ids: the rows of a song's or a playlist's own menu, then one per playlist.
  enum SongMenu : std::int32_t { kPlayNext = 1, kPlayLast, kGoToAlbum, kGoToArtist, kTakeOut, kPlay, kShuffle, kRename, kTrash, kNewPlaylist };
  constexpr std::int32_t kInPlaylist = 100;

  bool holdsAll(const MusicPlaylist& list, const std::vector<std::filesystem::path>& songs) {
    return !songs.empty() && std::ranges::all_of(songs, [&](const auto& song) { return std::ranges::contains(list.entries, song); });
  }
} // namespace

std::vector<ContextMenuControlEntry> PlayerWindow::playlistEntries(const Songs& songs) const {
  std::vector<ContextMenuControlEntry> entries;
  for (const MusicPlaylist& list : m_app.m_library->playlists()) {
    const bool holds = holdsAll(list, songs);
    entries.push_back({.id = kInPlaylist + static_cast<std::int32_t>(entries.size()), .label = list.name,
                       .enabled = !holds || songs.size() == 1, .checkmark = true, .toggleState = holds ? 1 : 0});
  }
  if (!entries.empty()) {
    entries.push_back({.separator = true});
  }
  entries.push_back({.id = kNewPlaylist, .label = i18n::tr("player.playlist.new")});
  return entries;
}

bool PlayerWindow::pickPlaylist(std::int32_t id, const Songs& songs) {
  if (id == kNewPlaylist) {
    newPlaylist(songs);
    return true;
  }
  const auto& playlists = m_app.m_library->playlists();
  const auto index = static_cast<std::size_t>(id - kInPlaylist);
  if (id < kInPlaylist || index >= playlists.size()) {
    return false;
  }
  const MusicPlaylist list = playlists[index]; // a change reads them all again
  if (songs.size() == 1 && holdsAll(list, songs)) {
    const auto at = static_cast<std::size_t>(std::ranges::find(list.entries, songs.front()) - list.entries.begin());
    m_app.m_library->removeFromPlaylist(list.file, at, songs.front(), afterPlaylistChange());
    m_app.playlistsChanged();
  } else {
    Songs missing;
    std::ranges::copy_if(songs, std::back_inserter(missing), [&](const auto& song) { return !std::ranges::contains(list.entries, song); });
    if (!missing.empty()) {
      m_app.m_library->addToPlaylist(list.file, missing, afterPlaylistChange());
      m_app.playlistsChanged();
    }
  }
  return true;
}

std::function<void(bool ok)> PlayerWindow::afterPlaylistChange() {
  return [this, app = &m_app, alive = std::weak_ptr<int>(m_alive)](bool ok) {
    if (!ok && !alive.expired()) {
      toast(i18n::tr("player.playlist.save-failed"));
    }
    app->playlistsChanged();
  };
}

void PlayerWindow::songMenu(std::size_t index, float sceneX, float sceneY) {
  const Songs songs = songsOf(index);
  if (songs.empty()) {
    return;
  }
  const auto& tracks = m_app.m_library->tracks();
  const auto& albums = m_app.m_library->albums();
  const auto track = std::ranges::find(tracks, songs.front(), &MusicTrack::path);
  const auto album = track == tracks.end() ? albums.end() : std::ranges::find_if(albums, [&](const MusicAlbum& a) {
    return std::ranges::contains(a.tracks, static_cast<std::size_t>(track - tracks.begin()));
  });
  const LibraryPage page = m_libraryPane->page();
  std::vector<ContextMenuControlEntry> entries;
  entries.push_back({.id = kPlayNext, .label = i18n::tr("player.playlist.play-next"), .enabled = !mpv().state().idle});
  entries.push_back({.id = kPlayLast, .label = i18n::tr("player.playlist.play-last"), .enabled = queued()});
  entries.push_back({.label = i18n::tr("player.playlist.add-to"), .hasSubmenu = true, .children = playlistEntries(songs)});
  if (page.kind == LibraryPage::Kind::Playlist) {
    entries.push_back({.id = kTakeOut, .label = i18n::tr("player.playlist.remove")});
  }
  std::optional<LibraryPage> albumOf;
  std::optional<LibraryPage> artistOf;
  if (album != albums.end()) {
    entries.push_back({.separator = true});
    if (page.kind != LibraryPage::Kind::Album) {
      albumOf = albumPage(*m_app.m_library, *album);
      entries.push_back({.id = kGoToAlbum, .label = i18n::tr("player.playlist.go-album")});
    }
    artistOf = LibraryPage{.kind = LibraryPage::Kind::Artist, .key = album->artist};
    entries.push_back({.id = kGoToArtist, .label = i18n::tr("player.playlist.go-artist")});
  }
  m_window->openContextMenu(std::move(entries), sceneX, sceneY, [this, songs, index, albumOf, artistOf](std::int32_t id) {
    if (id == kPlayNext) {
      enqueue(songs, true);
    } else if (id == kPlayLast) {
      enqueue(songs, false);
    } else if (id == kTakeOut) {
      if (songsOf(index) == songs) { // the page may have changed under the menu
        removeFromPlaylist(index);
      }
    } else if (id == kGoToAlbum && albumOf.has_value()) {
      openLevel(*albumOf);
    } else if (id == kGoToArtist && artistOf.has_value()) {
      openLevel(*artistOf);
    } else {
      pickPlaylist(id, songs);
    }
  });
}

void PlayerWindow::playlistMenu(std::size_t index, float sceneX, float sceneY) {
  const auto& playlists = m_app.m_library->playlists();
  if (index >= playlists.size()) {
    return;
  }
  const bool any = !playlists[index].entries.empty();
  std::vector<ContextMenuControlEntry> entries;
  entries.push_back({.id = kPlay, .label = i18n::tr("player.library.play"), .enabled = any});
  entries.push_back({.id = kShuffle, .label = i18n::tr("player.library.shuffle"), .enabled = any});
  entries.push_back({.id = kPlayNext, .label = i18n::tr("player.playlist.play-next"), .enabled = any && queued()});
  entries.push_back({.id = kPlayLast, .label = i18n::tr("player.playlist.play-last"), .enabled = any && queued()});
  entries.push_back({.separator = true});
  if (!m_rail) {
    entries.push_back({.id = kRename, .label = i18n::tr("player.playlist.rename")});
  }
  entries.push_back({.id = kTrash, .label = i18n::tr("player.playlist.trash"), .danger = true});
  m_window->openContextMenu(std::move(entries), sceneX, sceneY, [this, file = playlists[index].file](std::int32_t id) {
    const auto& now = m_app.m_library->playlists();
    const auto at = static_cast<std::size_t>(std::ranges::find(now, file, &MusicPlaylist::file) - now.begin());
    if (at >= now.size()) {
      return;
    }
    if (id == kPlay || id == kShuffle) {
      playPlaylistAt(at, 0, id == kShuffle);
    } else if (id == kPlayNext || id == kPlayLast) {
      enqueue(now[at].entries, id == kPlayNext);
    } else if (id == kRename) {
      renamePlaylist(at);
    } else if (id == kTrash && m_app.m_library->trashPlaylist(file)) {
      m_app.playlistsChanged();
    }
  });
}

void PlayerWindow::newPlaylist(const Songs& songs) {
  m_app.m_library->createPlaylist(
      i18n::tr("player.playlist.new-name"), songs,
      [this, app = &m_app, alive = std::weak_ptr<int>(m_alive)](const std::optional<std::filesystem::path>& file) {
        if (!file.has_value()) {
          if (!alive.expired()) {
            toast(i18n::tr("player.playlist.save-failed"));
          }
          return;
        }
        // With its name ready to type over, once the sidebar shows it.
        app->playlistsChanged([this, alive, file = *file] {
          if (alive.expired()) {
            return;
          }
          const auto& now = m_app.m_library->playlists();
          const auto at = std::ranges::find(now, file, &MusicPlaylist::file);
          if (at != now.end()) {
            renamePlaylist(static_cast<std::size_t>(at - now.begin()));
          }
        });
      }
  );
}

void PlayerWindow::renamePlaylist(std::size_t index) {
  const auto& playlists = m_app.m_library->playlists();
  if (m_window == nullptr || m_sidebar == nullptr || index >= playlists.size()) {
    return;
  }
  InputArea* field = m_sidebar->rename(kFirstPlaylist + static_cast<int>(index), [this, file = playlists[index].file](std::optional<std::string> name) {
    if (!name.has_value()) {
      m_app.playlistsChanged();
      return;
    }
    // Only the name of the file changes hands here: the pages of the old one follow it.
    m_app.m_library->renamePlaylist(
        file, *name,
        [this, app = &m_app, alive = std::weak_ptr<int>(m_alive), file](const std::optional<std::filesystem::path>& renamed) {
          if (!renamed.has_value()) {
            if (!alive.expired()) {
              toast(i18n::tr("player.playlist.save-failed"));
            }
          } else if (*renamed != file) {
            app->playlistMoved(file, *renamed);
          }
          app->playlistsChanged();
        }
    );
  });
  if (field != nullptr) {
    m_window->input().setFocus(field);
    m_window->invalidate();
  }
}

void PlayerWindow::removeFromPlaylist(std::size_t index) {
  if (m_libraryPane == nullptr || m_libraryPane->page().kind != LibraryPage::Kind::Playlist) {
    return;
  }
  const std::filesystem::path* song = m_libraryPane->songAt(index);
  if (song != nullptr) {
    m_app.m_library->removeFromPlaylist(m_libraryPane->page().key, index, *song, afterPlaylistChange());
    m_app.playlistsChanged(); // the next click is on what the list holds now
  }
}

void PlayerWindow::moveInPlaylist(std::size_t from, std::size_t to) {
  if (m_libraryPane == nullptr || m_libraryPane->page().kind != LibraryPage::Kind::Playlist) {
    return;
  }
  const std::filesystem::path* song = m_libraryPane->songAt(from);
  if (song != nullptr) {
    m_app.m_library->moveInPlaylist(m_libraryPane->page().key, from, to, *song, afterPlaylistChange());
    m_app.playlistsChanged();
  }
}

// Where the strip of a narrow window has the search field's place.
std::unique_ptr<Node> PlayerWindow::buildSearchIcon(float scale) {
  const float pad = Tokens::componentSidebarPadding * scale;
  auto place = ui::column({.align = FlexAlign::Stretch});
  place->setPadding(pad, pad, 0.0F, pad);
  auto row = std::make_unique<StatusRow>(scale);
  row->setMinHeight(Tokens::sizeControlL * scale);
  row->setPadding(0.0F, Tokens::componentSidebarRowInset * scale);
  row->setRadius(Style::scaledRadius(Tokens::componentSidebarRowRadius, scale));
  row->setRail(true);
  row->setData({.symbol = "search", .name = i18n::tr("player.search.placeholder")});
  // Not in the click itself: the sidebar takes the place of the strip, and this row goes with that.
  row->setOnClick([this] { DeferredCall::callLaterIfAlive(m_alive, [this] { focusSearch(); }); });
  place->addChild(std::move(row));
  return place;
}

std::unique_ptr<Node> PlayerWindow::buildSearch(float scale) {
  const float pad = Tokens::componentSidebarPadding * scale;
  auto row = ui::column({.align = FlexAlign::Stretch});
  row->setPadding(pad, pad, 0.0F, pad);
  row->addChild(ui::searchCapsule({
      .out = &m_searchInput,
      .placeholder = i18n::tr("player.search.placeholder"),
      .height = Tokens::sizeControlL,
      .scale = scale,
      .value = m_query,
      .clearButton = true,
      .onChange = [this](const std::string& text) { searchLibrary(text); },
      .onSubmit = [this](const std::string& text) { playFound(text, 0); },
      .onKeyEvent = [this](std::uint32_t sym, std::uint32_t) {
        if (KeySymbol::isEscape(sym) && !m_query.empty()) {
          m_searchInput->setValue("");
          searchLibrary("");
          return true;
        }
        if (KeySymbol::isEscape(sym)) {
          return m_window->closeSidebarOverlay();
        }
        if (KeySymbol::isDown(sym) && m_libraryPage != nullptr) {
          m_window->input().setKeyboardFocus(m_libraryPage->focusArea());
          m_libraryPage->syncFocus();
          return true;
        }
        return false;
      },
  }));
  // A rebuild hands the keyboard focus to the new field by this key.
  m_searchInput->inputArea()->setTabFocusKey("player.search");
  return row;
}

void PlayerWindow::focusSearch() {
  m_window->revealSidebar();
  if (m_searchInput != nullptr) {
    m_window->input().setFocus(m_searchInput->inputArea());
  }
}

void PlayerWindow::searchLibrary(const std::string& text) {
  m_query = text;
  if (text.find_first_not_of(" \t") == std::string::npos) {
    const bool shown = isSearch(shownLevel());
    std::erase_if(m_levels, isSearch);
    std::erase_if(m_forward, isSearch);
    if (m_levels.empty()) {
      m_levels.push_back({.page = startPage()});
    }
    if (shown) {
      swapPage();
    } else if (m_sidebar != nullptr) {
      m_sidebar->select(shownRow());
    }
    return;
  }
  LibraryPage page{.kind = LibraryPage::Kind::Search, .key = text};
  if (!isSearch(shownLevel())) {
    openLevel(std::move(page));
    return;
  }
  dropEmptyNowPlaying();
  m_levels.back() = {.page = std::move(page)};
  m_forward.clear();
  swapPage();
}

void PlayerWindow::syncSearch() {
  const auto newest = std::ranges::find_if(m_levels.rbegin(), m_levels.rend(), isSearch);
  const std::string wanted = newest != m_levels.rend() ? newest->page->key : std::string();
  if (m_query != wanted) {
    m_query = wanted;
  }
  if (m_searchInput != nullptr && m_searchInput->value() != wanted) {
    m_searchInput->setValue(wanted);
  }
}

void PlayerWindow::playFound(const std::string& query, std::size_t index) {
  std::vector<std::string> paths;
  for (const std::size_t i : m_app.m_library->search(query).songs) {
    paths.push_back(m_app.m_library->tracks()[i].path.string());
  }
  if (paths.empty()) {
    if (const auto videos = m_app.m_videos->search(query); !videos.empty()) {
      watch(videos.front()->path);
    }
    return;
  }
  playQueue(std::move(paths), false, index, i18n::tr("player.up-next.search", "query", query));
}

bool PlayerWindow::libraryBack() {
  if (!canGoBack()) {
    return false;
  }
  if (m_cut != nullptr) {
    leaveCut();
    return true;
  }
  if (mpv().state().hasVideo) {
    leaveVideo();
    return true;
  }
  dropEmptyNowPlaying();
  m_forward.push_back(std::move(m_levels.back()));
  m_levels.pop_back();
  kLog.debug("library back");
  swapPage();
  return true;
}

void PlayerWindow::libraryForward() {
  if (!canGoForward()) {
    return;
  }
  dropEmptyNowPlaying();
  m_levels.push_back(std::move(m_forward.back()));
  m_forward.pop_back();
  kLog.debug("library forward");
  swapPage();
}

void PlayerWindow::openLevel(LibraryPage page) {
  dropEmptyNowPlaying();
  kLog.debug("library open {}", static_cast<int>(page.kind));
  m_levels.push_back({.page = std::move(page)});
  m_forward.clear();
  swapPage();
}

void PlayerWindow::swapPage() {
  if (m_libraryPage != nullptr) {
    m_libraryPage->savePlace();
  }
  if (m_window == nullptr) {
    return;
  }
  syncSearch();
  if (m_sidebar != nullptr) {
    m_sidebar->select(shownRow());
    m_window->invalidate();
  }
  if (std::exchange(m_swapQueued, true)) {
    return;
  }
  // The page that leaves can be the one whose row or button asked for this.
  DeferredCall::callLaterIfAlive(m_alive, [this] {
    m_swapQueued = false;
    if (m_window != nullptr && m_pane != nullptr) {
      m_window->updateInPlace([this](Renderer&) { fillPane(); });
      m_window->refreshNavigation();
    }
  });
}

bool PlayerWindow::heldSwitch(const KeyboardEvent& event) const {
  if (!event.pressed || !event.repeat) {
    return false;
  }
  constexpr std::array kGoesOn{std::string_view("player.back"), std::string_view("player.forward"), std::string_view("player.volume-up"),
                               std::string_view("player.volume-down")};
  const AppCommand* command = m_app.commands().holder({.sym = event.sym, .modifiers = event.modifiers});
  return command != nullptr && !std::ranges::contains(kGoesOn, std::string_view(command->id));
}

bool PlayerWindow::libraryKey(const KeyboardEvent& event) {
  if (m_cut != nullptr) {
    takeEarlyKeys(); // it can leave the cutting
  }
  if (m_cut != nullptr) {
    return cutKey(event);
  }
  const InputArea* focus = m_window->input().focusedArea();
  bool taken = false;
  const bool typing = focus != nullptr && focus->textInputClient() != nullptr && (event.modifiers & KeyMod::Ctrl) == 0;
  if (!typing && heldSwitch(event)) {
    return true;
  }
  if (LyricsView* lyrics = m_nowPage != nullptr ? m_nowPage->lyrics() : nullptr; lyrics != nullptr && focus == lyrics->focusArea()) {
    taken = lyrics->onKey(event);
    if (taken) {
      m_window->invalidate();
    }
    return taken;
  }
  if (m_queuePane != nullptr && focus == m_queuePane->focusArea()) {
    taken = m_queuePane->onKey(event);
    if (taken) {
      m_window->input().setKeyboardFocus(m_queuePane->focusArea());
      m_queuePane->syncFocus();
      m_window->invalidate();
    }
    return taken;
  }
  if (m_sidebar != nullptr && focus == m_sidebar->focusArea()) {
    taken = m_sidebar->onKey(event);
  } else if (m_libraryPage != nullptr && (focus == nullptr || m_libraryPage->holdsFocus(focus))) {
    taken = m_libraryPage->onKey(event);
    if (taken) {
      m_window->input().setKeyboardFocus(m_libraryPage->focusArea());
      m_libraryPage->syncFocus();
    }
  }
  if (taken) {
    m_window->invalidate();
  }
  return taken;
}

void PlayerWindow::playAlbumAt(std::size_t album, std::size_t index) {
  const auto& albums = m_app.m_library->albums();
  if (album >= albums.size()) {
    return;
  }
  std::vector<std::string> paths;
  for (const std::size_t i : albums[album].tracks) {
    paths.push_back(m_app.m_library->tracks()[i].path.string());
  }
  playQueue(std::move(paths), true, index, albums[album].title);
}

void PlayerWindow::playQueue(std::vector<std::string> paths, bool albumGain, std::size_t start, std::string source, bool shuffled) {
  if (paths.empty() || !mpv().initialize()) {
    return;
  }
  restoreSubtitleStyle();
  restoreVolume();
  saveResume();
  m_resume = {};
  m_clips.clear();
  m_folderRequest.cancel();
  m_folder = {};
#if defined(__APPLE__)
  if (!m_app.loop().renderContext().ensureGl()) {
    return;
  }
  if (!placeVideo() && !std::ranges::all_of(paths, [](const std::string& path) {
        return MusicLibrary::hasAudioExtension(path);
      })) {
    return;
  }
#else
  placeVideo();
#endif
  if (shuffled) {
    start = std::uniform_int_distribution<std::size_t>(0, paths.size() - 1)(m_random);
  }
  m_queue.start(std::move(paths), std::move(source));
  m_queueAt = shuffled ? m_queue.shuffle(true, start, m_random) : std::min(start, m_queue.items().size() - 1);
  m_queueAlbumGain = albumGain;
  // The page stays: the bar says what plays. An idle player's own page is the one that shows now.
  dropEmptyNowPlaying();
  mpv().loadList(m_queue.paths(), albumGain, m_queueAt, shuffled);
  if (m_app.state().get<bool>("/player/repeat-music", false)) {
    mpv().setRepeat(MpvPlayer::Repeat::All);
  }
  queueChanged();
  // The first track of an idle player brings the bar: the idle change rebuilds the window.
  if (m_libraryPage != nullptr) {
    m_libraryPage->savePlace();
  }
}

void PlayerWindow::fillPane() {
  const float s = m_window->uiScale();
  const MpvPlayer::State& st = mpv().state();
  const bool focused = m_libraryPage != nullptr && m_libraryPage->holdsFocus(m_window->input().focusedArea());
  m_libraryPage = nullptr;
  m_libraryPane = nullptr;
  m_nowPage = nullptr;
  if (m_page != nullptr) {
    const auto old = m_pane->removeChild(std::exchange(m_page, nullptr));
    m_window->input().forgetDetached(); // while the page still lives
    m_syncHover = true;
  }
  std::unique_ptr<Node> page;
  if (m_pip != nullptr) {
    auto away = ui::column({.align = FlexAlign::Center, .justify = FlexJustify::Center, .gap = Style::spaceSm * s,
                            .flexGrow = 1.0F});
    away->setFill(colorSpecFromRole(ColorRole::SolidRegular));
    away->addChild(ui::glyph({.glyph = std::string("picture-in-picture"), .glyphSize = Tokens::componentEmptySymbol * s,
                              .color = colorSpecFromRole(ColorRole::Label3)}));
    away->addChild(ui::label({.text = i18n::tr("player.pip.playing"), .fontSize = Style::fontSizeBody * s,
                              .color = colorSpecFromRole(ColorRole::Label2)}));
    page = std::move(away);
  } else if (libraryShown() && shownLevel().page.has_value()) {
    page = shownLevel().page->kind == LibraryPage::Kind::Home ? buildHome(s) : buildLibrary(s);
  } else if (!st.idle && !st.hasVideo) {
    page = buildNowPlaying(s);
  } else if (st.idle) {
    page = buildEmpty(s);
  }
  if (page == nullptr) {
    return;
  }
  m_page = m_pane->addChild(std::move(page));
  if (m_libraryPage != nullptr && (std::exchange(shownLevel().place->focused, false) || focused)) {
    m_window->input().setFocus(m_libraryPage->focusArea());
  }
}

std::unique_ptr<Node> PlayerWindow::buildLibrary(float s) {
  const LibraryLevel& level = shownLevel();
  const LibraryPage& page = *level.page;
  const std::size_t item = pageIndex(*m_app.m_library, page).value_or(0);
  LibraryPane::Host host{
      .open = [this](LibraryPage next) { openLevel(std::move(next)); },
      .play = [this, kind = page.kind, item, query = page.kind == LibraryPage::Kind::Search ? page.key : std::string()](std::size_t index) {
        if (kind == LibraryPage::Kind::Album) {
          playAlbumAt(item, index);
        } else if (kind == LibraryPage::Kind::Songs) {
          playSongsAt(index);
        } else if (kind == LibraryPage::Kind::Search) {
          playFound(query, index);
        } else {
          playPlaylistAt(item, index);
        }
      },
      .playAlbum = [this](const LibraryPage& album) { playAlbumOf(album); },
      .shuffle = [this, kind = page.kind, item] {
        if (kind == LibraryPage::Kind::Playlist) {
          playPlaylistAt(item, 0, true);
        } else {
          playAlbumShuffled(item);
        }
      },
      .watch = [this](const std::filesystem::path& video) { watch(video); },
      .menu = [this](std::size_t index, float x, float y) {
        if (const std::filesystem::path* video = m_libraryPane->videoAt(index)) {
          videoMenu(*video, x, y);
        } else if (const auto playlist = m_libraryPane->playlistAt(index)) {
          playlistMenu(*playlist, x, y);
        } else {
          songMenu(index, x, y);
        }
      },
      .collect = [this](std::optional<std::size_t> index, const Node& button) {
        float x = 0.0F;
        float y = 0.0F;
        Node::mapToScene(&button, 0.0F, button.height(), x, y);
        const Songs songs = songsOf(index);
        m_window->openContextMenu(playlistEntries(songs), x, y, [this, songs](std::int32_t id) { pickPlaylist(id, songs); },
                                  AppWindow::ContextMenuOrigin::Button);
      },
      .remove = [this](std::size_t index) { removeFromPlaylist(index); },
      .move = [this](std::size_t from, std::size_t to) { moveInPlaylist(from, to); },
  };
  auto pane = std::make_unique<LibraryPane>(m_app.media(), page, level.place, std::move(host), s);
  pane->setFlexGrow(1.0F);
  m_libraryPage = m_libraryPane = pane.get();
  syncPlayingRow();
  return pane;
}

void PlayerWindow::syncPlayingRow() {
  const MpvPlayer::State& st = mpv().state();
  if (m_libraryPane != nullptr
      && m_libraryPane->setPlaying(st.idle ? std::string_view() : std::string_view(st.path), st.paused || st.eof)) {
    m_window->invalidate();
  }
}

std::unique_ptr<Node> PlayerWindow::buildEmpty(float s) {
  auto empty = ui::emptyState({.glyph = "movie", .title = i18n::tr("player.empty.title"), .body = i18n::tr("player.empty.hint"),
                               .action = ui::button({.text = i18n::tr("player.empty.open"), .onClick = [this] { chooseFiles(); }}),
                               .scale = s});
  empty->setFill(colorSpecFromRole(ColorRole::SolidRegular));
  return empty;
}

void PlayerWindow::chooseFiles() {
  if (m_chooser == nullptr) {
    m_chooser = std::make_unique<desk::FileChooser>(m_app.bus());
  }
  m_window->exportHandle([this](const std::string& parent) {
    if (m_window == nullptr || m_chooser == nullptr) {
      return;
    }
    m_chooser->openFiles(parent, i18n::tr("player.empty.open-title"), [this](std::vector<std::filesystem::path> files) {
      if (files.empty() || m_window == nullptr) {
        return;
      }
      std::vector<std::string> paths;
      paths.reserve(files.size());
      for (const auto& file : files) {
        paths.push_back(file.string());
      }
      m_app.cancelOpen();
      play(paths);
    });
  });
}

void PlayerWindow::playAlbumShuffled(std::size_t album) {
  const auto& albums = m_app.m_library->albums();
  if (album >= albums.size()) {
    return;
  }
  std::vector<std::string> paths;
  for (const std::size_t i : albums[album].tracks) {
    paths.push_back(m_app.m_library->tracks()[i].path.string());
  }
  playQueue(std::move(paths), true, 0, albums[album].title, true);
}

void PlayerWindow::playSongsAt(std::size_t index) {
  std::vector<std::string> paths;
  for (const std::size_t i : m_app.m_library->songs()) {
    paths.push_back(m_app.m_library->tracks()[i].path.string());
  }
  playQueue(std::move(paths), false, index, i18n::tr("player.library.songs"));
}

const MusicTrack* PlayerWindow::playingTrack() const { return trackOf(mpv().state().path); }

const MusicTrack* PlayerWindow::trackOf(const std::string& path) const {
  return m_app.m_library != nullptr ? m_app.m_library->findTrack(path) : nullptr;
}

void PlayerWindow::readLoose(const std::string& path) {
  // A local file outside the library: its tags and its cover are looked up once per file (headers only) on a worker,
  // where the look at it can hang and the cover cache is written. A URL never is: an http read has no timeout.
  if (m_loosePath == path || !path.starts_with('/')) {
    return;
  }
  m_loosePath = path;
  m_loose = {};
  BlockingPool::instance().run<Loose>(
      path, m_alive,
      [path, cache = std::filesystem::path(g_get_user_cache_dir()) / "andromeda/player/art"] {
        Loose found;
        std::error_code localError;
        if (std::filesystem::is_regular_file(path, localError) && MusicLibrary::readTags(path, found.track)) {
          MusicAlbum single{.title = found.track.album, .artist = found.track.artist, .tracks = {0}};
          MusicLibrary::findArt(single, {found.track}, cache);
          found.art = single.art;
        }
        return found;
      },
      [this, path](Loose found) {
        if (m_loosePath != path) {
          return;
        }
        m_loose = std::move(found);
        nowPlayingChanged();
      }
  );
}

// Tags or a cover arrived after the file started, or the library was read again.
void PlayerWindow::nowPlayingChanged() {
  m_nowStale = true;
  if (m_nowPage != nullptr) {
    m_window->updateInPlace([this](Renderer&) { syncNowPlaying(); });
  }
#if !defined(__APPLE__)
  if (m_app.m_selected == this && m_app.m_mpris != nullptr) {
    m_app.m_mpris->update(false);
  }
#endif
}

const NowPlaying& PlayerWindow::nowPlaying() {
  const MpvPlayer::State& st = mpv().state();
  // The kind of file is known with its length: a video outside the library is not searched for music tags.
  const bool music = !st.idle && !st.hasVideo && st.duration > 0.0;
  if (!m_nowStale && st.path == m_nowFor.path && st.title == m_nowFor.title && music == m_nowFor.music) {
    return m_now;
  }
  m_nowStale = false;
  m_nowFor = {.path = st.path, .title = st.title, .music = music};
  m_now = {.title = st.title};
  if (const MusicTrack* track = playingTrack()) {
    // mpv's media-title arrives after the path: the tag title is known already.
    m_now.title = !track->title.empty() ? track->title : st.title;
    m_now.artist = track->artist;
    m_now.album = track->album;
    m_now.track = track->track;
    if (const MusicAlbum* album = m_app.m_library->albumOf(*track)) {
      m_now.art = album->art;
    }
  }
  if (music && m_now.art.empty()) {
    readLoose(st.path);
    if (m_loosePath == st.path) {
      m_now.art = m_loose.art;
      if (m_now.artist.empty() && m_now.album.empty()) {
        m_now.artist = m_loose.track.artist;
        m_now.album = m_loose.track.album;
        m_now.track = m_loose.track.track;
      }
    }
  }
  return m_now;
}

std::unique_ptr<Slider> PlayerWindow::buildSeek(float scale, bool compact) {
  const auto& st = mpv().state();
  auto seek = ui::slider({
      .out = &m_seek,
      .minValue = 0.0,
      .maxValue = 1.0,
      .step = 0.0,
      .value = st.progress().fraction(),
      .enabled = st.canScrub(),
      .onDragEnd = [this] {
        if (m_seek != nullptr && mpv().state().canScrub()) {
          m_shownProgress.reset();
          mpv().seekTo(m_seek->value() * mpv().state().duration);
          updateTransport();
        }
        showControls();
      },
  });
  if (compact) {
    seek->setFlexGrow(1.0F);
  } else {
    seek->setTrackHeight(Tokens::spaceP4 * scale);
    seek->setThumbSize(Tokens::spaceP12 * scale);
    seek->setControlHeight(Tokens::spaceP16 * scale);
    seek->setColors(ColorRole::Label1, ColorRole::Fill3);
  }
  return seek;
}

void PlayerWindow::syncTimeline() {
  const auto& st = mpv().state();
  if (m_previewSecond >= 0 && (!st.canScrub() || !st.media.current(m_previewMedia))) {
    previewAt(std::nullopt);
  }
  if (m_seek == nullptr || !m_immersive) {
    return;
  }
  if (m_timelineDuration != st.duration || m_chapterRevision != st.chapterRevision) {
    if (m_previewSecond >= 0) {
      previewAt(std::nullopt);
    }
    m_timelineDuration = st.duration;
    m_chapterRevision = st.chapterRevision;
    std::vector<float> cuts;
    if (st.duration > 0.0) {
      cuts.reserve(st.chapters.size());
      for (const auto& chapter : st.chapters) {
        cuts.push_back(static_cast<float>(chapter.start / st.duration));
      }
    }
    m_seek->setSections(std::move(cuts), Tokens::spaceP4 * m_window->uiScale());
    m_window->invalidate();
  }
  if (!m_controlsVisible || m_seek->dragging() || mpv().seekPending()) {
    return;
  }
  const double fraction = st.duration > 0.0 ? std::clamp(st.bufferedUntil() / st.duration, 0.0, 1.0) : 0.0;
  const auto end = static_cast<int>(std::round(fraction * m_seek->width()));
  if (m_bufferPixel != end) {
    m_bufferPixel = end;
    m_seek->setBuffered(static_cast<float>(fraction));
    m_window->invalidate();
  }
}

void PlayerWindow::previewAt(std::optional<double> position) {
  const auto& st = mpv().state();
  if (!position || !st.canScrub() || !st.canSeekTo(*position * st.duration) || m_cue == nullptr || m_window == nullptr
      || m_pip != nullptr || !m_controlsVisible) {
    m_previewDelay.stop();
    m_preview.cancel();
    m_previewQueued = false;
    m_previewSecond = -1;
    if (m_cue != nullptr && m_cue->visible() && m_window != nullptr) {
      m_cue->setVisible(false);
      m_window->invalidate();
    }
    return;
  }
  const float s = m_window->uiScale();
  const float x = m_seek->x() + m_seek->xAt(static_cast<float>(*position)) - m_cue->width() * 0.5F;
  m_cue->setPosition(std::clamp(x, 0.0F, m_controlsBar->width() - m_cue->width()), -m_cue->height() - Tokens::spaceP20 * s);
  m_cue->setVisible(true);
  m_window->invalidate();
  const double seconds = *position * st.duration;
  const auto second = static_cast<int>(std::clamp(seconds, 0.0, static_cast<double>(std::numeric_limits<int>::max())));
  if (m_previewSecond == second && st.media.current(m_previewMedia)) {
    return;
  }
  m_previewSecond = second;
  m_previewMedia = st.media.ticket();
  m_preview.cancel();
  m_previewDelay.stop();
  m_previewQueued = false;
  m_cueImage->setVisible(false);
  const auto it = std::ranges::upper_bound(st.chapters, seconds, {}, &MpvPlayer::Chapter::start);
  std::string text = clock(seconds);
  if (it != st.chapters.begin() && !std::prev(it)->title.empty()) {
    text += " · " + std::prev(it)->title;
  }
  m_cueText->setText(text);
  if (!st.path.starts_with('/') || st.width <= 0 || st.height <= 0 || st.width > 3840 || st.height > 3840
      || st.width * st.height > 3840 * 2160 || seconds >= st.duration || m_cue->y() + m_controlsBar->y() < 0.0F) {
    return;
  }
  m_previewDelay.start(std::chrono::milliseconds(Tokens::motionLoadingDelayMs), [this] {
    m_previewQueued = true;
    requestThumbnail();
  });
}

void PlayerWindow::requestThumbnail() {
  const auto& st = mpv().state();
  if (!m_previewQueued || m_previewBusy || m_previewSecond < 0 || !st.media.current(m_previewMedia)
      || m_cueImage == nullptr || !m_controlsVisible || m_pip != nullptr) {
    return;
  }
  m_previewBusy = true;
  m_previewQueued = false;
  const auto ticket = m_preview.begin();
  const int width = static_cast<int>(std::round(Tokens::componentPlayerPreviewWidth));
  const int height = static_cast<int>(std::round(Tokens::componentPlayerPreviewHeight));
  BlockingPool::instance().run<std::vector<std::uint8_t>>(
      st.path, m_alive,
      [path = st.path, second = m_previewSecond, width, height] { return MpvPlayer::preview(path, second, width, height); },
      [this, ticket, width, height](std::vector<std::uint8_t> pixels) {
        m_previewBusy = false;
        if (!pixels.empty() && m_window != nullptr && m_cueImage != nullptr && m_preview.current(ticket)
            && mpv().state().media.current(m_previewMedia) && m_controlsVisible && m_pip == nullptr) {
          m_window->updateInPlace([&](Renderer& renderer) {
            m_cueImage->setVisible(m_cueImage->setSourceRaw(
                renderer, pixels.data(), pixels.size(), width, height, width * 4, PixmapFormat::RGBA));
          });
        }
        requestThumbnail();
      });
}

void PlayerWindow::syncCaptionPosition() {
  MpvPlayer& engine = m_cut != nullptr ? m_cut->preview.engine() : mpv();
  if (videoShown() && m_window != nullptr && m_controlsBar != nullptr
      && (m_controlsVisible || m_controlsMix > 0.0F)) {
    const float height = m_window->contentRect().height;
    if (height > 0.0F) {
      const float above = m_controlsBar->y() - Tokens::spaceP8 * m_window->uiScale();
      engine.setSubtitleCeiling(static_cast<int>(std::floor(100.0F * above / height)));
      return;
    }
  }
  engine.setSubtitleCeiling();
}

void PlayerWindow::syncCapsuleGlass(bool moving) {
  auto* surface = m_window != nullptr ? m_window->surface() : nullptr;
  if (surface == nullptr) {
    return;
  }
#if defined(__APPLE__)
  if (m_capsuleContents != nullptr && m_pip == nullptr && !Style::reduceTransparency()) {
    GlassRect rect{.width = m_controlsBar->width(), .height = m_controlsBar->height()};
    Node::mapToScene(m_controlsBar, 0.0F, 0.0F, rect.x, rect.y);
    const float radius = Style::scaledRadius(Tokens::radiusR16, m_window->uiScale());
    if (surface->setInWindowGlass(*m_capsuleContents, rect, radius, m_controlsMix)) {
      m_capsuleFill->setVisible(false);
      return;
    }
  }
  surface->clearInWindowGlass();
#endif
  if (m_capsuleFill == nullptr || m_pip != nullptr || Style::reduceTransparency() || !surface->supportsPopupGlassMotion()) {
    if (!moving) {
      surface->clearGlassCard();
      if (m_capsuleFill != nullptr) {
        m_capsuleFill->setVisible(true);
      }
    }
    return;
  }
  // The same spring drives content and compositor glass. Older compositors keep the in-scene tint instead.
  GlassRect rect{.width = m_controlsBar->width(), .height = m_controlsBar->height()};
  Node::mapToScene(m_controlsBar, 0.0F, 0.0F, rect.x, rect.y);
  const bool cut = m_cut != nullptr;
  const float radius = Style::scaledRadius(cut ? Tokens::radiusR24 : Tokens::radiusR16, m_window->uiScale());
  if (moving) {
    surface->moveGlassCard(rect, radius, m_controlsMix);
    return;
  }
  const bool tinted = surface->setGlassCard(GlassCard{
      .rect = rect, .radius = radius, .material = cut ? Style::glassMaterial(glass::Kind::Tooltip) : Style::islandGlass(), .opacity = m_controlsMix,
      .node = m_controlsBar, .role = cut ? glass::Role::Tip : glass::Role::Bar, .inkRoot = m_controlsBar});
  m_capsuleFill->setVisible(!tinted);
}

void PlayerWindow::updateCapsule() {
  const auto& st = mpv().state();
  bool changed = false;
  const bool hasChapters = st.canSeek() && !st.chapters.empty();
  if (m_chaptersButton->enabled() != hasChapters) {
    m_chaptersButton->setEnabled(hasChapters);
    changed = true;
  }
  if (!m_volumeSlider->dragging() && std::round(st.volume) != m_volumeSlider->value()) {
    m_volumeSlider->setValue(st.volume);
    changed = true;
  }
  if (m_volumeButton->glyph()->setGlyph(st.muted || st.volume <= 0.0 ? "volume-off" : "volume") || changed) {
    m_window->invalidate();
  }
}

std::unique_ptr<Node> PlayerWindow::buildCapsule(float scale, float width, float height) {
  const auto& st = mpv().state();
  const float w = Tokens::componentPlayerCapsuleWidth * scale;
  const float button = Tokens::sizeControlM * scale;
  const float inset = Tokens::spaceP12 * scale;
  const float pad = Tokens::spaceP8 * scale;
  const float gap = Tokens::spaceP4 * scale;
  const float scrub = Tokens::spaceP16 * scale;
  const float h = 2.0F * pad + scrub + gap + button;
  const float text = Tokens::typeFootnote.size * scale;
  auto capsule = ui::inputArea({.x = (width - w) / 2.0F, .y = height - Tokens::spaceP24 * scale - h,
                                 .width = w, .height = h, .opacity = m_controlsMix,
                                 .visible = m_controlsVisible || m_controlsMix > 0.0F, .hitTestVisible = m_controlsVisible,
                                 .onMotion = [this](const auto&) { showControls(); }});
  m_controlsBar = capsule.get();
  capsule->addChild(ui::box({.out = &m_capsuleFill, .radius = Style::scaledRadius(Tokens::radiusR16, scale), .width = w, .height = h,
                             .configure = [](Box& box) { box.setGlassFill(glass::Kind::Shape); }}));
  auto seek = buildSeek(scale, false);
  seek->setSize(w - 2.0F * inset, scrub);
  seek->setPosition(inset, pad);
  syncTimeline();
  seek->setOnPreview([this](std::optional<double> value) { previewAt(value); });
#if defined(__APPLE__)
  // Keep the preview outside the small native material. The live controls stay in the input tree.
  auto foreground = ui::node({.out = &m_capsuleContents, .width = w, .height = h});
  auto* controls = foreground.get();
  capsule->addChild(std::move(foreground));
#else
  auto* controls = capsule.get();
#endif
  controls->addChild(std::move(seek));
  const float iw = Tokens::componentPlayerPreviewWidth * scale;
  const float ih = Tokens::componentPlayerPreviewHeight * scale;
  const float labelHeight = Tokens::sizeControlS * scale;
  auto cue = ui::node({.out = &m_cue, .width = iw, .height = ih + gap + labelHeight, .visible = false, .hitTestVisible = false});
  auto image = std::make_unique<Image>();
  m_cueImage = image.get();
  image->setSize(iw, ih);
  image->setRadius(Style::scaledRadius(Tokens::radiusR8, scale));
  image->setVisible(false);
  cue->addChild(std::move(image));
  auto caption = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .paddingH = pad,
                           .fill = colorSpecFromRole(materialRole(), Style::islandGlass().tint),
                           .radius = Style::scaledRadius(Tokens::radiusR8, scale), .width = iw, .height = labelHeight});
  caption->setPosition(0.0F, ih + gap);
  caption->addChild(ui::label({.out = &m_cueText, .fontSize = text, .fontFeatures = "tnum", .maxWidth = iw - pad * 2.0F,
                                .maxLines = 1, .textAlign = TextAlign::Center, .ellipsize = TextEllipsize::End}));
  cue->addChild(std::move(caption));
  capsule->addChild(std::move(cue));
  auto row = ui::row({.align = FlexAlign::Center, .gap = gap, .width = w - 2.0F * inset, .height = button});
  row->setPosition(inset, pad + scrub + gap);
  const auto add = [&](Button** out, const char* glyph, std::string tooltip, std::function<void()> action,
                       std::string label = {}, bool enabled = true) {
    const bool named = !label.empty();
    row->addChild(ui::button({.out = out, .text = named ? std::optional(std::move(label)) : std::nullopt, .glyph = glyph,
                              .fontSize = text, .glyphSize = Tokens::sizeSymbolL * scale, .controlHeight = button,
                              .enabled = enabled, .variant = ButtonVariant::Ghost, .tooltip = std::move(tooltip),
                              .minWidth = button, .paddingV = 0.0F, .paddingH = named ? pad : 0.0F, .gap = gap,
                              .radius = button / 2.0F, .height = button, .onClick = std::move(action)}));
  };
  const bool queue = st.queueCount > 1;
  if (queue) {
    add(nullptr, "player-skip-back", i18n::tr("player.commands.player-previous"), [this] { mpv().previous(); });
  }
  add(nullptr, "rewind-backward-10", i18n::tr("player.commands.player-back"), [this] { mpv().seekBy(-10.0); });
  add(&m_playButton, st.paused || st.eof ? "player-play-filled" : "player-pause-filled",
      i18n::tr("player.commands.player-play-pause"), [this] { mpv().togglePause(); });
  add(nullptr, "rewind-forward-10", i18n::tr("player.commands.player-forward"), [this] { mpv().seekBy(10.0); });
  if (queue) {
    add(&m_nextButton, "player-skip-forward", i18n::tr("player.commands.player-next"), [this] { mpv().next(); }, {},
        st.queuePos + 1 < st.queueCount);
  }
  row->addChild(ui::node({.width = gap}));
  row->addChild(ui::label({.out = &m_time, .text = clock(st.progress().elapsed()), .fontSize = text, .fontFeatures = "tnum"}));
  row->addChild(ui::label({.out = &m_remaining, .text = "/ " + clock(st.duration), .fontSize = text, .fontFeatures = "tnum",
                           .color = colorSpecFromRole(ColorRole::Label2)}));
  row->addChild(ui::node({.flexGrow = 1.0F}));
  add(&m_volumeButton, st.muted || st.volume <= 0.0 ? "volume-off" : "volume", i18n::tr("player.commands.player-mute"),
      [this] { mpv().toggleMute(); });
  row->addChild(ui::slider({
      .out = &m_volumeSlider, .minValue = 0.0, .maxValue = 130.0, .step = 1.0, .value = st.volume,
      .trackHeight = gap, .thumbSize = inset, .controlHeight = button, .wheelAdjustEnabled = true,
      .width = Tokens::componentPlayerVolumeWidth * scale,
      .onValueChanged = [this](double value) {
        if (m_volumeText != nullptr) {
          m_volumeText->setText(std::format("{:.0f}%", value));
        }
      },
      .onDragEnd = [this] {
        if (m_volumeSlider != nullptr) {
          mpv().setVolume(m_volumeSlider->value());
        }
        showControls();
      },
      .configure = [](Slider& slider) { slider.setColors(ColorRole::Label1, ColorRole::Fill3); },
  }));
  row->addChild(ui::label({.out = &m_volumeText, .text = std::format("{:.0f}%", st.volume),
                           .fontSize = text, .fontFeatures = "tnum", .width = Tokens::sizeControlL * scale}));
  row->addChild(ui::node({.flexGrow = 1.0F}));
  add(&m_tracksButton, "badge-cc", i18n::tr("player.tracks.title"), [this] { openTracks(); }, i18n::tr("player.transport.tracks"));
  m_tracksButton->setHoveredVisual(m_window->popoverOpen() && m_upNext == nullptr);
  if (queue) {
    add(&m_upNextButton, "stack-2", i18n::tr("player.up-next.title"), [this] { toggleUpNext(); });
    m_upNextButton->setHoveredVisual(m_upNext != nullptr);
  }
  add(&m_chaptersButton, "list", i18n::tr("player.transport.chapters"), [this] { openChapters(); }, {}, st.canSeek() && !st.chapters.empty());
  add(&m_moreButton, "adjustments", i18n::tr("player.transport.more"), [this] { openPlayback(); });
  if (canCut()) {
    add(nullptr, "scissors", i18n::tr("player.cut.title"), [this] { startCut(); });
  }
  add(nullptr, "picture-in-picture", i18n::tr("player.commands.view-pip"), [this] { requestPip(); });
  add(nullptr, m_window->fullscreen() ? "minimize" : "maximize", i18n::tr("player.commands.view-fullscreen"),
      [this] { toggleFullscreen(); });
  controls->addChild(std::move(row));
  return capsule;
}

std::unique_ptr<Node> PlayerWindow::buildContent(Renderer& renderer, float width, float height) {
  if (m_pendingOpen) {
    return ui::node({.width = width, .height = height});
  }
  const float s = m_window->uiScale();
  const MpvPlayer::State& st = mpv().state();
  clearTransport();
  if (m_cut != nullptr) {
    return buildCut(renderer, width, height);
  }
  m_immersive = videoShown() && width >= (Tokens::componentPlayerCapsuleWidth + Tokens::spaceP24) * s;
  if (m_pip == nullptr) {
    if (!m_window->fullscreen() && !videoShown()) {
      resetControls();
    } else if (m_controlsVisible && !m_hideControls.active()) {
      showControls();
    }
  }
  auto content = std::make_unique<Stage>();
  m_stage = content.get();
  content->setSize(width, height);
  content->setFlexGrow(1.0F);
  const bool music = !st.idle && !st.hasVideo;
  const float barHeight = music ? PlayingBar::barHeight(s) : Tokens::sizeRowTwo * s;
  m_paneReservesBar = paneReservesBar();
  const float paneHeight = m_paneReservesBar ? std::max(0.0F, height - barHeight) : height;

  // The video area: click toggles pause, double-click toggles full screen, pointer entry or motion shows controls.
  auto area = ui::inputArea({});
  area->setSize(width, paneHeight);
  if (videoShown()) {
    letMove(*area, *m_window, s, videoMoves([this] { m_window->toggleFullscreen(); }));
    area->setOnEnter([this](const InputArea::PointerData&) { showControls(); });
  } else {
    area->setOnPress([this, last = std::uint32_t{0}](const InputArea::PointerData& data) mutable {
      if (!data.pressed || data.button != BTN_LEFT) {
        return;
      }
      if (last != 0 && data.time - last < kDoubleClickMs) {
        last = 0;
        mpv().togglePause(); // undo the first click's toggle
        if (m_window != nullptr) {
          m_window->toggleFullscreen();
        }
        return;
      }
      last = data.time;
      mpv().togglePause();
    });
    area->setOnMotion([this](const InputArea::PointerData&) { showControls(); });
  }
  // An InputArea does not stretch its child: the pane takes the area's size, and its child grows into it.
  auto pane = ui::column({.align = FlexAlign::Stretch, .width = width, .height = paneHeight});
  m_pane = pane.get();
  fillPane();
  const auto place = [this, &content, area = area.get(), pane = pane.get(), barHeight, s,
                      edge = Tokens::spaceP24 * s](Node* controls, bool capsule) {
    content->setPlace([=, this](float w, float h) {
      const float paneH = m_paneReservesBar ? std::max(0.0F, h - barHeight) : h;
      // Up next beside the page, or in its place where both have no room.
      const float queueW = m_queuePane == nullptr ? 0.0F : w < kQueueBeside * s ? w : std::round(kQueueWidth * s);
      if (m_queuePane != nullptr) {
        m_queuePane->setPosition(w - queueW, 0.0F);
        m_queuePane->setSize(queueW, paneH);
      }
      const float pageW = queueW < w ? w - queueW : w;
      area->setSize(pageW, paneH);
      pane->setSize(pageW, paneH);
      if (controls != nullptr && capsule) {
        controls->setPosition((w - controls->width()) / 2.0F, h - edge - controls->height());
      } else if (controls != nullptr) {
        controls->setPosition(0.0F, h - barHeight);
        controls->setSize(w, barHeight);
      }
      if (m_videoTop != nullptr) {
        m_videoTop->setSize(w, Tokens::sizeControlM * s);
      }
      if (m_toast.has_value()) {
        m_toast->resize(w, controls != nullptr ? std::min(paneH, controls->y()) : paneH); // above the controls
      }
    });
  };
  area->addChild(std::move(pane));
  content->addChild(std::move(area));
  m_controlsBar = nullptr;
  if (m_toast.has_value()) {
    m_toast->attach(*content, renderer, s, width, paneHeight);
  }
  if (st.idle) {
    place(nullptr, false);
    return content;
  }

  if (m_window->contentCards() && !m_window->fullscreen()) {
    content->addChild(buildVideoTop(s));
  }
  if (m_immersive) {
    content->addChild(buildCapsule(s, width, height));
    place(m_controlsBar, true);
    return content;
  }
  if (music) {
    if (queueShown()) {
      content->addChild(buildQueuePane(s));
    }
    auto bar = buildPlayingBar(s);
    m_controlsBar = bar.get();
    if (m_pip == nullptr) {
      bar->setOpacity(m_controlsMix);
      bar->setVisible(m_controlsVisible || m_controlsMix > 0.0F);
      bar->setHitTestVisible(m_controlsVisible);
    }
    place(bar.get(), false);
    content->addChild(std::move(bar));
    if (std::exchange(m_focusQueue, false) && m_queuePane != nullptr) {
      m_window->input().setFocus(m_queuePane->focusArea());
    }
    return content;
  }
  auto bar = ui::row({.align = FlexAlign::Center, .gap = Style::spaceSm * s, .paddingH = Style::spaceMd * s,
                      .clipChildren = true, .width = width, .height = barHeight});
  m_controlsBar = bar.get();
  bar->setPosition(0.0F, height - barHeight);
  if (m_pip == nullptr) {
    bar->setOpacity(m_controlsMix);
    bar->setVisible(m_controlsVisible || m_controlsMix > 0.0F);
    bar->setHitTestVisible(m_controlsVisible);
  }
  bar->setFill(colorSpecFromRole(ColorRole::SolidRegular));
  const bool queue = st.queueCount > 1;
  if (queue) {
    bar->addChild(ui::button({.glyph = std::string("player-skip-back"), .glyphSize = 18.0F * s,
                              .variant = ButtonVariant::Ghost, .onClick = [this] { mpv().previous(); }}));
  }
  bar->addChild(ui::button({
      .out = &m_playButton,
      .glyph = std::string(st.paused || st.eof ? "player-play" : "player-pause"),
      .glyphSize = Tokens::sizeSymbolL * s,
      .variant = ButtonVariant::Ghost,
      .onClick = [this] { mpv().togglePause(); },
  }));
  if (queue) {
    bar->addChild(ui::button({.out = &m_nextButton, .glyph = std::string("player-skip-forward"), .glyphSize = 18.0F * s,
                              .enabled = st.queuePos + 1 < st.queueCount, .variant = ButtonVariant::Ghost,
                              .onClick = [this] { mpv().next(); }}));
  }
  const float buttons = (queue ? 6.0F : 4.0F) * (Tokens::sizeControlL + Style::spaceSm);
  const float clocks = 2.0F * (Tokens::sizeRowTwo + Style::spaceSm);
  const bool showTimes = width >= (2.0F * Style::spaceMd + buttons + clocks + Tokens::sizeRowTwo) * s;
  // A time stays outside the bar's layout: its text changes every second and must not lay out the window.
  const auto addTime = [&](Label*& out, const std::string& text, TextAlign align) {
    const float slotWidth = Tokens::sizeRowTwo * s;
    const float line = std::round(Tokens::typeFootnote.line * s * renderer.textScale());
    auto slot = ui::node({.width = slotWidth, .height = barHeight});
    auto label = ui::label({.out = &out, .text = text, .fontSize = Tokens::typeFootnote.size * s,
                            .fontFeatures = "tnum", .color = colorSpecFromRole(ColorRole::Label2), .minWidth = slotWidth,
                            .maxLines = 1, .textAlign = align});
    label->setLineHeight(Tokens::typeFootnote.line * s);
    label->setPosition(0.0F, std::round((barHeight - line) / 2.0F));
    label->setParticipatesInLayout(false);
    slot->addChild(std::move(label));
    bar->addChild(std::move(slot));
  };
  if (showTimes) {
    addTime(m_time, clock(st.progress().elapsed()), TextAlign::End);
  }
  bar->addChild(buildSeek(s, true));
  if (showTimes) {
    addTime(m_remaining, "-" + clock(st.duration - st.progress().elapsed()), TextAlign::Start);
  }
  bar->addChild(ui::button({
      .out = &m_tracksButton,
      .glyph = std::string("badge-cc"),
      .glyphSize = 18.0F * s,
      .variant = ButtonVariant::Ghost,
      .tooltip = i18n::tr("player.tracks.title"),
      .onClick = [this] { openTracks(); },
  }));
  m_tracksButton->setHoveredVisual(m_window->popoverOpen() && m_upNext == nullptr);
  const float oneMore = (Tokens::sizeControlL + Style::spaceSm) * s;
  if (canCut() && width >= (2.0F * Style::spaceMd + buttons + clocks + 2.0F * Tokens::sizeRowTwo) * s + oneMore) {
    bar->addChild(ui::button({.glyph = std::string("scissors"), .glyphSize = 18.0F * s, .variant = ButtonVariant::Ghost,
                              .tooltip = i18n::tr("player.cut.title"), .onClick = [this] { startCut(); }}));
  }
  bar->addChild(ui::button({
      .glyph = std::string(m_pip != nullptr ? "picture-in-picture-off" : "picture-in-picture"),
      .glyphSize = 18.0F * s,
      .variant = ButtonVariant::Ghost,
      .onClick = [this] { DeferredCall::callLaterIfAlive(m_alive, [this] { togglePip(); }); },
  }));
  bar->addChild(ui::button({
      .glyph = std::string(m_window->fullscreen() ? "minimize" : "maximize"),
      .glyphSize = 18.0F * s,
      .variant = ButtonVariant::Ghost,
      .onClick = [this] { m_window->toggleFullscreen(); },
  }));
  place(bar.get(), false);
  content->addChild(std::move(bar));
  return content;
}
