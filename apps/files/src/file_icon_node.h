#pragma once

#include "core/files/file_info.h"
#include "render/scene/node.h"
#include "ui/files/file_icon.h"

#include <filesystem>

// A file's icon or thumbnail, bound at the first layout when the renderer is there.
class FileIconNode final : public Node {
public:
  FileIconNode(FileInfo info, std::filesystem::path path, ThumbnailService* thumbnails, float size)
      : m_info(std::move(info)), m_path(std::move(path)), m_thumbnails(thumbnails) {
    m_icon = static_cast<FileIcon*>(addChild(std::make_unique<FileIcon>(size)));
    setSize(size, size);
  }

protected:
  void doLayout(Renderer& renderer) override {
    if (!m_bound) {
      m_icon->bind(renderer, m_info, m_path, m_thumbnails);
      m_bound = true;
    }
    m_icon->layout(renderer);
  }

private:
  FileInfo m_info;
  std::filesystem::path m_path;
  ThumbnailService* m_thumbnails;
  FileIcon* m_icon = nullptr;
  bool m_bound = false;
};
