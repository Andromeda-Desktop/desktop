#pragma once

#include "media_tiles.h"
#include "render/animation/animation_manager.h"
#include "render/scene/node.h"
#include "ui/controls/scroll_view.h"
#include "ui/files/type_ahead.h"
#include "video_library.h"
#include "watch_history.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class Box;
class InputArea;
class MusicLibrary;
class VirtualGridView;
class VirtualListView;
struct KeyboardEvent;
struct MusicAlbum;
struct MusicTrack;

struct LibraryPage {
  // Watching and Lately are all of what Home shows the first of.
  enum class Kind : std::uint8_t { Home, Albums, Artists, Songs, Videos, Playlists, Album, Artist, Playlist, Search, Watching, Lately };
  Kind kind = Kind::Home;
  // Names the item across a scan, which moves the indices. Album: the path of one of its tracks; Artist: the name;
  // Playlist: its file; Search: what was typed.
  std::string key;
};

// What the pages show; all of it outlives them.
struct LibraryMedia {
  const MusicLibrary& music;
  VideoLibrary& videos;
  const WatchHistory& history;
  const std::vector<WatchCard>& watching;
  ThumbnailService& pictures;
};

[[nodiscard]] VideoCard videoCard(const WatchCard& card);
// Reads the length of the video when nobody has looked at it yet.
[[nodiscard]] VideoCard videoCard(const VideoFile& video, const LibraryMedia& media);
// The albums, the one that got a song last first.
[[nodiscard]] std::vector<std::size_t> latelyAdded(const MusicLibrary& library);

[[nodiscard]] LibraryPage albumPage(const MusicLibrary& library, const MusicAlbum& album);
// The album or playlist of the page, an artist's first album, 0 for a section; nullopt when the library lost the item.
[[nodiscard]] std::optional<std::size_t> pageIndex(const MusicLibrary& library, const LibraryPage& page);

// Where the user is on a page. It outlives the page's nodes: Back, a window rebuild or a new scan builds the page again
// from it.
struct LibraryPlace {
  // Where the cursor's item stood in the viewport at a scroll offset; void once the offset or the cursor changed.
  struct Anchor {
    float offset = 0.0F;
    float top = 0.0F;
  };
  ScrollViewState scroll;
  std::optional<std::size_t> cursor;
  std::string cursorKey; // names the cursor's item across a scan
  std::optional<Anchor> anchor;
  bool focused = false; // the page had the keyboard focus when the user left it
};

// A page of the library, with one stop for the keyboard.
class LibraryPageNode : public Node {
public:
  // Moves the cursor, activates and selects by typing, as Files' list does. True when the key was for the page.
  virtual bool onKey(const KeyboardEvent& event) = 0;
  // Notes in the place what a page built from it later needs to stand where this one stands.
  virtual void savePlace() = 0;
  // The keyboard focus or its visibility changed.
  virtual void syncFocus() {}
  [[nodiscard]] virtual InputArea* focusArea() const noexcept = 0;
  [[nodiscard]] virtual bool holdsFocus(const InputArea* focus) const { return focus != nullptr && focus == focusArea(); }
  // The service made a picture, or the length of a video was read.
  virtual void picturesChanged() {}
  virtual void lengthsChanged() {}
};

// One page of the library: tracks, artists and playlists as a list, albums and videos as a grid, the page's heading
// scrolling with them. Only the items on screen have nodes. The page shows the library of its construction: after a
// new scan the owner replaces it.
class LibraryPane final : public LibraryPageNode {
public:
  // `open` and `play` may ask for another page; they must not free this one before they return.
  struct Host {
    std::function<void(LibraryPage page)> open;
    std::function<void(std::size_t index)> play; // the track at this place of the page
    std::function<void(const LibraryPage& album)> playAlbum;
    std::function<void()> shuffle;
    std::function<void(const std::filesystem::path& video)> watch;
    // The menu of a song, a video or a playlist, for a secondary click at a scene position.
    std::function<void(std::size_t index, float sceneX, float sceneY)> menu;
    // The "+" of a song, and of an album's heading (no index): the playlists to put it in, under the button.
    std::function<void(std::optional<std::size_t> index, const Node& button)> collect;
    std::function<void(std::size_t index)> remove; // the Delete key on a song of a playlist
    // A song of a playlist goes before the one at `to`, one past the last for the end.
    std::function<void(std::size_t from, std::size_t to)> move;
  };

  LibraryPane(const LibraryMedia& media, LibraryPage page, std::shared_ptr<LibraryPlace> place, Host host, float scale);
  ~LibraryPane() override;

  // Marks the rows of the track at `path`; empty marks none. True when a row changed.
  bool setPlaying(std::string_view path, bool paused);
  bool onKey(const KeyboardEvent& event) override;
  void savePlace() override;
  void syncFocus() override;
  [[nodiscard]] InputArea* focusArea() const noexcept override { return m_focus; }
  void picturesChanged() override;
  void lengthsChanged() override;
  [[nodiscard]] const LibraryPage& page() const noexcept { return m_page; }
  // The file of the song at this place of the page; null on a page without songs.
  [[nodiscard]] const std::filesystem::path* songAt(std::size_t index) const;
  // The video at this place of the page; null when something else stands there.
  [[nodiscard]] const std::filesystem::path* videoAt(std::size_t index) const;
  // The playlist at this place of the Playlists page.
  [[nodiscard]] std::optional<std::size_t> playlistAt(std::size_t index) const;

protected:
  LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override;
  void doLayout(Renderer& renderer) override;

private:
  struct Heading;
  class HeadingNode;
  class ListItem;
  class Rows;
  class Tiles;
  static constexpr std::size_t kNoTrack = static_cast<std::size_t>(-1);

  struct Video {
    VideoFile file;
    std::optional<WatchCard> card; // Keep watching
    std::string folder;
  };
  struct Row {
    std::size_t track = kNoTrack; // index in the library's tracks
    std::optional<std::size_t> video; // index in m_videos
    std::size_t target = 0;       // the album or playlist it opens; Search: the track's album, for its cover
    int number = 0;
    std::string name;             // shown when it is not a library track
    bool playing = false;
  };

  [[nodiscard]] bool listsSongs() const;
  [[nodiscard]] bool showsAlbums() const; // in a grid
  [[nodiscard]] bool showsVideos() const; // in a grid
  void addVideos(const std::vector<VideoFile>& videos, const std::string& folder);
  [[nodiscard]] VideoCard cardOf(const Video& video) const;
  void buildRows();
  void buildList();
  void buildGrid();
  void buildEmpty();
  void prepareFocus(InputArea& area);
  void prepareGrid(Renderer& renderer);
  [[nodiscard]] float headingHeight(Renderer& renderer, float width);
  [[nodiscard]] const MusicTrack* trackOf(const Row& row) const;
  [[nodiscard]] const MusicAlbum* albumOf(const Row& row) const;
  [[nodiscard]] std::string_view nameOf(const Row& row) const;
  [[nodiscard]] std::string keyOf(const Row& row) const;
  [[nodiscard]] bool hasKey(const Row& row, std::string_view key) const;
  [[nodiscard]] const std::filesystem::path* pathOf(std::size_t index) const;
  [[nodiscard]] ScrollView& scrollView() const;
  [[nodiscard]] float itemTop(std::size_t index) const;
  [[nodiscard]] float itemHeight() const;
  [[nodiscard]] float rowHeight() const; // of the list
  void restoreCursor();
  void arrangeView(Renderer& renderer);
  void restoreAnchor(Renderer& renderer);
  void setCursor(std::size_t index, bool reveal);
  void reveal(std::size_t index);
  void press(std::optional<std::size_t> index);
  void activate(std::size_t index);
  void playAlbum(std::size_t index);
  // A song dragged by its handle: a line shows where it would go.
  void grab(std::size_t index, float sceneY);
  void drag(float sceneY);
  void drop();
  void endDrag();
  void moveSong(std::size_t from, std::size_t to);

  LibraryMedia m_media;
  const MusicLibrary& m_library;
  LibraryPage m_page;
  std::optional<std::size_t> m_index; // of the page's album or playlist
  std::shared_ptr<LibraryPlace> m_place;
  Host m_host;
  float m_scale;
  std::vector<Row> m_rows;
  std::vector<Video> m_videos;
  struct Section {
    std::size_t first = 0; // row
    std::string title;
  };
  std::vector<Section> m_sections; // Videos: a folder each; without any the page is one
  std::uint64_t m_picturesShown = 0; // the service's revision
  std::uint64_t m_videoRevision = 0; // rises with each picture and length
  float m_cellWidth = 0.0F; // of a video
  std::unique_ptr<Heading> m_heading;
  std::unique_ptr<HeadingNode> m_headingProbe; // measures the heading; never on screen
  float m_headingHeight = 0.0F;
  float m_tileHeight = 0.0F;
  std::unique_ptr<Rows> m_rowAdapter;
  std::unique_ptr<Tiles> m_tileAdapter;
  VirtualListView* m_list = nullptr;
  VirtualGridView* m_grid = nullptr; // albums and videos; else m_list
  Node* m_empty = nullptr; // over the list of a page without rows
  InputArea* m_focus = nullptr;
  Renderer* m_renderer = nullptr; // the last layout's; the grid binds tiles without one
  TypeAhead m_typeAhead;
  std::string m_playingPath;
  bool m_paused = false;
  bool m_ring = false;
  bool m_artists = false; // the page's tracks have more than one artist to tell apart
  int m_lastNumber = 0;
  double m_longest = 0.0;
  struct Drag {
    std::size_t from = 0;
    float startY = 0.0F;
    std::optional<std::size_t> to; // once the pointer moved
  };
  std::optional<Drag> m_drag;
  Box* m_dropLine = nullptr;
  std::optional<std::size_t> m_pressed;
  float m_pressScale = 1.0F;
  AnimationManager::Id m_pressAnim = 0;
};
