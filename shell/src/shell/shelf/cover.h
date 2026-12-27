#pragma once

#include "render/core/texture_handle.h"
#include "render/scene/node.h"
#include "shell/shelf/first_page.h"
#include "shell/shelf/held_files.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class Box;
class FileIcon;
class Flex;
class Glyph;
class Image;
class Label;
struct FileInfo;

namespace shelf {
  // One thing that stands on a board of the Shelf: a file as a book with its first page over its name, a screenshot as a
  // framed picture, or the free place after the last held thing. It stands on the lower edge of its node.
  class Cover final : public Node {
  public:
    enum class Look : std::uint8_t { Book, Picture, Place };
    enum class Act : std::uint8_t { Keep, Reveal, Remove };
    struct Item {
      Look look = Look::Book;
      Kind kind = Kind::File;
      std::string name;
      std::string text; // a link's site or a note's words
      std::filesystem::path path;
      std::shared_ptr<const FileInfo> info; // null once the file is gone, and for links and notes
      std::vector<Act> acts; // the round buttons it shows under the pointer, from its outer corner in
    };

    explicit Cover(float scale);

    void bind(Item item, bool ring, bool hover);
    // An invalid texture and a null page show a drawn page; a picture still `pending` shows its empty frame until then.
    void showPreview(Renderer& renderer, TextureHandle preview, bool pending, const FirstPage* page);
    // The long edge of the preview it asks for; 0 for what has none.
    [[nodiscard]] int previewPixels() const noexcept;
    // The round button at this point, also while it does not show.
    [[nodiscard]] std::optional<Act> actAt(float x, float y) const;
    void setActHover(std::optional<Act> act);
    [[nodiscard]] const std::filesystem::path& path() const noexcept { return m_item.path; }
    [[nodiscard]] const std::shared_ptr<const FileInfo>& info() const noexcept { return m_item.info; }

  private:
    struct Button {
      Box* back = nullptr;
      Glyph* glyph = nullptr;
    };
    enum class Drawn : std::uint8_t { None, Lines, Grid, Slide, Zip, Levels, Icon, Letter };

    void doLayout(Renderer& renderer) override;
    void lift(bool up);
    [[nodiscard]] LayoutRect buttonRect(std::size_t at) const;
    [[nodiscard]] Drawn drawn() const;
    void drawPage(Renderer& renderer, float w, float h);
    Box& mark(std::size_t& used, float x, float y, float w, float h, const Color& color, float radius = 0.0F);

    float m_scale;
    Item m_item;
    bool m_hasPreview = false, m_pending = false, m_hover = false;
    std::array<float, 4> m_shown{0.0F, 0.0F, 1.0F, 1.0F}; // the part of the preview's texture that shows
    int m_previewW = 0, m_previewH = 0;
    std::optional<FirstPage> m_page;
    std::uint32_t m_lift = 0;
    Box* m_foot;
    Node* m_stand; // all that the pointer lifts
    Box* m_ring;
    Box* m_shadow;
    Node* m_book; // cut to the corners
    Box* m_paper;
    Image* m_preview;
    std::vector<Box*> m_marks;
    Node* m_art;
    Label* m_print;
    Node* m_iconHolder;
    FileIcon* m_icon = nullptr;
    std::shared_ptr<const FileInfo> m_iconInfo;
    Box* m_band;
    Box* m_hinge;
    Label* m_name;
    Box* m_badge;
    Label* m_badgeText;
    Flex* m_place;
    std::array<Button, 2> m_buttons;
  };
}
