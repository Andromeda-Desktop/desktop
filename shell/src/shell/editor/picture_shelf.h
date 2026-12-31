#pragma once

#include "shell/editor/editor_chrome.h"
#include "shell/editor/picture_colours.h"
#include "shell/editor/picture_list.h"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// The pictures of the editor's Pictures tab and the inks of the one that is shown, read off the main thread: the same
// for the lock screen and the desktop.
namespace editor {

  class PictureShelf {
  public:
    // Of videos and shaders, which only the lock screen plays.
    struct Stills {
      // The image there is of one; empty: none. Called on a worker thread.
      std::function<std::string(const std::string& file)> find;
      std::function<void(const std::string& file, std::function<void(std::string still)> made)> make;
    };

    // `changed`: there is more to show. With `stills` the shelf has videos and shaders too.
    explicit PictureShelf(std::function<void()> changed, std::optional<Stills> stills = std::nullopt);
    ~PictureShelf();
    PictureShelf(const PictureShelf&) = delete;
    PictureShelf& operator=(const PictureShelf&) = delete;

    // Reads the folder again; what is known of it stays until then.
    void load(std::string folder);
    void setFilter(std::size_t filter);
    [[nodiscard]] std::size_t filter() const noexcept { return m_filter; }
    // The filters and the pictures of the chosen one, after what `tools` has already. `picked`: a tile's value.
    void fill(PictureTools& tools, const std::string& picked) const;

    // The image that a listed video or shader shows; empty while it has none.
    [[nodiscard]] std::string stillOf(const std::string& file) const;

    // The inks come from this file or "color:#rrggbb".
    void showColoursOf(const std::string& picture);
    [[nodiscard]] const PictureColours& colours() const noexcept { return m_colours; }

    // Asks for a file, brings it into the folder and hands it over.
    void add(std::string folder, std::function<void(std::string)> added);
    // Asks for another folder.
    void chooseFolder(const std::string& now, std::function<void(std::filesystem::path)> chosen);

  private:
    void findStills();
    [[nodiscard]] bool players() const noexcept { return m_stills.has_value(); }
    void setStill(const std::string& file, const std::string& still);

    std::function<void()> m_changed;
    std::optional<Stills> m_stills;
    std::vector<PictureEntry> m_pictures;
    std::size_t m_filter = 0;
    bool m_loaded = false;
    PictureColours m_colours{};
    std::string m_coloursOf;
    std::shared_ptr<char> m_alive = std::make_shared<char>();
  };

} // namespace editor
