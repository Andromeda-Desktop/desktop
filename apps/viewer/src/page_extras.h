#pragma once

#include "document_model.h"
#include "helper_client.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class AppLoop;
class AppWindow;
class Box;
class Button;
class Label;
class Node;

namespace viewer {

  class PictureNode;

  // How page numbers are written: "3", "3 / 12", "Page 3", "३", "३ / १२", "पृष्ठ ३".
  inline constexpr std::size_t kNumberPatterns = 6;
  [[nodiscard]] std::string numberExample(std::size_t pattern, long n, long all);
  // What PagesNumber and PagesWatermark take: the place is 0 to 2 at the top, 3 to 5 at the bottom.
  struct PageNumbers {
    std::size_t pattern = 0;
    std::uint32_t place = 4;
    float size = 10.0F;
    int first = 1;
  };
  struct PageWatermark {
    std::string words;
    std::uint32_t rgb = 0x7a7a82;
    float strong = 0.25F;
    bool slanted = true;
  };
  [[nodiscard]] std::vector<std::uint8_t> body(const PageNumbers& numbers, const std::vector<std::size_t>& pages);
  [[nodiscard]] std::vector<std::uint8_t> body(const PageWatermark& mark, const std::vector<std::size_t>& pages);

  // The popovers for what goes on every page (numbers, a watermark) and for cropping. Each shows a page of the document as
  // it will be; the document changes with the button at the end.
  class PageExtras {
  public:
    struct Host {
      AppLoop* loop = nullptr;
      AppWindow* window = nullptr;
      std::function<preview::HelperClient*()> helper;
      std::function<PageSize(std::size_t page)> size; // in points
      std::function<std::size_t()> count;
      std::function<std::vector<std::size_t>()> chosen;
      std::function<void(preview::HelperMsg msg, std::vector<std::uint8_t> body)> change;
    };
    explicit PageExtras(Host host);

    enum class What : std::uint8_t { Numbers, Watermark, Crop };
    void open(What what, const Node* anchor);

  private:
    struct Picture {
      std::vector<std::uint8_t> pixels;
      std::uint32_t width = 0;
      std::uint32_t height = 0;
    };
    [[nodiscard]] std::unique_ptr<Node> build(float s);
    [[nodiscard]] std::unique_ptr<Node> buildPreview(float s);
    void addNumbers(Node& column, float s, float width);
    void addWatermark(Node& column, float s, float width);
    void addCrop(Node& column, float s, float width);
    void addPages(Node& column, float s, float width);
    void addButtons(Node& column, float s, float width);
    void rebuild();
    void readStamps();
    void askPicture();
    void overlay(); // what the document will have, on the picture
    void placeFrame();
    void fitToWords();
    [[nodiscard]] std::vector<std::size_t> pages() const; // that it is for
    [[nodiscard]] std::size_t shownPage() const;
    [[nodiscard]] std::string number(std::size_t page) const;
    void apply();
    void takeOff();
    [[nodiscard]] float previewWidth() const;
    [[nodiscard]] float previewHeight() const;
    [[nodiscard]] float height() const;

    Host m_host;
    What m_what = What::Numbers;
    const Node* m_anchor = nullptr;
    bool m_all = true;
    std::optional<std::size_t> m_shown; // the page of m_picture
    Picture m_picture;
    bool m_hasNumbers = false; // the document, now
    bool m_hasWatermark = false;

    std::size_t m_pattern = 0;
    std::uint32_t m_place = 4;
    float m_size = 10.0F;
    int m_first = 1;
    bool m_skipCover = false;

    std::string m_words;
    std::uint32_t m_rgb = 0x7a7a82;
    float m_strong = 0.25F;
    bool m_slanted = true;

    RectF m_crop{0.0F, 0.0F, 1.0F, 1.0F}; // of the page's sides

    // Of the content that shows; null while it is closed.
    Node* m_sheet = nullptr;
    PictureNode* m_view = nullptr;
    Node* m_layer = nullptr;
    Button* m_do = nullptr;
    struct Hold {
      int x = 0; // -1 the left side, 1 the right one, 0 neither
      int y = 0;
      RectF from;
      float atX = 0.0F;
      float atY = 0.0F;
    };
    std::optional<Hold> m_hold;
    std::uint64_t m_asked = 0;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace viewer
