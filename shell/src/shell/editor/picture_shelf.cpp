#include "shell/editor/picture_shelf.h"

#include "core/blocking_pool.h"
#include "core/files/wallpaper_library.h"
#include "i18n/i18n.h"
#include "lockscreen/lock_wallpaper.h"
#include "render/core/color.h"
#include "shell/path_browse.h"
#include "ui/dialogs/file_dialog.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <iterator>
#include <optional>
#include <string_view>
#include <utility>

namespace editor {
  namespace {

    // The filters after "All pictures".
    constexpr std::array kKinds{PictureKind::Photo, PictureKind::Live, PictureKind::Colour};

    PictureTile::Kind tileKind(PictureKind kind) {
      switch (kind) {
      case PictureKind::Live:
        return PictureTile::Kind::Live;
      case PictureKind::Colour:
        return PictureTile::Kind::Colour;
      case PictureKind::Photo:
        break;
      }
      return PictureTile::Kind::Picture;
    }

  } // namespace

  PictureShelf::PictureShelf(std::function<void()> changed, std::optional<Stills> stills)
      : m_changed(std::move(changed)), m_stills(std::move(stills)) {
    m_colours.fill(Color{1.0F, 1.0F, 1.0F, 1.0F});
  }

  PictureShelf::~PictureShelf() = default;

  void PictureShelf::load(std::string folder) {
    const std::filesystem::path place(folder);
    BlockingPool::instance().run<std::vector<PictureEntry>>(
        place, m_alive, [folder = std::move(folder), players = players()] { return pictureList(folder, players); },
        [this](std::vector<PictureEntry> list) {
          for (PictureEntry& entry : list) {
            if (const auto old = std::ranges::find(m_pictures, entry.value, &PictureEntry::value);
                old != m_pictures.end() && entry.image.empty()) {
              entry.image = old->image;
            }
          }
          m_pictures = std::move(list);
          m_loaded = true;
          findStills();
          m_changed();
        }
    );
  }

  void PictureShelf::setFilter(std::size_t filter) { m_filter = std::min(filter, kKinds.size()); }

  void PictureShelf::fill(PictureTools& tools, const std::string& picked) const {
    tools.filters = {
        i18n::tr("editor.pictures.all"), i18n::tr("editor.pictures.photos"), i18n::tr("editor.pictures.live"),
        i18n::tr("editor.pictures.colours")
    };
    tools.filter = static_cast<int>(m_filter);
    for (const PictureEntry& entry : m_pictures) {
      if (m_filter > 0 && entry.kind != kKinds[m_filter - 1]) {
        continue;
      }
      if (!picked.empty() && entry.value == picked) {
        tools.picked = static_cast<int>(tools.tiles.size());
      }
      tools.tiles.push_back({
          .kind = tileKind(entry.kind),
          .value = entry.value,
          .name = entry.name,
          .image = entry.image,
          .colour = entry.colour,
      });
    }
    if (tools.tiles.empty() && m_loaded) {
      tools.empty = i18n::tr("editor.pictures.none");
    }
  }

  std::string PictureShelf::stillOf(const std::string& file) const {
    const auto entry = std::ranges::find(m_pictures, file, &PictureEntry::value);
    return entry != m_pictures.end() ? entry->image : std::string{};
  }

  void PictureShelf::setStill(const std::string& file, const std::string& still) {
    if (const auto entry = std::ranges::find(m_pictures, file, &PictureEntry::value); entry != m_pictures.end()) {
      entry->image = still;
    }
  }

  // The stills of videos and shaders: those there are, then one made for each that has none.
  void PictureShelf::findStills() {
    std::vector<std::string> live;
    for (const PictureEntry& entry : m_pictures) {
      if (entry.kind == PictureKind::Live && entry.image.empty()) {
        live.push_back(entry.value);
      }
    }
    if (live.empty() || !m_stills) {
      return;
    }
    using Found = std::vector<std::pair<std::string, std::string>>;
    const std::vector<std::filesystem::path> files(live.begin(), live.end());
    BlockingPool::instance().run<Found>(
        files, m_alive,
        [live = std::move(live), find = m_stills->find] {
          Found found;
          for (const std::string& file : live) {
            found.emplace_back(file, find(file));
          }
          return found;
        },
        [this](const Found& found) {
          for (const auto& [file, still] : found) {
            setStill(file, still);
            if (!still.empty()) {
              continue;
            }
            m_stills->make(file, [this, alive = std::weak_ptr<char>(m_alive), file](const std::string& made) {
              if (!alive.expired()) {
                setStill(file, made);
                m_changed();
              }
            });
          }
          m_changed();
        }
    );
  }

  void PictureShelf::showColoursOf(const std::string& picture) {
    if (picture == m_coloursOf) {
      return;
    }
    m_coloursOf = picture;
    if (picture.starts_with("color:")) {
      Color colour;
      (void)tryParseHexColor(std::string_view(picture).substr(6), colour);
      const std::uint32_t packed = packRgba(colour);
      const std::array<std::uint8_t, 4> pixel{
          static_cast<std::uint8_t>(packed >> 24U), static_cast<std::uint8_t>(packed >> 16U),
          static_cast<std::uint8_t>(packed >> 8U), 255
      };
      m_colours = pictureColours(pixel);
      return;
    }
    BlockingPool::instance().run<PictureColours>(
        std::filesystem::path(picture), m_alive, [picture] { return pictureColoursOf(picture); },
        [this, picture](const PictureColours& colours) {
          if (picture == m_coloursOf) {
            m_colours = colours;
            m_changed();
          }
        }
    );
  }

  void PictureShelf::add(std::string folder, std::function<void(std::string)> added) {
    FileDialogOptions options;
    options.mode = FileDialogMode::Open;
    options.defaultViewMode = FileDialogViewMode::Grid;
    options.title = i18n::tr("lockscreen.editor.wallpaper-add-title");
    options.startDirectory = FileDialog::pictureStartDirectory();
    options.extensions = wallpaper_library::pictureExtensions();
    if (players()) {
      std::ranges::copy(lock_wallpaper::liveExtensions(), std::back_inserter(options.extensions));
    }
    (void)FileDialog::open(
        std::move(options),
        [this, alive = std::weak_ptr<char>(m_alive), folder = std::move(folder),
         added = std::move(added)](const std::optional<std::filesystem::path>& file) {
          if (alive.expired() || !file.has_value()) {
            return;
          }
          BlockingPool::instance().run<wallpaper_library::Added>(
              std::array{*file, std::filesystem::path(folder)}, m_alive,
              [file = *file, folder, players = players()] {
                return wallpaper_library::add({file}, folder, [players](const std::filesystem::path& path) {
                  return isPictureFile(path, players);
                });
              },
              [this, folder, added](const wallpaper_library::Added& result) {
                if (result.files.empty()) {
                  return;
                }
                m_filter = 0;
                added(result.files.front().string());
                load(folder);
              }
          );
        }
    );
  }

  void PictureShelf::chooseFolder(const std::string& now, std::function<void(std::filesystem::path)> chosen) {
    FileDialogOptions options;
    options.mode = FileDialogMode::SelectFolder;
    options.title = i18n::tr("lockscreen.editor.wallpaper-folder-title");
    applyPathDialogStartValue(options, now, PathBrowseKind::Folder);
    (void)FileDialog::open(
        std::move(options),
        [alive = std::weak_ptr<char>(m_alive),
         chosen = std::move(chosen)](const std::optional<std::filesystem::path>& folder) {
          if (!alive.expired() && folder.has_value()) {
            chosen(*folder);
          }
        }
    );
  }

} // namespace editor
