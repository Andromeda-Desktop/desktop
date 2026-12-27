#pragma once

#include "core/timer_manager.h"
#include "helper_client.h"
#include "office_places.h"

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
class Button;
class Label;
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
    void dropHelper();
    void forgetPassword(); // no longer than the copy needs it
    [[nodiscard]] float height() const;
    [[nodiscard]] std::unique_ptr<Node> build(float s);
    void rebuild(); // after the event that asked, at the size the content now has
    void remake();  // the copy follows the choices
    void sendMake(const std::string& password, std::function<void(std::optional<std::uint64_t> bytes)> done);
    void requestCrop(bool then);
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

    // Of the content that shows; null while it is closed.
    Label* m_size = nullptr;
    std::array<Crop, 2> m_crops; // now and then, for the next time it is built
    PictureNode* m_now = nullptr;
    PictureNode* m_then = nullptr;
    Button* m_save = nullptr;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace viewer
