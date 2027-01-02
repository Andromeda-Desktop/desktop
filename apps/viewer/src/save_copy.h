#pragma once

#include "copy_sheet.h"
#include "core/timer_manager.h"
#include "helper_client.h"
#include "office_places.h"
#include "tab_set.h"
#include "ui/palette.h"
#include "ui/controls/label.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class AppLoop;
class AppWindow;
class Box;
class Button;
class LinkShare;
class Node;
namespace desk {
  class FileChooser;
}

namespace viewer {

  class PictureNode;

  // The popover that saves a document as another file: a smaller, locked or cleaned PDF, or pictures of its pages; and
  // sends that copy to a phone or by mail. A helper of its own makes the copy, so the pages keep drawing meanwhile.
  class SaveCopy {
  public:
    struct Host {
      AppLoop* loop = nullptr;
      AppWindow* window = nullptr;
      desk::FileChooser* chooser = nullptr;
      LinkShare* link = nullptr; // null without a session bus
      std::filesystem::path path;
      std::optional<FileId> version; // of the file, when the document is as it is there; null: it has changes
      std::size_t page = 0;             // in view
      std::vector<float> widths;        // of the pages, in points
      bool sealed = false;              // a copy that is written anew loses its seal
      // Gives the document with all its changes, not locked; null when that failed.
      std::function<void(std::function<void(std::shared_ptr<preview::SharedFd>)>)> document;
      std::function<const Node*()> anchor;
      std::function<void(bool open)> shown;
      std::function<void(std::string text, std::string action, std::function<void()> run)> toast;
      std::function<void(std::vector<OfficePlace> places)> look; // on the pages
      std::function<void()> saved; // a PDF with all of the document in it was written
    };

    explicit SaveCopy(Host host);
    ~SaveCopy();
    SaveCopy(const SaveCopy&) = delete;
    SaveCopy& operator=(const SaveCopy&) = delete;

    // The document as it is now; the choices of the last time stay.
    void open(Host host);
    // The same, at the pictures inside it.
    void openInside(Host host);
    // A copy is being written: closing now would leave it unfinished.
    [[nodiscard]] bool writing() const noexcept { return m_writing; }

  private:
    enum class As : std::uint8_t { Pdf, Word, Excel, Pictures };
    struct Info {
      std::uint64_t bytes = 0;
      bool picture = false; // one can get smaller
      std::uint32_t hidden = 0;
      std::string author;
    };
    struct Crop {
      std::vector<std::uint8_t> pixels;
      std::uint32_t width = 0;
      std::uint32_t height = 0;
    };
    using Written = std::function<void(bool ok)>;

    void load();
    void ask(); // the helper, once it has the document
    void dropHelper();
    void forgetPassword(); // no longer than the copy needs it
    [[nodiscard]] float height() const;
    void present(); // opens the popover, unless it did
    void arrived(); // what it waits for, or what came after it opened
    [[nodiscard]] std::unique_ptr<Node> build(float s);
    [[nodiscard]] std::unique_ptr<Node> buildTiles();
    [[nodiscard]] std::unique_ptr<CopySheet::Rows> buildRows(); // the choices of the kind that is picked
    [[nodiscard]] std::unique_ptr<Node> buildPictures();
    [[nodiscard]] std::unique_ptr<Node> buildHidden();
    [[nodiscard]] std::unique_ptr<Node> buildFoot();
    [[nodiscard]] std::unique_ptr<Label> words(std::string text, ColorRole role, FontWeight weight = FontWeight::Normal) const;
    [[nodiscard]] std::unique_ptr<Node> choice(const char* glyph, std::string name, std::string about, bool on, std::function<void(bool)> changed) const;
    [[nodiscard]] CopySheet::Space space() const;
    void addKnown(CopySheet::Rows& rows, bool shown); // what only the helper knows of
    void update(); // after the event that asked: what shows follows, and the card takes the size it now has
    void showTiles();
    void syncRows();
    void forgetNodes();
    void forgetRows();
    [[nodiscard]] bool canSave() const;
    [[nodiscard]] bool noteShown() const noexcept { return m_words != Words::Yes || m_failed; }
    [[nodiscard]] std::string noteText() const;
    void remake();  // the copy follows the choices
    void sendMake(const std::string& password, std::function<void(std::optional<std::uint64_t> bytes)> done);
    void requestCrop(bool then);
    void showCrop(bool then, Crop crop);
    void showThen(); // the copy's picture, when it is not there yet
    void showSize();
    [[nodiscard]] bool plain() const; // the copy is the document as it is
    void save();
    void choose(const std::string& name, bool folder); // where it goes, then writes it
    // With the password when there is one, into a new file that takes its name once it is whole.
    void writePdf(const std::filesystem::path& target, Written done);
    [[nodiscard]] bool office() const { return m_as == As::Word || m_as == As::Excel; }
    void askWords(); // whether the pages have any
    // A Word or Excel file. `places`: what to look at in it.
    void writeOffice(const std::filesystem::path& target, std::function<void(bool ok, std::vector<OfficePlace> places)> done);
    void stopOffice();
    // `done`: whether they were written, and what to show: their folder, or the one there is.
    using Pictured = std::function<void(bool ok, const std::filesystem::path& shown)>;
    void writePictures(const std::filesystem::path& target, Pictured done);
    void askInside(); // which pictures the document has
    void writeInside(const std::filesystem::path& target, Pictured done);
    [[nodiscard]] std::string insideText() const;
    void writePicture(std::vector<std::pair<std::size_t, std::filesystem::path>> left, std::size_t count, Written done);
    void ended(bool ok, const std::filesystem::path& shown);
    void send(const std::string& device); // empty: by mail
    void hand(const std::string& device, const std::vector<std::filesystem::path>& files);
    [[nodiscard]] bool manyPictures() const;            // they go into a folder
    [[nodiscard]] const char* pictureExtension() const; // of the one that does not
    [[nodiscard]] bool nothingInside(); // says so when the pictures are asked for and there are none

    Host m_host;
    std::unique_ptr<preview::HelperClient> m_helper;
    std::uint64_t m_generation = 0; // of the helper
    std::optional<Info> m_info;     // known once the helper read the document
    bool m_failed = false;
    std::optional<std::uint64_t> m_made; // bytes of the copy with the choices shown
    bool m_making = false;
    bool m_again = false;
    bool m_writing = false;
    Timer m_rest;
    bool m_waiting = false; // for what stands in the popover, before it opens
    Timer m_hold;

    enum class Words : std::uint8_t { Yes, Some, None };
    Words m_words = Words::Yes; // of the pages to be saved
    Timer m_progress;
    bool m_noTables = false; // the last Excel file was not made, as there is nothing to put into it
    std::function<void()> m_stop; // while a Word or Excel file is made

    As m_as = As::Pdf;
    int m_sharp = 100; // past 95 the pictures stay as they are
    bool m_lock = false;
    std::string m_password;
    bool m_clean = false;
    bool m_all = true;
    bool m_photo = false; // JPEG
    bool m_inside = false; // the pictures in the document, not of its pages

    struct Inside {
      std::uint32_t page = 0;
      bool photo = false; // a JPEG; else a PNG
    };
    // Known once the helper looked: in the whole document, and on the page in view.
    std::array<std::optional<std::vector<Inside>>, 2> m_insides;
    bool m_lifting = false; // the files being written are of those

    std::array<Crop, 2> m_crops; // now and then, for the next time it is built
    float m_cropScale = 0.0F;
    std::array<bool, 2> m_shown{}; // the nodes below show one

    // Of the content that shows; null while it is closed.
    struct Tile {
      Box* back = nullptr;
      Button* button = nullptr;
      Label* name = nullptr;
    };
    float m_scale = 1.0F;
    CopySheet* m_sheet = nullptr;
    std::array<Tile, 4> m_tiles{}; // by As
    std::vector<Button*> m_ways;
    Button* m_save = nullptr;
    // Of its rows, which are those of this kind.
    As m_rowsAs = As::Pdf;
    Label* m_size = nullptr;
    Label* m_note = nullptr;
    Label* m_insideNote = nullptr;
    PictureNode* m_now = nullptr;
    PictureNode* m_then = nullptr;
    const Node* m_noteRow = nullptr;
    const Node* m_pictureRow = nullptr;
    const Node* m_line = nullptr;
    const Node* m_fieldRow = nullptr;
    const Node* m_hiddenRow = nullptr;
    const Node* m_sealedRow = nullptr;
    const Node* m_insideRow = nullptr;
    const Node* m_formatRow = nullptr;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace viewer
