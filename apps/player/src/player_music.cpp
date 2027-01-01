#include "player_app.h"

#include "clock_text.h"
#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "music_library.h"
#include "ui/controls/label.h"
#include "ui/controls/slider.h"

#include <algorithm>
#include <filesystem>
#include <utility>

// The queue of music and the controls that show it. What a video needs is in player_app.cpp.
namespace {
  constexpr Logger kLog("player");
  constexpr const char* kQueue = "/queue";
  constexpr const char* kPlace = "/player/music-place";
  constexpr const char* kRepeatMusic = "/player/repeat-music";
  constexpr const char* kQueueOpen = "/player/up-next-open";
  constexpr std::size_t kMostSaved = 20'000; // songs; a longer queue starts anew
} // namespace

bool PlayerWindow::queued() const { return !m_queue.empty() && !mpv().state().idle; }

void PlayerWindow::syncQueue() {
  const MpvPlayer::State& st = mpv().state();
  if (m_queue.empty()) {
    return;
  }
  if (st.idle) {
    if (!m_lastIdle) { // stopped; a queue that is about to start is idle too
      m_queue.clear();
      m_queueAt = 0;
    }
    return;
  }
  // Kept for the next album and the next start; one song for ever is not.
  if (const bool all = st.repeat == MpvPlayer::Repeat::All; all != m_app.state().get<bool>(kRepeatMusic, false)) {
    m_app.state().set(kRepeatMusic, all);
  }
  // The place in the state can be older than the last change of the order: mpv has the word.
  if (std::cmp_not_equal(st.queuePos, m_queueAt) && std::cmp_equal(st.queueCount, m_queue.items().size())) {
    const std::int64_t at = mpv().queuePosition();
    if (at >= 0 && std::cmp_less(at, m_queue.items().size()) && std::cmp_not_equal(at, m_queueAt)) {
      m_queueAt = static_cast<std::size_t>(at);
      queueChanged();
    }
  }
  if (m_playingBar == nullptr) {
    return;
  }
  if (m_playingBar->setSong(nowPlaying())) {
    m_window->updateInPlace([](Renderer&) {});
  }
  if (m_playingBar->setState(barState())) {
    m_window->invalidate();
  }
}

void PlayerWindow::queueChanged() {
  if (m_queuePane != nullptr) {
    m_window->updateInPlace([this](Renderer&) { m_queuePane->update(m_queueAt); });
  }
  kLog.debug("queue: song {} of {}, {} added, {}", m_queueAt + 1, m_queue.items().size(), m_queue.empty() ? 0 : m_queue.addedAfter(m_queueAt),
             m_queue.shuffled() ? "shuffled" : "in order");
  saveQueue(false);
}

NowPlaying PlayerWindow::songAt(const std::string& path) const {
  NowPlaying out;
  if (const MusicTrack* track = trackOf(path)) {
    out = {.title = track->title, .artist = track->artist, .album = track->album, .track = track->track};
    if (const MusicAlbum* album = m_app.m_library->albumOf(*track)) {
      out.art = album->art;
    }
  } else {
    out.title = std::filesystem::path(path).stem().string();
  }
  return out;
}

PlayingBar::State PlayerWindow::barState() const {
  const MpvPlayer::State& st = mpv().state();
  return {.playing = !st.paused && !st.eof,
          .hasNext = st.queuePos + 1 < st.queueCount || (st.repeat == MpvPlayer::Repeat::All && st.queueCount > 1),
          .shuffled = st.shuffled,
          .repeat = st.repeat,
          .lyricsOpen = lyricsShown(),
          .upNextOpen = m_app.state().get<bool>(kQueueOpen, false),
          .muted = st.muted,
          .volume = st.volume,
          .smallOpen = m_mini != nullptr && !m_miniLeaving};
}

std::unique_ptr<PlayingBar> PlayerWindow::buildPlayingBar(float scale) {
  auto bar = std::make_unique<PlayingBar>(scale, buildSeek(scale, false), PlayingBar::Actions{
      .shuffle = [this] { toggleShuffle(!mpv().state().shuffled); },
      .previous = [this] { mpv().previous(); },
      .playPause = [this] { mpv().togglePause(); },
      .next = [this] { mpv().next(); },
      .repeat = [this] { cycleRepeat(); },
      .lyrics = [this] { DeferredCall::callLaterIfAlive(m_alive, [this] { toggleLyrics(); }); },
      .upNext = [this] { DeferredCall::callLaterIfAlive(m_alive, [this] { toggleQueue(); }); },
      .mute = [this] { mpv().toggleMute(); },
      .smallWindow = [this] { requestPip(); },
      .volume = [this](double volume) {
        if (mpv().state().muted) {
          mpv().toggleMute();
        }
        mpv().setVolume(volume);
      },
      .showSong = [this] { DeferredCall::callLaterIfAlive(m_alive, [this] { showSong(); }); },
  });
  m_playingBar = bar.get();
  m_time = bar->elapsed();
  m_remaining = bar->remaining();
  const auto& st = mpv().state();
  m_time->setText(clock(st.progress().elapsed()));
  m_remaining->setText("-" + clock(st.duration - st.progress().elapsed()));
  bar->setSong(nowPlaying());
  bar->setState(barState());
  return bar;
}

std::unique_ptr<QueuePane> PlayerWindow::buildQueuePane(float scale) {
  auto pane = std::make_unique<QueuePane>(m_queue, QueuePane::Host{
      .song = [this](const std::string& path) { return songAt(path); },
      .play = [this](std::size_t index) {
        saveResume();
        mpv().playAt(index);
      },
      .move = [this](std::size_t from, std::size_t to, std::optional<bool> added) {
        if (m_queue.move(from, to, m_queueAt, added)) {
          if (to != from && to != from + 1) {
            mpv().moveEntry(from, to);
          }
          queueChanged();
        }
      },
      .remove = [this](std::size_t index) {
        if (m_queue.remove(index, m_queueAt)) {
          mpv().removeEntry(index);
          queueChanged();
        }
      },
      .clear = [this] {
        m_queue.clearAfter(m_queueAt);
        mpv().reorder(m_queue.paths(), m_queueAt, m_queue.shuffled());
        queueChanged();
      },
      .menu = [this](std::size_t index, float x, float y) {
        m_window->input().setFocus(m_queuePane->focusArea()); // the keys go on where the pointer was
        queueMenu(index, x, y);
      },
  }, scale);
  m_queuePane = pane.get();
  pane->update(m_queueAt);
  return pane;
}

bool PlayerWindow::queueShown() const { return !m_queue.empty() && m_app.state().get<bool>(kQueueOpen, false); }

void PlayerWindow::toggleQueue() {
  if (m_window == nullptr || !queued()) {
    return;
  }
  const bool open = !m_app.state().get<bool>(kQueueOpen, false);
  m_app.state().set(kQueueOpen, open);
  m_focusQueue = open && InputDispatcher::focusVisible();
  if (m_libraryPage != nullptr) {
    m_libraryPage->savePlace();
  }
  m_window->requestRebuild();
}

void PlayerWindow::queueMenu(std::size_t index, float sceneX, float sceneY) {
  if (index >= m_queue.items().size()) {
    return;
  }
  enum : std::int32_t { kPlayNow = 1, kAlbum, kArtist, kRemove };
  const std::string path = m_queue.items()[index].path;
  std::vector<ContextMenuControlEntry> entries;
  entries.push_back({.id = kPlayNow, .label = i18n::tr("player.library.play")});
  std::optional<LibraryPage> albumOf;
  std::optional<LibraryPage> artistOf;
  const MusicTrack* track = trackOf(path);
  if (const MusicAlbum* album = track != nullptr ? m_app.m_library->albumOf(*track) : nullptr) {
    albumOf = albumPage(*m_app.m_library, *album);
    artistOf = LibraryPage{.kind = LibraryPage::Kind::Artist, .key = album->artist};
    entries.push_back({.separator = true});
    entries.push_back({.id = kAlbum, .label = i18n::tr("player.playlist.go-album")});
    entries.push_back({.id = kArtist, .label = i18n::tr("player.playlist.go-artist")});
  }
  entries.push_back({.separator = true});
  entries.push_back({.id = kRemove, .label = i18n::tr("player.up-next.remove")});
  m_window->openContextMenu(std::move(entries), sceneX, sceneY, [this, path, index, albumOf, artistOf](std::int32_t id) {
    if (id == kAlbum && albumOf.has_value()) {
      openLevel(*albumOf);
    } else if (id == kArtist && artistOf.has_value()) {
      openLevel(*artistOf);
    } else if (index < m_queue.items().size() && m_queue.items()[index].path == path) { // the queue may have moved on
      if (id == kPlayNow) {
        mpv().playAt(index);
      } else if (id == kRemove && m_queue.remove(index, m_queueAt)) {
        mpv().removeEntry(index);
        queueChanged();
      }
    }
  });
}

void PlayerWindow::toggleShuffle(bool on) {
  if (!queued()) {
    mpv().setShuffled(on);
    syncUpNext();
    return;
  }
  if (on != m_queue.shuffled()) {
    m_queueAt = m_queue.shuffle(on, m_queueAt, m_random);
    mpv().reorder(m_queue.paths(), m_queueAt, on);
    queueChanged();
    syncQueue();
  }
}

void PlayerWindow::cycleRepeat() {
  using Repeat = MpvPlayer::Repeat;
  const Repeat now = mpv().state().repeat;
  const bool several = mpv().state().queueCount > 1;
  const Repeat next = now == Repeat::Off ? (several ? Repeat::All : Repeat::One) : now == Repeat::All ? Repeat::One : Repeat::Off;
  mpv().setRepeat(next);
}

void PlayerWindow::enqueue(const Songs& songs, bool next) {
  std::vector<std::string> paths;
  for (const auto& song : songs) {
    paths.push_back(song.string());
  }
  if (paths.empty()) {
    return;
  }
  if (!queued()) {
    mpv().playNext(paths); // behind a video
    return;
  }
  const std::size_t at = next ? m_queue.playNext(paths, m_queueAt) : m_queue.playLast(paths, m_queueAt);
  mpv().insert(paths, at);
  queueChanged();
}

void PlayerWindow::showSong() {
  if (!libraryShown() || m_window == nullptr) {
    return;
  }
  if (shownLevel().page.has_value()) {
    m_levels.push_back({.page = std::nullopt});
    m_forward.clear();
    swapPage();
  } else if (canGoBack()) {
    libraryBack();
  } else {
    showView(LibraryView::Albums);
  }
}

StateStore& PlayerApp::queueStore() {
  if (!std::exchange(m_queueRead, true)) {
    m_queueStore->load();
    const nlohmann::json& data = m_queueStore->data();
    if (data.contains("queue") && PlayQueue::isNewer(data.at("queue"))) {
      m_queueStore->damaged("its queue is of a newer version");
    }
  }
  return *m_queueStore;
}

void PlayerWindow::saveQueue(bool now) {
  // Nothing plays or a video does: the music of before stays saved.
  if (m_queue.empty() || m_queue.items().size() > kMostSaved || m_app.m_selected != this) {
    return;
  }
  if (now) {
    m_app.m_queueStore->flush();
    return;
  }
  nlohmann::json out = m_queue.save(m_queueAt);
  out["album-gain"] = m_queueAlbumGain;
  m_app.queueStore().set(kQueue, std::move(out));
}

void PlayerWindow::savePlaceInSong() {
  if (queued() && m_app.m_selected == this && !m_resume.path.empty()) {
    m_app.state().set(kPlace, {{"key", resumeKey(m_resume.path)}, {"pos", m_resume.eof ? 0.0 : m_resume.position}});
  }
}

void PlayerWindow::restoreQueue() {
  if (std::exchange(m_queueRestored, true) || !mpv().state().idle || mpv().ready() || !m_queue.empty()) {
    return;
  }
  const auto& stored = m_app.queueStore().data();
  if (!stored.contains("queue")) {
    return;
  }
  std::size_t at = 0;
  PlayQueue queue = PlayQueue::load(stored.at("queue"), at);
  if (queue.empty()) {
    return;
  }
  // The song can be on a mount that does not answer: a worker looks for it.
  const std::filesystem::path song = queue.items()[at].path;
  BlockingPool::instance().run<bool>(
      song, m_alive,
      [song] {
        std::error_code ec;
        return std::filesystem::exists(song, ec);
      },
      [this, queue = std::move(queue), at](bool there) mutable {
        // What was opened in the meantime stays.
        if (!there || m_app.quitting() || !mpv().state().idle || mpv().ready() || !m_queue.empty() || !mpv().initialize()) {
          return;
        }
        restoreVolume();
        m_queue = std::move(queue);
        m_queueAt = at;
        m_queueAlbumGain = m_app.m_queueStore->get<bool>("/queue/album-gain", false);
        const std::string& path = m_queue.items()[at].path;
        const double seconds = m_app.state().get<std::string>(std::string(kPlace) + "/key", {}) == resumeKey(path)
            ? m_app.state().get<double>(std::string(kPlace) + "/pos", 0.0) : 0.0;
        kLog.info("{} songs of the last start, at {:.1f} s", m_queue.items().size(), seconds);
        mpv().loadListPaused(m_queue.paths(), m_queueAlbumGain, at, seconds, m_queue.shuffled());
        if (m_app.state().get<bool>(kRepeatMusic, false)) {
          mpv().setRepeat(MpvPlayer::Repeat::All);
        }
        dropEmptyNowPlaying();
      });
}
