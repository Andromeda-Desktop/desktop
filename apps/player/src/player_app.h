#pragma once

#include "app/desk_app.h"
#include "core/timer_manager.h"
#include "player_session.h"
#include "transport_progress.h"
#include "render/core/async_texture_cache.h"
#include "ui/controls/scroll_view.h"

#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>

namespace desk { class FileChooser; }
class Box;
class Button;
class Renderer;
class Image;
class Label;
class MediaSessionMacos;
class MprisServer;
class MusicLibrary;
class ProgressBar;
class Slider;
struct zwp_idle_inhibitor_v1;

// andromeda-player: one window, one libmpv core (loaded on the first play), MPRIS, resume position per file.
class PlayerApp final : public DeskApp {
public:
  static constexpr const char* kAppId = "dev.andromeda.Player";
  PlayerApp();
  ~PlayerApp() override;

protected:
  void startup() override;
  void open(const std::vector<std::string>& uris, const std::string& activationToken) override;
  void action(const std::string& name, const std::vector<std::string>& parameter, const std::string& activationToken) override;
  AppWindow& createWindow() override;
  void windowClosed(AppWindow& window) override;
  void windowSurfaceLost(AppWindow& window) override;
  void shutdown() override { saveResume(); }

private:
  bool openSelection(const std::vector<std::string>& uris, const std::string& activationToken);
  bool play(const std::string& path, std::span<const std::string> remainingUris = {});
  void togglePip();
  void playAlbum(const std::string& title, const std::string& artist);
  void playPlaylist(const std::string& name, std::size_t start);
  enum class LibraryView : std::uint8_t { NowPlaying, Albums, Artists, Songs, Playlists };
  [[nodiscard]] bool libraryShown() const;
  void updateSidebar();
  void showView(LibraryView view);
  // One library level above the view list: an album, a playlist or an artist.
  struct LibraryLevel {
    enum class Kind { Album, Playlist, Artist } kind;
    std::size_t index = 0;
    std::string artist;
  };
  bool libraryBack();
  void libraryForward();
  // Opens a level from the view; a new level drops the Forward history.
  void openLevel(LibraryLevel level, bool fromHistory = false);
  void playAlbumAt(std::size_t album, std::size_t index);
  void playSongsAt(std::size_t index);
  void playAlbumShuffled(std::size_t album);
  void playQueue(const std::vector<std::string>& paths, bool albumGain, std::size_t start);
  [[nodiscard]] std::unique_ptr<Node> buildLibrary(Renderer& renderer, float scale, float width);
  [[nodiscard]] std::unique_ptr<Node> buildNowPlaying(Renderer& renderer, float scale);
  [[nodiscard]] std::unique_ptr<Node> buildArt(Renderer& renderer, const std::filesystem::path& path, float size, float scale);
  [[nodiscard]] AppWindow* videoHost() const;
  void releaseInhibitor();
  [[nodiscard]] std::unique_ptr<Node> buildPipContent(float width, float height);
  void onPlayerChanged(bool seeked);
  void saveResume();
  void updateInhibit();
  bool placeVideo();
  void openTracks();
  void restoreSubtitleStyle();
  bool m_styleRestored = false;
  void showMenu(Button& anchor, std::vector<ContextMenuControlEntry> entries, std::function<void(std::int32_t)> pick);
  void openChapters();
  void openPlayback();
  [[nodiscard]] std::unique_ptr<Node> buildCapsule(float scale, float width, float height);
  [[nodiscard]] std::unique_ptr<Slider> buildSeek(float scale, bool compact);
  void clearTransport();
  void updateCapsule();
  void syncTimeline();
  void previewAt(std::optional<double> position);
  void requestThumbnail();
  void syncCapsuleGlass(bool moving = false);
  void syncCaptionPosition();
  void chooseSubtitle();
  void forgetControls(AppWindow& window);
  void resetControls();
  void showControls();
  void updateTransport();
  void updatePipProgress();
  [[nodiscard]] std::unique_ptr<Node> buildContent(Renderer& renderer, float width, float height);
  [[nodiscard]] static std::string resumeKey(const std::string& path);

  [[nodiscard]] MpvPlayer& mpv() noexcept { return m_session.engine(); }
  [[nodiscard]] const MpvPlayer& mpv() const noexcept { return m_session.engine(); }

  PlayerSession m_session;
#if defined(__APPLE__)
  std::unique_ptr<MediaSessionMacos> m_media;
#else
  std::unique_ptr<MprisServer> m_mpris;
#endif
  AsyncTextureCache m_artCache;
  std::string m_looseArtPath;
  std::filesystem::path m_looseArt;
  AppWindow* m_window = nullptr;
  std::unique_ptr<MusicLibrary> m_library;
  ScrollViewState m_libraryScroll;
  LibraryView m_view = LibraryView::Albums;
  std::optional<std::size_t> m_openAlbum;
  std::optional<std::size_t> m_openPlaylist;
  std::string m_openArtist;
  std::vector<LibraryLevel> m_forward; // levels Back left, newest last
  bool m_lastHasVideo = false;
  std::string m_nowPlayingPath;
  bool m_volumeRestored = false;
  Node* m_controlsBar = nullptr;
  Node* m_pipControls = nullptr;
  ProgressBar* m_pipProgress = nullptr;
  std::optional<TransportProgress::Key> m_shownPipProgress;
  std::unique_ptr<desk::FileChooser> m_chooser;
  bool m_choosingSubtitle = false;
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
  Button* m_nextButton = nullptr;
  Button* m_playButton = nullptr;
  Button* m_pipPlayButton = nullptr;
  float m_controlsMix = 1.0F;    // its opacity, on spring.fade / spring.fade_out
  AnimationManager::Id m_controlsAnim = 0;
  void fadeControls(AppWindow& host, bool in);
  // Audio-only panes give the bar's strip back while it is hidden; a rebuild follows only when that changes.
  [[nodiscard]] bool paneReservesBar() const;
  void refitPane(AppWindow& host);
  bool m_paneReservesBar = true;
  AppWindow* m_pip = nullptr; // the picture-in-picture window while the video is in it
#if !defined(__APPLE__)
  zwp_idle_inhibitor_v1* m_inhibitor = nullptr;
#endif
  std::string m_pending;           // a file opened before the window exists
  bool m_controlsVisible = true;
  Timer m_hideControls;
  std::int64_t m_savedAtSecond = -1;
  std::optional<TransportProgress::Key> m_shownProgress;
  bool m_shownSeekable = false;
  bool m_lastPaused = true;
  bool m_lastEof = false;
  bool m_lastQueued = false;
  bool m_lastIdle = true;
#if !defined(__APPLE__)
  int m_inhibitInputs = -1;
#endif
  struct Resume {
    std::string path;
    double position = 0.0;
    double duration = 0.0;
    bool eof = false;
  };
  Resume m_resume; // the last loaded file's position, kept past Stop
  Label* m_time = nullptr;
  Label* m_remaining = nullptr;
  Slider* m_seek = nullptr;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
