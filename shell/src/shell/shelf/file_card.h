#pragma once

#include "render/core/texture_handle.h"
#include "render/scene/node.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

class Box;
class FileIcon;
class Glyph;
class Image;
class Label;
struct FileInfo;

namespace shelf {
  // One file of the compact Shelf, drawn to fill its own size: the newest one large beside its facts, an earlier one as
  // a preview over its name, a screenshot as the picture alone.
  class FileCard final : public Node {
  public:
    enum class Look : std::uint8_t { Lead, Card, LeadPicture, Picture };
    struct File {
      std::string name;
      std::filesystem::path path;
      std::shared_ptr<const FileInfo> info; // null once the file is gone
      std::string when;                     // the leads
      std::string pixels;                   // the lead picture: "1920 × 1080"
    };

    explicit FileCard(float scale);

    void bind(Look look, File file, bool ring, bool hover);
    // An invalid texture shows the drawn page; a picture still `pending` shows its empty plate until it is there.
    void showPreview(Renderer& renderer, TextureHandle preview, bool pending);
    // The long edge of the preview this card asks for.
    [[nodiscard]] int previewPixels() const noexcept;
    // The round button of the lead that shows its file in Files.
    [[nodiscard]] bool overFolderButton(float x, float y) const;
    void setFolderHover(bool hover);

  private:
    void doLayout(Renderer& renderer) override;
    void placeIcon(Renderer& renderer, float size, float x, float y, float turn);
    void placeText(Renderer& renderer, Label& label, float x, float y, float width);
    [[nodiscard]] bool picture() const noexcept { return m_look == Look::Picture || m_look == Look::LeadPicture; }

    float m_scale;
    Look m_look = Look::Card;
    File m_file;
    bool m_hasPreview = false, m_pending = false;
    Box* m_ring;
    Box* m_back;
    Box* m_stage;
    Node* m_iconHolder;
    FileIcon* m_icon = nullptr;
    float m_iconSize = 0.0F;
    std::shared_ptr<const FileInfo> m_iconInfo;
    Image* m_preview;
    Label* m_when;
    Label* m_name;
    Label* m_fact;
    Box* m_open;
    Label* m_openText;
    Box* m_folder;
    Glyph* m_folderGlyph;
  };
}
