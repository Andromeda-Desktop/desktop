#include "player_app.h"

#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "ui/controls/context_menu.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <glib.h>
#include <system_error>
#include <utility>

// Home, Videos and what they need: which videos there are, which were left before their end, and a picture of each.

namespace {
  constexpr Logger kLog("player");
  constexpr const char* kSection = "/player/section";
  constexpr std::size_t kPictureWorkers = 2; // a frame of a film costs a decoder: the page fills, playback goes on

  // As the state names them.
  constexpr std::array<std::string_view, 8> kSectionNames{"", "home", "albums", "artists", "songs", "videos", "playlists", ""};

  enum VideoMenu : std::int32_t { kFromStart = 1, kShow, kRemove };

  std::filesystem::path userFolder(GUserDirectory which, const char* fallback) {
    const char* set = g_get_user_special_dir(which);
    return set != nullptr ? std::filesystem::path(set) : std::filesystem::path(g_get_home_dir()) / fallback;
  }
} // namespace

LibraryMedia PlayerApp::media() const {
  return {.music = *m_library, .videos = *m_videos, .history = m_watched, .watching = m_watching, .pictures = *m_pictures};
}

void PlayerApp::startVideos() {
  m_watchedStore = std::make_unique<StateStore>(state().path().parent_path() / "watched.json");
  m_watchedStore->load();
  m_watched = WatchHistory::parse(m_watchedStore->get<nlohmann::json>("/videos", nlohmann::json::array()));
  m_pictures = std::make_unique<ThumbnailService>(VideoLibrary::picture, kPictureWorkers);
  loop().addSource(m_pictures.get());
  m_pictures->keepReleasedUntil(loop().renderContext().idleCacheExpiry());
  m_videos = std::make_unique<VideoLibrary>(userFolder(G_USER_DIRECTORY_VIDEOS, "Videos"),
                                            std::filesystem::path(g_get_user_cache_dir()) / "andromeda/player/videos.json");
  m_videos->setLengthsRead([this] {
    for (const auto& view : m_sessions) {
      if (view->m_libraryPage != nullptr && view->m_window != nullptr) {
        view->m_libraryPage->lengthsChanged();
        view->m_window->invalidate();
      }
    }
  });
  m_videoWatch.emplace(m_watcher, [this] { scanVideos(); }, [this] { return m_videos->scanning(); });
  m_videoWatch->start(m_videos->root());
  refreshWatching();
}

void PlayerApp::startLibrary() {
#if !defined(__APPLE__)
  // The songs and videos in other places come from the file index. It answers in a moment; when it does not, the two
  // folders do not wait for it.
  constexpr std::chrono::milliseconds kPatience{250};
  const auto media = [](IndexFiles::Found found) {
    FoundMedia out{.files = {}, .roots = std::move(found.roots)};
    out.files.reserve(found.files.size());
    for (IndexFiles::File& file : found.files) {
      out.files.push_back({.path = std::move(file.path), .mtimeNs = file.mtimeNs, .size = file.size});
    }
    return out;
  };
  m_songFiles.emplace("audio", [this, media](IndexFiles::Found found) {
    m_library->setFound(media(std::move(found)));
    m_library->scanning() ? m_musicWatch->changed() : scanLibrary();
  });
  m_videoFiles.emplace("video", [this, media](IndexFiles::Found found) {
    m_videos->setFound(media(std::move(found)));
    m_videos->scanning() ? m_videoWatch->changed() : scanVideos();
  });
  for (IndexFiles* files : {&*m_songFiles, &*m_videoFiles}) {
    loop().addSource(files);
    files->start();
  }
  m_firstScan.start(kPatience, [this] {
    if (!m_library->scanned() && !m_library->scanning()) {
      scanLibrary();
    }
    if (!m_videos->scanned() && !m_videos->scanning()) {
      scanVideos();
    }
  });
#else
  scanLibrary();
  scanVideos();
#endif
}

void PlayerApp::scanVideos() {
  m_videos->scan([this] {
    // Videos that were begun before there was a history: the state holds where, under a name made from the path.
    if (!m_watchedStore->get<bool>("/adopted", false)) {
      m_watchedStore->set("/adopted", true);
      for (const VideoGroup& group : m_videos->groups()) {
        for (const VideoFile& video : group.videos) {
          const std::string key = PlayerWindow::resumeKey(video.path.native());
          const double position = state().get<double>(key + "/pos", 0.0);
          if (position > 0.0 && m_watched.find(video.path.native()) == nullptr) {
            noteWatched({.path = video.path.native(), .position = position, .at = state().get<std::int64_t>(key + "/at", 0)});
          }
        }
      }
    }
    refreshWatching();
    for (const auto& view : m_sessions) {
      if (!view->m_pendingOpen) {
        view->libraryChanged();
      }
    }
  }, [this] { m_videoWatch->follow(m_videos->folders()); });
}

void PlayerApp::noteWatched(WatchHistory::Entry entry) {
  m_watched.note(std::move(entry));
  m_watchedStore->set("/videos", m_watched.json());
}

void PlayerApp::forgetWatched(const std::string& path) {
  if (m_watched.forget(path)) {
    m_watchedStore->set("/videos", m_watched.json());
  }
}

void PlayerApp::hideWatched(const std::string& path) {
  m_watched.hide(path);
  m_watchedStore->set("/videos", m_watched.json());
  refreshWatching();
}

void PlayerApp::refreshWatching() {
  if (std::exchange(m_watchingBusy, true)) {
    m_watchingStale = true;
    return;
  }
  // Folders of no one series: what comes after a clip there is just another clip.
  const VideoLibrary::Places places = m_videos->places();
  std::vector<std::filesystem::path> plain = places.named;
  plain.insert(plain.end(), {places.root, places.home});
  std::vector<std::filesystem::path> looked = plain;
  for (const WatchHistory::Entry& entry : m_watched.entries()) {
    looked.emplace_back(entry.path);
  }
  BlockingPool::instance().run<std::vector<WatchCard>>(
      looked, m_openLifetime,
      [entries = m_watched.entries(), plain = std::move(plain)] { return watchCards(entries, plain, VideoLibrary::readLength); },
      [this](std::vector<WatchCard> cards) {
        m_watchingBusy = false;
        if (std::exchange(m_watchingStale, false)) {
          refreshWatching();
        }
        if (cards == m_watching) {
          return;
        }
        m_watching = std::move(cards);
        kLog.debug("{} videos to go on with, {} next", m_watching.size(), std::ranges::count(m_watching, true, &WatchCard::next));
        for (const auto& view : m_sessions) {
          if (!view->m_pendingOpen) {
            view->libraryChanged();
          }
        }
      });
}

void PlayerApp::gpuLost() { m_pictures->abandonGpuResources(); }

std::vector<PlayerWindow::LibraryView> PlayerWindow::sections() const {
  std::vector<LibraryView> out;
  if (HomePage::any(m_app.media())) {
    out.push_back(LibraryView::Home);
  }
  const bool music = !m_app.m_library->tracks().empty() || !m_app.m_library->playlists().empty();
  if (music) {
    out.insert(out.end(), {LibraryView::Albums, LibraryView::Artists, LibraryView::Songs});
  }
  if (m_app.m_videos->count() > 0) {
    out.push_back(LibraryView::Videos);
  }
  if (music) {
    out.push_back(LibraryView::Playlists);
  }
  return out;
}

LibraryPage PlayerWindow::startPage() const {
  using Kind = LibraryPage::Kind;
  const std::vector<LibraryView> there = sections();
  const auto pageOf = [](LibraryView view) -> LibraryPage {
    switch (view) {
    case LibraryView::Albums: return {.kind = Kind::Albums};
    case LibraryView::Artists: return {.kind = Kind::Artists};
    case LibraryView::Songs: return {.kind = Kind::Songs};
    case LibraryView::Videos: return {.kind = Kind::Videos};
    case LibraryView::Playlists: return {.kind = Kind::Playlists};
    case LibraryView::Home:
    case LibraryView::NowPlaying:
    case LibraryView::Search: break;
    }
    return {.kind = Kind::Home};
  };
  const auto name = std::ranges::find(kSectionNames, m_app.state().get<std::string>(kSection, "home"));
  if (name != kSectionNames.end()) {
    if (const auto view = static_cast<LibraryView>(name - kSectionNames.begin()); std::ranges::contains(there, view)) {
      return pageOf(view);
    }
  }
  if (there.empty() || there.front() == LibraryView::Home) {
    return {.kind = Kind::Home};
  }
  return {.kind = Kind::Songs}; // songs without an album, and no video
}

void PlayerWindow::rememberSection(LibraryView view) {
  m_app.state().set(kSection, std::string(kSectionNames.at(static_cast<std::size_t>(view))));
}

void PlayerWindow::showSection(const std::string& name) {
  if (name == "watching") {
    showView(LibraryView::Home);
    openLevel({.kind = LibraryPage::Kind::Watching});
    return;
  }
  const auto known = std::ranges::find(kSectionNames, name);
  if (known == kSectionNames.end()) {
    return;
  }
  if (const auto view = static_cast<LibraryView>(known - kSectionNames.begin()); std::ranges::contains(sections(), view)) {
    showView(view);
  }
}

std::unique_ptr<Node> PlayerWindow::buildHome(float s) {
  auto home = std::make_unique<HomePage>(m_app.media(), shownLevel().place,
                                         HomePage::Host{
                                             .open = [this](LibraryPage page) { openLevel(std::move(page)); },
                                             .playAlbum = [this](const LibraryPage& album) { playAlbumOf(album); },
                                             .watch = [this](const std::filesystem::path& video) { watch(video); },
                                             .menu = [this](const std::filesystem::path& video, float x, float y) { videoMenu(video, x, y); },
                                         },
                                         s);
  home->setFlexGrow(1.0F);
  m_libraryPage = home.get();
  return home;
}

void PlayerWindow::playAlbumOf(const LibraryPage& album) {
  if (const auto index = pageIndex(*m_app.m_library, album)) {
    playAlbumAt(*index, 0);
  }
}

void PlayerWindow::picturesChanged() {
  if (m_libraryPage != nullptr && m_window != nullptr) {
    m_libraryPage->picturesChanged();
    m_window->invalidate();
  }
}

void PlayerWindow::watch(const std::filesystem::path& video) {
  // The disk is asked on a worker: a drive that is gone can hold up the answer.
  BlockingPool::instance().run<bool>(
      video, m_alive,
      [video] {
        std::error_code ec;
        return std::filesystem::is_regular_file(video, ec);
      },
      [this, video](bool there) {
        if (there) {
          if (m_libraryPage != nullptr) {
            m_libraryPage->savePlace();
          }
          m_app.cancelOpen();
          play(std::array{video.string()});
          return;
        }
        toast(i18n::tr("player.home.gone"));
        m_app.scanVideos();
        m_app.refreshWatching();
      });
}

void PlayerWindow::leaveVideo() {
  saveResume();
  if (m_window != nullptr && m_window->fullscreen()) {
    m_window->toggleFullscreen();
  }
  mpv().stop();
}

void PlayerWindow::videoMenu(const std::filesystem::path& video, float sceneX, float sceneY) {
  const std::string path = video.native();
  const WatchHistory::Entry* seen = m_app.m_watched.find(path);
  const bool begun = seen != nullptr && !seen->done;
  const auto card = std::ranges::find(m_app.m_watching, path, &WatchCard::path);
  std::vector<ContextMenuControlEntry> entries;
  if (begun) {
    entries.push_back({.id = kFromStart, .label = i18n::tr("player.home.from-start")});
  }
  entries.push_back({.id = kShow, .label = i18n::tr("player.home.show")});
  if (card != m_app.m_watching.end()) {
    entries.push_back({.separator = true});
    entries.push_back({.id = kRemove, .label = i18n::tr("player.home.remove")});
  }
  m_window->openContextMenu(std::move(entries), sceneX, sceneY, [this, video, path](std::int32_t id) {
    if (id == kShow) {
      m_app.showInFolder({path});
      return;
    }
    if (id == kRemove) {
      m_app.hideWatched(path); // where it was left stays known
      return;
    }
    m_app.forgetWatched(path);
    keepForFile(resumeKey(path), nullptr);
    watch(video);
  });
}
