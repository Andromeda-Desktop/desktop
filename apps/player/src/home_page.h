#pragma once

#include "library_pane.h"
#include "ui/controls/scroll_view.h"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

class Button;
class CoverArt;
class Flex;

// The first page: what was not watched to its end, and what came last. One row of each, "See all" for the rest.
class HomePage final : public LibraryPageNode {
public:
  struct Host {
    std::function<void(LibraryPage page)> open;
    std::function<void(const LibraryPage& album)> playAlbum;
    std::function<void(const std::filesystem::path& video)> watch;
    std::function<void(const std::filesystem::path& video, float sceneX, float sceneY)> menu;
  };

  HomePage(const LibraryMedia& media, std::shared_ptr<LibraryPlace> place, Host host, float scale);

  // True with something to show.
  [[nodiscard]] static bool any(const LibraryMedia& media);

  bool onKey(const KeyboardEvent& event) override;
  void savePlace() override;
  [[nodiscard]] InputArea* focusArea() const noexcept override;
  [[nodiscard]] bool holdsFocus(const InputArea* focus) const override;
  void picturesChanged() override { markLayoutDirty(); }
  void lengthsChanged() override;

protected:
  LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override;
  void doLayout(Renderer& renderer) override;

private:
  struct Tile {
    Button* root = nullptr;
    VideoPicture* picture = nullptr; // of a video
    CoverArt* art = nullptr;         // of an album
    InputArea* playArea = nullptr;   // on the cover, with `play` in it
    CoverPlay* play = nullptr;
    std::optional<TileText> text;
    VideoCard card;
    std::optional<VideoFile> file; // where the length of the video comes from, once it is read
    std::size_t album = 0;
  };
  struct Shelf {
    Flex* row = nullptr;
    Button* all = nullptr;
    std::size_t total = 0;
    std::vector<Tile> tiles;
    std::size_t shown = 0;
    std::size_t columns = 1;
  };
  Shelf& addShelf(const char* title, LibraryPage::Kind all, std::size_t total);
  // Its picture or cover goes first into the column it returns.
  Flex& addTile(Shelf& shelf, std::function<void()> onClick);
  void addAlbum(Shelf& shelf, std::size_t index);
  void addVideo(Shelf& shelf, VideoCard card, std::optional<VideoFile> file = std::nullopt);
  // As many tiles as one line holds, all as wide.
  void fit(Renderer& renderer, Shelf& shelf, float room);
  struct At {
    std::size_t shelf = 0;
    std::size_t tile = 0;
  };
  // The tile with the keyboard, else the one that had it.
  [[nodiscard]] std::optional<At> at() const;

  LibraryMedia m_media;
  std::shared_ptr<LibraryPlace> m_place;
  Host m_host;
  float m_scale;
  ScrollView* m_scroll = nullptr;
  std::vector<std::unique_ptr<Shelf>> m_shelves;
  std::optional<At> m_at;
};
