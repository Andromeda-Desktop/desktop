#pragma once

#include "render/core/thumbnail_service.h"
#include "render/scene/node.h"
#include "ui/controls/flex.h"

#include <filesystem>
#include <memory>
#include <string>

class Box;
class CoverArt;
class Glyph;
class Image;
class Label;
struct MusicAlbum;

// What the library's pages draw their items with: a cover or a video's picture with its name under it.

struct CellState {
  bool hovered = false;
  bool selected = false;
  bool ring = false;
};
void paintCell(Flex& cell, const CellState& state, float scale);

// The name and the smaller line under a tile's picture.
struct TileText {
  Label* name = nullptr;
  Label* detail = nullptr;
  TileText(Flex& tile, float scale);
  void show(const std::string& nameText, const std::string& detailText, float width);
  [[nodiscard]] static float height(const Renderer& renderer, float scale, bool detail);
};

struct VideoCard {
  std::filesystem::path path;
  std::string name;
  std::string detail;    // "1 h 12 min left"
  std::string length;    // in the corner of the picture
  float progress = -1.0F; // 0 to 1; less: not begun
};

// A frame of a video in a 16:9 box, how far it was watched along its lower edge, or its length in the corner. The service
// makes the picture; refresh() shows it once it is there.
class VideoPicture final : public Node {
public:
  VideoPicture(ThumbnailService& pictures, float scale);
  ~VideoPicture() override;
  // `height` 0: 16:9.
  void show(Renderer& renderer, const VideoCard& card, float width, float height = 0.0F);
  void refresh(Renderer& renderer);
  [[nodiscard]] static float heightFor(float width);

protected:
  void doLayout(Renderer& renderer) override;

private:
  void release();

  ThumbnailService& m_pictures;
  float m_scale;
  std::string m_path; // acquired at m_px
  int m_px = 0;
  float m_progress = -1.0F;
  Box* m_plate = nullptr;
  Glyph* m_glyph = nullptr;
  Image* m_image = nullptr;
  Box* m_track = nullptr;
  Box* m_seen = nullptr;
  Flex* m_badge = nullptr;
  Label* m_length = nullptr;
};

// Play in the corner of an album's cover. It comes with the pointer.
class CoverPlay final : public Node {
public:
  explicit CoverPlay(float scale);
  // Its place on a cover of this size.
  [[nodiscard]] static LayoutRect placeOn(float art, float scale);
  void show(bool shown, bool over);

protected:
  void doLayout(Renderer& renderer) override;

private:
  Box* m_circle = nullptr;
  Glyph* m_glyph = nullptr;
};

class AlbumTile final : public Flex {
public:
  explicit AlbumTile(float scale);
  // Whether a point of a cell, counted from its corner, is on Play.
  [[nodiscard]] static bool onPlay(float x, float y, float scale);
  void hoverPlay(bool over);
  [[nodiscard]] static float cellWidth(float scale);
  [[nodiscard]] static float cellHeight(const Renderer& renderer, float scale);
  void bind(Renderer& renderer, const MusicAlbum& album, const CellState& state, float pressScale);

private:
  float m_scale;
  CoverArt* m_art = nullptr;
  CoverPlay* m_play = nullptr;
  TileText m_text;
  bool m_hovered = false;
};

class VideoTile final : public Flex {
public:
  VideoTile(ThumbnailService& pictures, float scale);
  // As many tiles in a row as fit the width.
  [[nodiscard]] static std::size_t columns(float width, float scale);
  [[nodiscard]] static float cellHeight(const Renderer& renderer, float scale, float cellWidth, bool detail);
  void bind(Renderer& renderer, const VideoCard& card, float cellWidth, const CellState& state, float pressScale);
  void refresh(Renderer& renderer) { m_picture->refresh(renderer); }

private:
  float m_scale;
  VideoPicture* m_picture = nullptr;
  TileText m_text;
};

// "2 min left", "1 h 12 min left", "Under a minute left".
[[nodiscard]] std::string timeLeft(double seconds);
