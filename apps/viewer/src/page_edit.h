#pragma once

#include "core/input/cursor_shape.h"
#include "core/timer_manager.h"
#include "document_model.h"
#include "helper_client.h"
#include "image_loader.h"
#include "page_words.h"
#include "render/core/texture_handle.h"
#include "ui/controls/multi_click.h"
#include "upload_retry.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

class AppWindow;
class Box;
class Button;
class Flex;
class Image;
class Node;
struct KeyboardEvent;
namespace desk {
  class FileChooser;
}

namespace viewer {

  // Edit: the text and pictures a page came with. A press on a line or paragraph puts the caret there, and what is typed
  // is set by the helper at once: the letters on screen are the page's own. A press on a picture moves, sizes, replaces
  // or removes it. Places are points of the page as it shows.
  class PageEdit {
  public:
    struct Host {
      AppWindow* window = nullptr;
      std::function<preview::HelperClient*()> helper; // of the document
      std::function<Node*(std::size_t page)> sheet;   // null while it is not in the scene
      std::function<PageSize(std::size_t page)> size; // in points, as it shows
      std::function<float()> zoom;                    // px of a point
      std::function<std::uint32_t(std::size_t page)> renderPage; // for RenderTile
      std::function<RectF(std::size_t page, const RectF&)> fromFile;
      std::function<RectF(std::size_t page, const RectF&)> toFile;
      std::function<std::pair<std::size_t, std::size_t>()> visible;
      // `made` gets what the reply says behind the pages, and draws them itself; without it they are drawn again.
      std::function<void(preview::HelperMsg msg, std::vector<std::uint8_t> body, std::optional<RectF> box,
                         std::function<void(std::span<const std::uint8_t>)> made, std::function<void(std::uint32_t error)> refused)>
          change;
      std::function<void(std::size_t page, const RectF&)> reveal; // scrolls when it is out of view
      std::function<void(std::size_t page)> draw; // the page again
      std::function<void(TextureHandle)> drop;    // no longer shown
      std::function<bool()> changing;             // other changes are on their way
      std::function<void()> bars;                 // what they say changed
      std::function<void()> history;              // the typing has another step to take back, or to make again
      std::function<void(std::string text)> toast;
      std::function<desk::FileChooser*()> chooser;
    };
    explicit PageEdit(Host host);
    ~PageEdit();
    PageEdit(const PageEdit&) = delete;
    PageEdit& operator=(const PageEdit&) = delete;

    void start();
    void stop();
    // What is being typed is in the document from now on.
    void finish();
    // The document changed in another way: what was read of its pages is no longer so.
    void changed();
    void look();    // reads the pages in view
    void settled(); // every page is drawn as the document is now

    void press(std::size_t page, annot::Point at, bool pressed, std::uint32_t time);
    void motion(std::size_t page, annot::Point at);
    [[nodiscard]] bool selecting() const { return m_selecting && m_open != nullptr; } // a drag over the open words
    void leave();
    [[nodiscard]] CursorShape cursor(std::size_t page, annot::Point at) const;
    [[nodiscard]] bool onKey(const KeyboardEvent& event); // while no text takes the keys
    // A step inside the open words; false: there is none.
    bool undo();
    bool redo();
    [[nodiscard]] bool writing() const { return m_open != nullptr; }
    [[nodiscard]] bool canUndo() const { return m_open && m_open->words.canUndo(); }
    [[nodiscard]] bool canRedo() const { return m_open && m_open->words.canRedo(); }

    void build(std::size_t page, Node& sheet); // into a page that was built
    void forget();                             // the pages are gone
    void forgetBar();
    void addTools(Flex& bar, bool wide);
    void addPicture(); // a file the user picks, into the page in view

  private:
    struct Block {
      RectF box;
      std::uint32_t kind = 0;
      std::uint32_t flags = 0;
      [[nodiscard]] bool picture() const { return kind == preview::kBlockPicture; }
    };
    struct Blocks {
      bool known = false;
      bool asked = false;
      std::uint32_t depth = 0; // changes the document held
      std::vector<Block> all;
      std::vector<std::uint32_t> colors; // of its words and boxes, those most used first
    };
    // A part of a page as the document has it now, over the picture of the whole page until that is drawn again.
    struct Piece {
      RectF box;
      TextureHandle texture;
    };
    struct Drawn { // of the words as they are now
      std::vector<std::pair<RectF, preview::HelperReply>> tiles;
      WordPlaces places;
      std::optional<std::size_t> caret;
    };
    struct Patch {
      std::size_t page = 0;
      std::vector<Piece> pieces;
      bool ended = false; // no more comes: it goes once its page is drawn
    };
    // The words that take the keys.
    struct Open {
      std::size_t page = 0;
      std::uint32_t block = 0;
      PageWords words;
      std::optional<PageWords::State> good; // what the page shows
      std::optional<std::size_t> caret;     // in what shows, while more is on its way
      std::map<std::uint32_t, std::string> fonts; // the file's, by annot::Look::font
      std::vector<annot::Look> looks;             // that the words had at first, one for each of those
      RectF covered;                        // all that looked another way at some time
      std::shared_ptr<Patch> patch;
      bool writing = false;
      bool more = false;    // words that were not sent yet
      bool ending = false;
      bool made = false;    // the page is no longer what it was
      bool closed = false;
    };
    struct Picture {
      std::size_t page = 0;
      std::uint32_t block = 0;
      RectF at;  // where the page has it
      RectF box; // where the frame is
      std::shared_ptr<Piece> look; // moves with the frame
    };
    struct Drag {
      enum class Kind : std::uint8_t { Move, NorthWest, NorthEast, SouthWest, SouthEast };
      Kind kind = Kind::Move;
      annot::Point grab;
    };
    struct Bar {
      annot::Look look;
      bool under = false;
      WordAlign align = WordAlign::Left;
      int kind = 0; // 0 nothing taken up, 1 words, 2 a picture
      bool operator==(const Bar&) const = default;
    };
    class Keys;

    void ask(std::size_t page);
    [[nodiscard]] std::optional<std::uint32_t> blockAt(std::size_t page, annot::Point at) const;
    void take(std::size_t page, annot::Point at); // up what is there
    void open(std::size_t page, std::uint32_t block, annot::Point at, bool again);
    void convert(std::size_t page, WordPlaces& places) const;
    void edited(); // the words changed
    void moved();  // the caret did
    void write(const std::shared_ptr<Open>& open);
    void show(const std::shared_ptr<Open>& open, WordPlaces places, std::optional<std::size_t> caret);
    void wear(const std::shared_ptr<Open>& open, const std::shared_ptr<Drawn>& drawn);
    void close(const std::shared_ptr<Open>& open);
    void refuse(std::uint32_t error);
    void key(std::uint32_t sym, std::uint32_t utf32, std::uint32_t modifiers, bool preedit);
    void copy();
    void focusKeys();
    void follow(); // the caret, with the view
    void blink(bool rest);

    void paint(std::size_t page);
    void placePatch(const std::shared_ptr<Patch>& patch);
    void dropPatch(const Patch& patch);
    [[nodiscard]] RectF frame(const RectF& box) const; // round words, in px of the sheet
    [[nodiscard]] std::optional<Drag::Kind> handleAt(annot::Point at) const;
    void lift(); // the look of the picture, off its page
    void dropPicture();
    void placePicture(const RectF& box);
    void choosePicture(const char* title, std::function<void(std::vector<std::uint8_t> body, float shape)> then); // body as PictureSwap takes it
    void swapPicture();
    void remove(); // the open words or the picture
    void syncBar();
    [[nodiscard]] Bar barNow() const;
    void style(const std::function<void(annot::Look&, bool&)>& change);
    [[nodiscard]] std::string fontName(const annot::Look& look) const;
    void fontMenu();
    void sizeMenu();
    void colorMenu();
    void alignMenu();

    Host m_host;
    std::map<std::size_t, Blocks> m_blocks; // by page
    bool m_active = false; // the word in hand
    std::uint64_t m_stamp = 0;              // goes up when what was read is out of date
    std::shared_ptr<Open> m_open;
    std::vector<std::shared_ptr<Patch>> m_patches;
    std::optional<Picture> m_picture;
    std::optional<Drag> m_drag;
    std::optional<std::pair<std::size_t, RectF>> m_wanted; // a picture to take up again once its page is read
    std::optional<std::pair<std::size_t, std::uint32_t>> m_hover;
    std::optional<std::pair<std::size_t, annot::Point>> m_waiting; // a press on a page that is being read
    std::uint64_t m_asked = 0; // the last press that opens a block
    bool m_selecting = false;
    MultiClick m_clicks;
    int m_pressCount = 0;
    std::vector<Node*> m_layers; // on the sheets, by page; the patches and then the marks
    Box* m_caret = nullptr;
    Timer m_blink;
    UploadRetry m_uploads;
    Timer m_again;
    bool m_caretShown = true;
    std::unique_ptr<Keys> m_keys;
    Bar m_bar;
    Button* m_fontButton = nullptr;
    Button* m_sizeButton = nullptr;
    Button* m_colorButton = nullptr;
    Button* m_alignButton = nullptr;
    preview::ImageDecoder m_decoder;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

  // The fonts of this computer that words are written in, by name.
  [[nodiscard]] const std::vector<std::string>& typeFamilies();

} // namespace viewer
