#pragma once

#include "app/desk_app.h"
#include "app/window_toast.h"
#include "core/files/directory_watcher.h"
#include "core/timer_manager.h"
#include "cut_session.h"
#include "folder_queue.h"
#include "folder_watch.h"
#include "guarded_map_order.h"
#include "home_page.h"
#include "library_pane.h"
#include "lyrics_source.h"
#include "lyrics_view.h"
#include "music_library.h"
#include "now_playing.h"
#include "play_queue.h"
#include "player_session.h"
#include "player_settings.h"
#include "playing_bar.h"
#include "queue_pane.h"
#include "resume_place.h"
#include "transport_progress.h"
#if !defined(__APPLE__)
#include "system/index_files.h"
#endif
#include "up_next_panel.h"
#include "video_library.h"
#include "watch_history.h"

#include <array>
#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include <vector>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <utility>

namespace desk { class FileChooser; }
class Box;
class Button;
class CoverArt;
class Flex;
class Renderer;
class Image;
class Input;
class Label;
class NowPlayingPage;
class Toplevel;
class LibrarySidebar;
class MediaSessionMacos;
class MiniPlayer;
class MprisServer;
class MusicLibrary;
class ProgressBar;
class Slider;
struct zwp_idle_inhibitor_v1;

class PlayerWindow;

// One process owns the library, artwork cache, document requests and media service.
// Each main window and its PiP share exactly one PlayerWindow.
class PlayerApp final : public DeskApp {
public:
  static constexpr const char* kAppId = "dev.andromeda.Player";
  enum class Decision { Legacy, Local, AllRemote, GuardedRemote, Cancel };
  // Revalidate the original decision after preflight or candidate preparation.
  using Confirm = std::function<void(std::function<void(bool)>)>;
  // Observe the exact pending root at first map without creating or using a grant.
  using ObserveMap = std::function<bool(AppWindow&, const std::string&, std::function<void(bool)>)>;
  struct Resolution {
    Decision decision = Decision::Cancel;
    std::optional<std::size_t> localSlot;
    Confirm confirm; // required for Local and AllRemote; may answer asynchronously
    ObserveMap observeMap; // required by the future installed guarded transport
  };
  // Invoked on the UI loop. Legacy means no trusted Files intent. A failed or stale
  // locality check must cancel, never reinterpret the request as an ordinary open.
  // The fixture never gets the XDG grant. No token string constitutes a proof.
  using ResolveOpen = std::function<void(std::span<AppWindow* const>, std::function<void(Resolution)>)>;
  explicit PlayerApp(ResolveOpen resolveOpen = {});
  ~PlayerApp() override;

protected:
  void startup() override;
  document_open_bus::Callbacks documentOpenCallbacks() override;
  void open(const std::vector<std::string>& uris, const std::string& activationToken) override;
  void gpuLost() override;
  void action(const std::string& name, const std::vector<std::string>& parameter, const std::string& activationToken) override;
  AppWindow& createWindow() override;
  void windowClosed(AppWindow& window) override;
  void windowSurfaceLost(AppWindow& window) override;
  void shutdown() override;
  void activate(const std::string& activationToken) override;

private:
  // After a change to the playlist files: every window shows them as they are now, then `then` runs.
  void playlistsChanged(std::function<void()> then = {});
  void playlistMoved(const std::filesystem::path& from, const std::filesystem::path& to);
  bool openSelection(const std::vector<std::string>& uris, const std::string& activationToken);
  friend class PlayerWindow;
  PlayerWindow& addSession();
  PlayerWindow* owner(AppWindow* window) const;
  PlayerWindow& focused() const;
  void select(PlayerWindow& target);
  // The window that starts playing becomes the selected one and pauses every other window without Keep playing.
  void playbackStarted(PlayerWindow& started);
#if defined(__APPLE__)
  // The display activity is process-wide: it stays while any window shows playing video.
  void syncDisplayAwake();
#endif
  using Hosts = std::vector<AppWindow*>;
  [[nodiscard]] Hosts committedHosts() const;
  void cancelOpen();
  struct OpenRequest {
    enum class Stage { Resolving, Checking, Preparing, Confirming, AwaitingMap };
    Hosts hosts;
    Stage stage = Stage::Resolving;
    Confirm confirm;
    ObserveMap observeMap;
    GuardedMapOrder mapOrder;
    std::function<void(bool)> terminal;
    PlayerWindow* predecessor = nullptr;
    LatestRequest::Ticket predecessorMedia;
    std::string activationToken;
  };
  void resolved(Resolution result, const std::vector<std::string>& uris, const std::string& token);
  void confirmLocal(std::size_t slot, const std::vector<std::string>& paths, const std::string& token);
  void prepare(std::span<const std::string> paths, const std::string& token);
  void finishPrepared(bool valid);
  [[nodiscard]] bool currentPrepared(const OpenRequest& request, const PlayerWindow& target) const;
  [[nodiscard]] bool otherSessionsParked() const;
  void mappedPrepared(bool accepted, AppWindow* mapped, Surface* surface);
  void commitPrepared(PlayerWindow& target, AppWindow& window);
  void onPrepared(PlayerWindow& target);
  DirectoryWatcher m_watcher;
  std::optional<PlayerSettingsFile> m_settings; // from startup(), once the state is loaded
  Signal<const PlayerSettings&>::ScopedConnection m_settingsEdited;
  std::unique_ptr<MusicLibrary> m_library;
  std::unique_ptr<StateStore> m_queueStore; // the music queue, too long to be written with each change of the state
  bool m_queueRead = false;
  // m_queueStore, read before its first use.
  StateStore& queueStore();
  void scanLibrary();
  std::optional<FolderWatch> m_musicWatch;
  // Films and clips (player_home.cpp).
  void startVideos();
  void startLibrary(); // the first scans
  void scanVideos();
  [[nodiscard]] LibraryMedia media() const;
  void noteWatched(WatchHistory::Entry entry);
  void forgetWatched(const std::string& path);
  void hideWatched(const std::string& path);
  // Looks again at which videos to go on with are on disk, after the history, the disk or the time changed.
  void refreshWatching();
  std::unique_ptr<VideoLibrary> m_videos;
#if !defined(__APPLE__)
  std::optional<IndexFiles> m_songFiles;
  std::optional<IndexFiles> m_videoFiles;
  Timer m_firstScan;
#endif
  std::optional<FolderWatch> m_videoWatch;
  std::unique_ptr<ThumbnailService> m_pictures;
  std::unique_ptr<StateStore> m_watchedStore;
  WatchHistory m_watched;
  std::vector<WatchCard> m_watching;
  bool m_watchingBusy = false;
  bool m_watchingStale = false;
  std::vector<std::unique_ptr<PlayerWindow>> m_sessions;
  PlayerWindow* m_selected = nullptr;
  // A window that started playing while an open was pending; it becomes selected if that open fails.
  PlayerWindow* m_deferredSelect = nullptr;
#if defined(__APPLE__)
  std::unique_ptr<MediaSessionMacos> m_media;
#else
  std::unique_ptr<MprisServer> m_mpris;
#endif
  ResolveOpen m_resolveOpen;
  // Each snapshot is a separate request lifetime, even when a host returns A → B → A.
  std::shared_ptr<OpenRequest> m_request;
  PlayerWindow* m_preparing = nullptr;
  std::shared_ptr<const void> m_openLifetime = std::make_shared<int>(0);
  Timer m_deadline;
};

class PlayerWindow {
public:
  explicit PlayerWindow(PlayerApp& app);

private:
  friend class PlayerApp;
  AppWindow& createWindow();
  void windowClosed(AppWindow& window);
  void windowSurfaceLost(AppWindow& window);
  void requestPip();
  void toggleFullscreen();
  bool play(std::span<const std::string> paths, MpvPlayer::LoadMode mode = MpvPlayer::LoadMode::ReplaceAndPlay);
  void togglePip();
  void playAlbum(const std::string& title, const std::string& artist);
  void playPlaylist(const std::string& name, std::size_t start);
  enum class LibraryView : std::uint8_t { NowPlaying, Home, Albums, Artists, Songs, Videos, Playlists, Search };
  // Something to show beside the playing file, and that it has room: a video takes the whole window.
  [[nodiscard]] bool hasLibrary() const;
  [[nodiscard]] bool libraryShown() const;
  // The section to begin with: the last one that was picked in the sidebar, else Home.
  [[nodiscard]] LibraryPage startPage() const;
  // The sections with something in them, in the sidebar's order.
  [[nodiscard]] std::vector<LibraryView> sections() const;
  void rememberSection(LibraryView view);
  void showSection(const std::string& name);
  void watch(const std::filesystem::path& video);
  void videoMenu(const std::filesystem::path& video, float sceneX, float sceneY);
  // From a playing video to the page it was opened from.
  void leaveVideo();
  [[nodiscard]] std::unique_ptr<Node> buildHome(float scale);
  void picturesChanged();
  // A page of the history and the user's place on it.
  struct LibraryLevel {
    std::optional<LibraryPage> page = LibraryPage{}; // none: Now Playing
    std::shared_ptr<LibraryPlace> place = std::make_shared<LibraryPlace>();
  };
  // An idle player has no Now Playing page: the level under it shows, or m_idleLevel when there is none.
  [[nodiscard]] bool nowPlayingEmpty() const;
  [[nodiscard]] const LibraryLevel& shownLevel() const;
  [[nodiscard]] LibraryView shownView() const;
  [[nodiscard]] bool canGoBack() const;
  [[nodiscard]] bool canGoForward() const;
  void dropEmptyNowPlaying();
  void libraryChanged();
  void updateSidebar();
  void showView(LibraryView view);
  [[nodiscard]] std::unique_ptr<Node> buildSearch(float scale);
  std::unique_ptr<Node> buildSearchIcon(float scale);
  void focusSearch();
  // Shows what `text` finds, as one page of the history that follows the typing; a blank text leaves it.
  void searchLibrary(const std::string& text);
  // The field says what the newest search page in the history looks for.
  void syncSearch();
  void playFound(const std::string& query, std::size_t index);
  // The sidebar's row for the page on screen: a section's LibraryView or a playlist's id.
  [[nodiscard]] int shownRow() const;
  void showPlaylist(std::size_t index);
  void playPlaylistAt(std::size_t index, std::size_t start, bool shuffled = false);
  using Songs = std::vector<std::filesystem::path>;
  // The file of the row at `index` of the page on screen, all of an album's without one.
  [[nodiscard]] Songs songsOf(std::optional<std::size_t> index) const;
  void songMenu(std::size_t index, float sceneX, float sceneY);
  void playlistMenu(std::size_t index, float sceneX, float sceneY);
  // One row per playlist, ticked when it holds all the songs, and one that makes a new playlist of them.
  [[nodiscard]] std::vector<ContextMenuControlEntry> playlistEntries(const Songs& songs) const;
  // True when `id` was one of those rows. A ticked one takes a single song out again.
  bool pickPlaylist(std::int32_t id, const Songs& songs);
  // What follows a playlist change asked here: the pages of every window, and a word when it was not saved.
  [[nodiscard]] std::function<void(bool ok)> afterPlaylistChange();
  void newPlaylist(const Songs& songs);
  void renamePlaylist(std::size_t index);
  void removeFromPlaylist(std::size_t index);
  void moveInPlaylist(std::size_t from, std::size_t to);
  bool libraryBack();
  void libraryForward();
  // Opens an album, a playlist or an artist from the page on screen.
  void openLevel(LibraryPage page);
  void playAlbumAt(std::size_t album, std::size_t index);
  void playAlbumOf(const LibraryPage& album);
  void playSongsAt(std::size_t index);
  void playAlbumShuffled(std::size_t album);
  // `source` is the name of the album or list, for Up next. Shuffled starts with any of the songs.
  void playQueue(std::vector<std::string> paths, bool albumGain, std::size_t start, std::string source, bool shuffled = false);
  // Music has one queue here, and mpv's playlist follows it (player_music.cpp).
  [[nodiscard]] bool queued() const; // the playing file is in m_queue
  void syncQueue();                  // after a change of the player: where it stands
  void queueChanged();               // after a change of the queue: shows and saves it
  void toggleShuffle(bool on);
  void cycleRepeat();
  void enqueue(const Songs& songs, bool next);
  void queueMenu(std::size_t index, float sceneX, float sceneY);
  void toggleQueue();
  [[nodiscard]] bool queueShown() const;
  void showSong();
  // Up next stands in the page's place: the window has no room for both.
  [[nodiscard]] bool queueCoversPage() const;
  // The words of the playing song (player_lyrics.cpp).
  [[nodiscard]] bool lyricsShown() const;
  void toggleLyrics();
  void syncLyrics(); // after a change of the player
  void showLyrics();
  void updateLyrics(); // showLyrics() outside a frame
  [[nodiscard]] LyricsView::Host lyricsHost();
  // The page's words and the small window's, each with its window; nullptr where none show.
  [[nodiscard]] std::array<std::pair<LyricsView*, AppWindow*>, 2> lyricsViews() const;
  // The small window for music (player_mini.cpp).
  void openMini();
  void closeMini(); // and the music goes on in the main window
  void leaveMini(const std::string& activationToken = {}); // back to the main window
  void showMiniState();
  void miniClosed();
  void syncMini(bool seeked); // after a change of the player
  void toggleMiniLyrics();
  void showMiniTools(std::chrono::milliseconds hold);
  void fadeMiniTools(bool in);
  [[nodiscard]] std::unique_ptr<Node> buildMini(float width, float height);
  // Any window of this session that is open, the one with the video first.
  [[nodiscard]] AppWindow* anyWindow() const;
  void setLyrics(LyricsView::Phase phase, Lyrics lyrics = {}, std::string source = {});
  void loadLyrics();
  void lookUpLyrics();
  void shiftLyrics(double shift);
  void lyricsMenu(float sceneX, float sceneY);
  void chooseLyricsFile();
  void useLyricsFile(const std::filesystem::path& file);
  [[nodiscard]] std::string lyricsKey() const;
  void registerDrops();
  void toast(std::string text, std::string actionLabel = {}, std::function<void()> action = {});
  [[nodiscard]] NowPlaying songAt(const std::string& path) const;
  [[nodiscard]] PlayingBar::State barState() const;
  [[nodiscard]] std::unique_ptr<PlayingBar> buildPlayingBar(float scale);
  [[nodiscard]] std::unique_ptr<QueuePane> buildQueuePane(float scale);
  void saveQueue(bool now);
  void savePlaceInSong();
  // The queue of the last start, paused where it was.
  void restoreQueue();
  // Puts the page of the current state into the pane; the window's other parts keep their nodes.
  void fillPane();
  void swapPage();
  void syncPlayingRow();
  [[nodiscard]] std::unique_ptr<Node> buildLibrary(float scale);
  [[nodiscard]] std::unique_ptr<Node> buildNowPlaying(float scale);
  [[nodiscard]] std::unique_ptr<Node> buildEmpty(float scale);
  void chooseFiles();
  [[nodiscard]] const MusicTrack* playingTrack() const;
  [[nodiscard]] const MusicTrack* trackOf(const std::string& path) const;
  void syncNowPlaying();
  // What is known about the playing file: from the library, else from its own tags once a worker has read them.
  [[nodiscard]] const NowPlaying& nowPlaying();
  void nowPlayingChanged();
  void readLoose(const std::string& path);
  // Up, Down, Enter and typed letters belong to the library while no other control has the focus.
  bool libraryKey(const KeyboardEvent& event);
  // A held key that would switch something back and forth.
  [[nodiscard]] bool heldSwitch(const KeyboardEvent& event) const;
  [[nodiscard]] AppWindow* videoHost() const;
  void releaseInhibitor();
  [[nodiscard]] std::unique_ptr<Node> buildPipContent(float width, float height);
  void onPlayerChanged(bool seeked);
  void saveResume();
  void updateInhibit();
  bool placeVideo();
  bool placeVideo(PlayerSession& session);
  void openTracks();
  // The controls a popover stands on: the capsule, or the bar inside its padding.
  [[nodiscard]] LayoutRect controlsRect() const;
  // An opened video brings the other videos of its folder.
  void findFolder(const std::string& path);
  void joinFolder();
  void toggleUpNext();
  void syncUpNext();
  void loadClips();
  // Once, before the first file plays.
  void restoreSubtitleStyle();
  void applySubtitleStyle();
  bool m_styleRestored = false;
  void showMenu(Button& anchor, std::vector<ContextMenuControlEntry> entries, std::function<void(std::int32_t)> pick);
  void openChapters();
  // Cutting the playing video (player_cut.cpp).
  [[nodiscard]] bool ready() const { return !m_pendingOpen && m_cut == nullptr; }
  [[nodiscard]] bool canCut() const;
  void startCut();
  void openCut(CutList pieces);
  // Cancel, Back and Escape: a copy that is being written ends, else the cutting.
  void leaveCut();
  void dropCut(bool keep); // at once; keep: a message brings the pieces back
  [[nodiscard]] std::unique_ptr<Node> buildCut(Renderer& renderer, float width, float height);
  [[nodiscard]] std::unique_ptr<CutPanel> buildCutPanel(float scale, float width);
  void cutBesidePlayer(); // the window's own player changed: it stays paused, its keys and its volume are the preview's
  void syncCut();         // the preview changed
  void cutChanged();      // the pieces changed
  void showCutState();
  void showCutPicture(); // the part of the video that the preview shows, and the frame of the crop over it
  void placeCutPanel(float width, float height);
  void noteCutView() const; // for the log
  void cropCut(bool on);
  void showCutView(const video_cut::View& view); // of the video in the window
  void turnCut(bool left);
  void nudgeCrop(float dx, float dy, bool size, bool again);
  void cutShapes(Button& anchor);
  void shapeCut(CropShape shape);
  void playCut(MpvPlayer::LoadMode mode);
  void seekCut(double time);
  void flushCutSeek();
  void toggleCutPlay();
  // Asks a worker for the time of a picture; `then` runs if the pieces are still the same.
  bool afterAnswer(std::function<void()> action); // true: a worker is at it, and the action runs behind it
  void askPicture(const std::filesystem::path& file, std::function<double()> ask, std::function<void(double)> then);
  void splitCut();
  void removeCutPiece();
  void undoCut(bool again);
  void endCutHere(CutList::End end);
  void dropCutEnd(std::size_t index, CutList::End end);
  void stepCut(bool forward);
  void chooseClips();
  void addClips(std::vector<std::string> files);
  void cutMenu(float sceneX, float sceneY);
  void moveCutPiece(bool later);
  void saveCut();
  void cutSaved(const video_cut::Result& result);
  bool cutKey(const KeyboardEvent& event);
  void takeEarlyKeys();
  void openPlayback();
  [[nodiscard]] std::unique_ptr<Node> buildCapsule(float scale, float width, float height);
  [[nodiscard]] std::unique_ptr<Slider> buildSeek(float scale, bool compact);
  void clearTransport();
  // A drag on the area moves its window. `click` runs for each click, `twice` after the second of a double click.
  struct Moves {
    std::function<void()> click;
    std::function<void()> twice;
    std::function<void()> motion;
  };
  static void letMove(InputArea& area, AppWindow& window, float scale, Moves moves);
  [[nodiscard]] Moves videoMoves(std::function<void()> twice);
  void syncVideoWindow();
  [[nodiscard]] bool videoShown() const; // in the main window
  struct VideoTop {
    std::string name;
    bool back = false;
    bool operator==(const VideoTop&) const = default;
  };
  [[nodiscard]] VideoTop videoTop() const;
  [[nodiscard]] std::unique_ptr<Node> buildVideoTop(float scale);
  void updateCapsule();
  void syncTimeline();
  void previewAt(std::optional<double> position);
  void requestThumbnail();
  void syncCapsuleGlass(bool moving = false);
  void syncCaptionPosition();
  void chooseSubtitle();
  void delaySubtitles(double delay);
  void nudgeSubtitles(double by);
  [[nodiscard]] std::string subtitleKey() const;
  void forgetControls(AppWindow& window);
  void resetControls();
  void showControls();
  void updateTransport();
  void updatePipProgress();
  [[nodiscard]] std::unique_ptr<Node> buildContent(Renderer& renderer, float width, float height);
  [[nodiscard]] static std::string resumeKey(const std::string& path);
  // keepPerFile (per_file_state.h) on the app's state, ordered by the watch history.
  void keepForFile(const std::string& pointer, nlohmann::json value);

  [[nodiscard]] MpvPlayer& mpv() noexcept { return m_session.engine(); }
  [[nodiscard]] const MpvPlayer& mpv() const noexcept { return m_session.engine(); }

  PlayerApp& m_app;
  PlayerSession m_session;
  bool m_pendingOpen = false;
  bool m_keepPlaying = false;
#if defined(__APPLE__)
  bool m_keepAwake = false;
#endif
  struct Loose {
    MusicTrack track;
    std::filesystem::path art;
  };
  std::string m_loosePath;
  Loose m_loose;
  struct NowFor {
    std::string path;
    std::string title;
    bool music = false;
  };
  PlayQueue m_queue; // empty while a video or nothing plays
  std::size_t m_queueAt = 0;
  bool m_queueAlbumGain = false;
  bool m_queueRestored = false;
  bool m_focusQueue = false; // opened with a key: the next build gives it the keyboard
  std::mt19937 m_random{std::random_device{}()};
  PlayingBar* m_playingBar = nullptr;
  QueuePane* m_queuePane = nullptr;
  NowFor m_nowFor; // the state m_now was made from
  NowPlaying m_now;
  bool m_nowStale = true;
  AppWindow* m_window = nullptr;
  LibraryPageNode* m_libraryPage = nullptr; // the page on screen: Home or m_libraryPane
  LibraryPane* m_libraryPane = nullptr;
  std::vector<LibraryView> m_sections; // of the sidebar as built
  bool m_sectionPicked = false;        // until then the page follows what the scans find
  ThumbnailService::Subscription m_pictureWake;
  LibrarySidebar* m_sidebar = nullptr;
  Input* m_searchInput = nullptr; // over the sections; null while the sidebar is a rail
  std::string m_query;
  bool m_rail = false; // the sidebar is icons only
  Node* m_stage = nullptr;
  Flex* m_pane = nullptr;
  Node* m_page = nullptr; // the pane's one child
  bool m_swapQueued = false;
  bool m_syncHover = false;
  NowPlayingPage* m_nowPage = nullptr;
  struct {
    lyrics_source::Song song;
    lyrics_source::Where where = lyrics_source::Where::File;
    LyricsView::Content content;
  } m_lyrics; // of the last song whose words were on screen
  bool m_lyricsOpenedPage = false; // closing them goes back to the page before
  Toplevel* m_dropSurface = nullptr;
  std::vector<LibraryLevel> m_levels = std::vector<LibraryLevel>(1); // a section and what was opened from it; never empty
  std::vector<LibraryLevel> m_forward; // levels Back left, newest last
  LibraryLevel m_idleLevel;
  bool m_lastHasVideo = false;
  std::string m_nowPlayingPath;
  bool m_volumeRestored = false;
  void restoreVolume();
  Node* m_controlsBar = nullptr;
  Node* m_videoTop = nullptr; // floats over a video in place of the header
  VideoTop m_videoTopShows;
  float m_shapedFor = 0.0F; // the aspect the window last took
  Node* m_pipControls = nullptr;
  ProgressBar* m_pipProgress = nullptr;
  std::optional<TransportProgress::Key> m_shownPipProgress;
  std::unique_ptr<desk::FileChooser> m_chooser;
  int m_choosingSubtitle = 0; // open subtitle dialogs: a second one cancels the first after it has opened
  std::unique_ptr<CutSession> m_cut;
  bool m_cutOpening = false;
  bool m_immersive = false;
  Box* m_capsuleFill = nullptr;
#if defined(__APPLE__)
  Node* m_capsuleContents = nullptr;
#endif
  Node* m_cue = nullptr;
  Image* m_cueImage = nullptr;
  Label* m_cueText = nullptr;
  std::uint64_t m_chapterRevision = 0;
  double m_timelineDuration = -1.0;
  int m_bufferPixel = -1;
  Timer m_previewDelay;
  int m_previewSecond = -1;
  bool m_previewBusy = false;
  bool m_previewQueued = false;
  LatestRequest m_preview;
  LatestRequest::Ticket m_previewMedia;
  Slider* m_volumeSlider = nullptr;
  Label* m_volumeText = nullptr;
  Button* m_volumeButton = nullptr;
  Button* m_chaptersButton = nullptr;
  Button* m_moreButton = nullptr;
  Button* m_tracksButton = nullptr;
  Button* m_upNextButton = nullptr;
  UpNextPanel* m_upNext = nullptr; // while its popover is open
  std::vector<std::string> m_upNextQueue; // what it shows
  std::map<std::string, UpNextPanel::Clip> m_clips; // the frames read since the video was opened, by path
  bool m_clipBusy = false;
  LatestRequest m_folderRequest;
  std::string m_folderOf;
  FolderQueue m_folder; // waits until m_folderOf plays
  Button* m_nextButton = nullptr;
  Button* m_playButton = nullptr;
  Button* m_pipPlayButton = nullptr;
  float m_controlsMix = 1.0F;    // its opacity, on spring.fade / spring.fade_out
  AnimationManager::Id m_controlsAnim = 0;
  void fadeControls(AppWindow& host, bool in);
  // Audio-only panes give the bar's strip back while it is hidden.
  [[nodiscard]] bool paneReservesBar() const;
  void refitPane(AppWindow& host);
  bool m_paneReservesBar = true;
  AppWindow* m_pip = nullptr; // the picture-in-picture window while the video is in it
  AppWindow* m_mini = nullptr;
  MiniPlayer* m_miniView = nullptr;
  bool m_miniLeaving = false; // it closes for the main window, not by hand
  bool m_miniTools = false;
  float m_miniToolsMix = 0.0F;
  AnimationManager::Id m_miniToolsAnim = 0;
  Timer m_hideMiniTools;
  Timer m_miniIdle;
#if !defined(__APPLE__)
  zwp_idle_inhibitor_v1* m_inhibitor = nullptr;
#endif
  bool m_controlsVisible = true;
  Timer m_hideControls;
  std::int64_t m_savedAtSecond = -1;
  std::optional<TransportProgress::Key> m_shownProgress;
  bool m_shownSeekable = false;
  // Between two files the engine has no path and no length: the last file's stay on show, but not through a slow load.
  [[nodiscard]] bool holdsLastFile();
  enum class Load : std::uint8_t { Done, Held, Slow };
  Load m_load = Load::Done;
  Timer m_loadHold;
  bool m_lastPaused = true;
  bool m_lastPlaying = false;
  bool m_lastEof = false;
  bool m_lastQueued = false;
  bool m_lastIdle = true;
  void syncToast();
  std::optional<WindowToast> m_toast; // lives as long as m_window
  Timer m_toastTimer;
  bool m_soundToast = false;
  std::uint64_t m_soundFails = 0;
#if !defined(__APPLE__)
  int m_inhibitInputs = -1;
#endif
  ResumePlace m_resume;
  Label* m_time = nullptr;
  Label* m_remaining = nullptr;
  Slider* m_seek = nullptr;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
