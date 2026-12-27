#pragma once

#include "core/files/file_info.h"

#include "render/scene/node.h"

#include <cstdint>
#include <array>
#include <filesystem>
#include <optional>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

class Box;
class Image;
class Label;
class Renderer;
class ThumbnailService;
struct FileArt;

// The drawn icon of one file or folder (DESIGN.md "Files v2 icons and previews", mockup sections 0-1): full-colour
// folders that show up to 3 of their items, an emblem on the user folders, and a page per document type with its
// coloured badge. Square, `size` logical px (64 in the icons view, 16 to 20 in lists).
class FileIcon final : public Node {
public:
  // What a folder shows inside it, newest first.
  enum class Peek : std::uint8_t { Page, Sheet, Pdf, Image };

  explicit FileIcon(float size);
  ~FileIcon() override;
  // `thumbnails` (may be null) supplies image and video previews, also for pictures inside folders; the drawn art
  // shows until one is ready. `duration` ("0:42", "" while unknown) labels a video.
  void bind(Renderer& renderer, const FileInfo& info, const std::filesystem::path& path, ThumbnailService* thumbnails,
            std::string_view duration = {});

  // `changed` runs on the main thread when a folder's peek finishes reading; remove it before its owner dies.
  static int addPeekListener(std::function<void()> changed);
  static void removePeekListener(int id);

protected:
  void doLayout(Renderer& renderer) override;

private:
  void bindFolder(Renderer& renderer, const std::filesystem::path& path, std::int64_t mtimeNs);
  void bindArt(Renderer& renderer, const char* asset, float fraction);
  // The square texture as the icon's lowest picture, `offset` in from its top left corner.
  void showBack(Renderer& renderer, std::shared_ptr<FileArt> art, float side, float offset);
  void buildFolder();
  void showDuration(Renderer& renderer, float right, float bottom);
  void releaseMiniThumbs();
  void hideAll();
  void releaseThumb();
  bool bindThumb(Renderer& renderer, const std::filesystem::path& path, ThumbnailService* thumbnails, bool video);

  float m_size;
  Image* m_back = nullptr; // folder rear, or the whole art for the other kinds
  // Made by the first bind that shows them: most icons are a single picture.
  std::vector<Box*> m_minis; // up to 3 items inside a folder
  std::vector<std::array<Box*, 6>> m_miniLines; // per mini: a coloured head (or sheet header), then 5 text lines
  std::array<Image*, 3> m_miniThumbs{}; // per mini: the picture's own thumbnail
  std::array<std::string, 3> m_miniThumbPaths; // acquired from m_thumbs; released on rebind
  int m_miniThumbPx = 0;
  Image* m_front = nullptr;  // folder front flap
  Image* m_emblem = nullptr; // user folder emblem
  Image* m_thumb = nullptr;
  // The pictures m_back, m_front and m_emblem hold.
  std::shared_ptr<FileArt> m_backArt;
  std::shared_ptr<FileArt> m_frontArt;
  std::shared_ptr<FileArt> m_emblemArt;
  Box* m_play = nullptr;
  Box* m_duration = nullptr;
  Label* m_durationText = nullptr;
  ThumbnailService* m_thumbs = nullptr;
  std::string m_thumbPath; // acquired from m_thumbs; released on rebind
  int m_thumbPx = 0;
  // The last bind, so a move to an output with another scale draws the art again at the new pixel size.
  std::optional<FileInfo> m_boundInfo;
  std::filesystem::path m_boundPath;
  ThumbnailService* m_boundThumbs = nullptr;
  std::string m_boundDuration;
  float m_boundScale = 0.0F;
};

// One place icon from the Files art set (sidebar rows, tabs, This PC): the texture loads at the first layout, so a
// row can be built without a renderer.
class PlaceIcon final : public Node {
public:
  PlaceIcon(std::string asset, float size);

protected:
  void doLayout(Renderer& renderer) override;

private:
  std::string m_asset;
  float m_size;
  Image* m_image = nullptr;
  std::shared_ptr<FileArt> m_art; // the picture m_image holds
  int m_loadedPx = 0; // texture size in buffer px; reloads when the output scale changes
};
