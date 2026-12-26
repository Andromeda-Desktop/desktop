#include "player_app.h"

#include "app/file_chooser.h"
#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "lyrics_source.h"
#include "music_library.h"
#include "now_playing_page.h"
#include "platform/display.h"
#include "platform/drop_target.h"
#include "protocols/uri.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <glib.h>
#include <utility>

// The words of the playing song: where they come from, and the page that shows them. LRCLIB is asked only after the
// person said so, for one song or for all, and only for songs whose words are on screen.
namespace {
  constexpr Logger kLog("player");
  constexpr const char* kLyricsOpen = "/player/lyrics-open";
  constexpr const char* kAlwaysOnline = "/player/lyrics-online";
  constexpr const char* kAgent = "Andromeda Player (https://github.com/Andromeda-Desktop/desktop)";
  using Phase = LyricsView::Phase;
  using lyrics_source::Answer;
  using lyrics_source::Where;

  std::filesystem::path cacheFolder() { return std::filesystem::path(g_get_user_cache_dir()) / "andromeda/player/lyrics"; }
  std::filesystem::path keptFolder() { return std::filesystem::path(g_get_user_data_dir()) / "andromeda/player/lyrics"; }

  std::string sourceText(Where where, bool timed) {
    const char* key = where == Where::Chosen ? "player.lyrics.from-chosen"
        : where == Where::Beside             ? "player.lyrics.from-beside"
        : where == Where::Online             ? "player.lyrics.from-online"
                                             : "player.lyrics.from-file";
    return i18n::tr(timed ? key : "player.lyrics.no-times");
  }

  constexpr std::array kPhaseNames{"loading", "ask", "unnamed", "looking", "words", "missing", "instrumental", "failed", "busy"};

  Phase phaseOf(Answer answer) {
    switch (answer) {
    case Answer::Found: return Phase::Words;
    case Answer::Nothing: return Phase::Missing;
    case Answer::Instrumental: return Phase::Instrumental;
    case Answer::Busy: return Phase::Busy;
    case Answer::Failed: break;
    }
    return Phase::Failed;
  }
} // namespace

bool PlayerWindow::lyricsShown() const {
  return m_nowPage != nullptr && m_nowPage->lyrics() != nullptr && !queueCoversPage();
}

void PlayerWindow::toggleLyrics() {
  const MpvPlayer::State& st = mpv().state();
  if (m_window == nullptr || st.idle || st.hasVideo) {
    return;
  }
  if (lyricsShown()) {
    m_app.state().set(kLyricsOpen, false);
    if (std::exchange(m_lyricsOpenedPage, false) && canGoBack()) {
      libraryBack();
    } else {
      swapPage();
    }
    return;
  }
  m_app.state().set(kLyricsOpen, true);
  if (queueCoversPage()) {
    toggleQueue();
  }
  if (libraryShown() && shownLevel().page.has_value()) {
    m_lyricsOpenedPage = true;
    showSong();
  } else {
    swapPage();
  }
}

std::unique_ptr<Node> PlayerWindow::buildNowPlaying(float s) {
  auto page = std::make_unique<NowPlayingPage>(s);
  m_nowPage = page.get();
  if (m_app.state().get<bool>(kLyricsOpen, false)) {
    page->setLyrics(std::make_unique<LyricsView>(LyricsView::Host{
        .seek = [this](double seconds) { mpv().seekTo(seconds); },
        // A press here may take the button away that was pressed.
        .lookUp = [this](bool always) { DeferredCall::callLaterIfAlive(m_alive, [this, always] {
          if (always) {
            m_app.state().set(kAlwaysOnline, true);
          }
          lookUpLyrics();
        }); },
        .shift = [this](double shift) { shiftLyrics(shift); },
        .menu = [this](float x, float y) { lyricsMenu(x, y); },
    }, s));
  }
  syncNowPlaying();
  return page;
}

void PlayerWindow::syncNowPlaying() {
  m_nowPage->show(nowPlaying());
  syncLyrics();
}

void PlayerWindow::syncLyrics() {
  if (m_nowPage == nullptr || m_nowPage->lyrics() == nullptr) {
    return;
  }
  const MpvPlayer::State& st = mpv().state();
  if (st.idle || st.duration <= 0.0) {
    return;
  }
  const NowPlaying& now = nowPlaying();
  if (st.path != m_lyrics.song.path.native() || now.title != m_lyrics.song.title || now.artist != m_lyrics.song.artist
      || now.album != m_lyrics.song.album || std::abs(st.duration - m_lyrics.song.seconds) > 1.0) {
    m_lyrics.song = {.path = st.path, .title = now.title, .artist = now.artist, .album = now.album, .seconds = st.duration};
    loadLyrics();
  }
  showLyrics();
  if (m_nowPage->lyrics()->setTime(st.position, !st.paused && !st.eof)) {
    kLog.debug("lyrics: at {:.1f} s", st.position);
    m_window->updateInPlace([](Renderer&) {});
  }
}

void PlayerWindow::showLyrics() {
  if (m_nowPage != nullptr && m_nowPage->lyrics() != nullptr) {
    m_nowPage->lyrics()->show(m_lyrics.content);
  }
}

void PlayerWindow::setLyrics(LyricsView::Phase phase, Lyrics lyrics, std::string source) {
  m_lyrics.content = {.phase = phase, .lyrics = std::move(lyrics), .source = std::move(source),
                      .shift = m_app.state().get<double>(lyricsKey(), 0.0)};
  kLog.debug("lyrics: {}, {} lines", kPhaseNames[static_cast<std::size_t>(phase)], m_lyrics.content.lyrics.lines.size());
  if (m_nowPage != nullptr && m_window != nullptr) {
    m_window->updateInPlace([this](Renderer&) { showLyrics(); });
  }
}

std::string PlayerWindow::lyricsKey() const {
  return "/lyrics-shift" + resumeKey(m_lyrics.song.path.native()).substr(std::string_view("/resume").size());
}

void PlayerWindow::loadLyrics() {
  struct Found {
    std::optional<lyrics_source::Words> words;
    std::optional<lyrics_source::Lookup> lookup;
  };
  setLyrics(Phase::Loading);
  const bool file = m_lyrics.song.path.native().starts_with('/');
  BlockingPool::instance().run<Found>(
      m_alive,
      [song = m_lyrics.song, file] {
        Found found;
        found.words = lyrics_source::chosen(song, keptFolder());
        if (!found.words.has_value() && file) {
          found.words = lyrics_source::local(song.path);
        }
        if (!found.words.has_value()) {
          found.lookup = lyrics_source::remembered(song, cacheFolder());
        }
        return found;
      },
      [this, song = m_lyrics.song](Found found) {
        if (song != m_lyrics.song) {
          return;
        }
        m_lyrics.where = found.words.has_value() ? found.words->where : Where::Online;
        if (found.words.has_value()) {
          const bool timed = found.words->lyrics.timed;
          setLyrics(Phase::Words, std::move(found.words->lyrics), sourceText(m_lyrics.where, timed));
        } else if (found.lookup.has_value()) {
          const bool timed = found.lookup->lyrics.timed;
          setLyrics(phaseOf(found.lookup->answer), std::move(found.lookup->lyrics), sourceText(Where::Online, timed));
        } else if (song.title.empty() || song.artist.empty()) {
          setLyrics(Phase::Unnamed);
        } else if (m_app.state().get<bool>(kAlwaysOnline, false)) {
          lookUpLyrics();
        } else {
          setLyrics(Phase::Ask);
        }
      }
  );
}

void PlayerWindow::lookUpLyrics() {
  if (m_lyrics.content.phase == Phase::Looking) {
    return;
  }
  setLyrics(Phase::Looking);
  BlockingPool::instance().run<lyrics_source::Lookup>(
      m_alive, [song = m_lyrics.song] { return lyrics_source::lookUp(song, cacheFolder(), kAgent); },
      [this, song = m_lyrics.song](lyrics_source::Lookup lookup) {
        if (song == m_lyrics.song) {
          m_lyrics.where = Where::Online;
          const bool timed = lookup.lyrics.timed;
          setLyrics(phaseOf(lookup.answer), std::move(lookup.lyrics), sourceText(Where::Online, timed));
        }
      }
  );
}

void PlayerWindow::shiftLyrics(double shift) {
  m_app.state().set(lyricsKey(), std::abs(shift) < 0.05 ? nlohmann::json(nullptr) : nlohmann::json(shift));
  m_lyrics.content.shift = shift;
  m_window->updateInPlace([this](Renderer&) { showLyrics(); });
}

void PlayerWindow::lyricsMenu(float sceneX, float sceneY) {
  enum : std::int32_t { kCopy = 1, kFile, kForget, kLookUp, kAlways };
  const bool words = m_lyrics.content.phase == Phase::Words;
  const bool named = !m_lyrics.song.title.empty() && !m_lyrics.song.artist.empty();
  const bool always = m_app.state().get<bool>(kAlwaysOnline, false);
  std::vector<ContextMenuControlEntry> entries;
  entries.push_back({.id = kCopy, .label = i18n::tr("player.lyrics.copy"), .enabled = words});
  entries.push_back({.separator = true});
  entries.push_back({.id = kFile, .label = i18n::tr("player.lyrics.choose-file")});
  if (words && m_lyrics.where == Where::Chosen) {
    entries.push_back({.id = kForget, .label = i18n::tr("player.lyrics.forget-file")});
  }
  entries.push_back({.id = kLookUp, .label = i18n::tr("player.lyrics.look-up-now"), .enabled = named});
  entries.push_back({.separator = true});
  entries.push_back({.id = kAlways, .label = i18n::tr("player.lyrics.always-menu"), .checkmark = true, .toggleState = always ? 1 : 0});
  m_window->openContextMenu(std::move(entries), sceneX, sceneY, [this, always](std::int32_t id) {
    if (id == kCopy) {
      std::string text;
      for (const Lyrics::Line& line : m_lyrics.content.lyrics.lines) {
        text += line.text + '\n';
      }
      Display& display = m_app.loop().display();
      display.setClipboard(display.lastInputSerial(), {"text/plain;charset=utf-8", "text/plain"}, [text](const std::string&) { return text; });
    } else if (id == kFile) {
      chooseLyricsFile();
    } else if (id == kForget) {
      lyrics_source::forgetChosen(m_lyrics.song, keptFolder());
      loadLyrics();
    } else if (id == kLookUp) {
      lookUpLyrics();
    } else if (id == kAlways) {
      m_app.state().set(kAlwaysOnline, !always);
      if (!always && m_lyrics.content.phase == Phase::Ask) {
        lookUpLyrics();
      }
    }
  });
}

void PlayerWindow::chooseLyricsFile() {
  if (m_chooser == nullptr) {
    m_chooser = std::make_unique<desk::FileChooser>(m_app.bus());
  }
  m_window->exportHandle([this](const std::string& parent) {
    if (m_window == nullptr || m_chooser == nullptr) {
      return;
    }
    m_chooser->openFile(parent, i18n::tr("player.lyrics.choose-title"), [this](std::optional<std::filesystem::path> file) {
      if (file.has_value() && m_window != nullptr) {
        useLyricsFile(*file);
      }
    });
  });
}

void PlayerWindow::useLyricsFile(const std::filesystem::path& file) {
  const MpvPlayer::State& st = mpv().state();
  if (st.idle || st.hasVideo || st.duration <= 0.0) {
    return;
  }
  const NowPlaying& now = nowPlaying();
  m_lyrics.song = {.path = st.path, .title = now.title, .artist = now.artist, .album = now.album, .seconds = st.duration};
  if (!lyrics_source::choose(m_lyrics.song, keptFolder(), file)) {
    toast(i18n::tr("player.lyrics.bad-file", "name", file.filename().string()));
    return;
  }
  loadLyrics();
  if (!lyricsShown()) {
    toggleLyrics();
  }
}

// Files dropped on the window play; a .lrc file gives the playing song its words.
void PlayerWindow::registerDrops() {
  Toplevel* surface = m_window != nullptr ? m_window->surface() : nullptr;
  if (surface == nullptr || surface == m_dropSurface) {
    return;
  }
  const bool registered = m_app.loop().display().setDropTarget(
      *surface, {uri::kUriListMime},
      {
          .enter = [](const std::vector<std::string>& mimes) { return std::ranges::contains(mimes, std::string(uri::kUriListMime)); },
          .motion = [](float, float) -> std::uint32_t { return DropCopy; },
          .leave = [] {},
          .drop = [this](float, float, std::uint32_t, const std::string&, std::string data, DropTarget::Done done) {
            if (!done.take()) {
              return;
            }
            std::vector<std::string> files;
            for (std::size_t at = 0; at < data.size();) {
              const std::size_t end = std::min(data.find_first_of("\r\n", at), data.size());
              const std::string line = data.substr(at, end - at);
              if (gchar* path = line.starts_with('#') ? nullptr : g_filename_from_uri(line.c_str(), nullptr, nullptr)) {
                files.emplace_back(path);
                g_free(path);
              }
              at = end + 1;
            }
            done(!files.empty());
            if (files.size() == 1 && files.front().size() > 4 && g_ascii_strcasecmp(files.front().c_str() + files.front().size() - 4, ".lrc") == 0) {
              useLyricsFile(files.front());
            } else if (!files.empty()) {
              std::ranges::sort(files);
              m_app.cancelOpen();
              play(files);
            }
          },
      }
  );
  m_dropSurface = registered ? surface : nullptr;
}
