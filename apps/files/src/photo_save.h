#pragma once

#include "photo_meta.h"
#include "photo_raw.h"
#include "ui/files/photo_edit.h"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Opens a photo to edit it, saves the edit and goes back to the original. Everything here blocks: call it off the UI
// thread.
//
// A saved edit takes the photo's place under the same name. Before the first one the untouched file goes, byte for
// byte, to ~/.local/share/andromeda/originals/<its SHA-256>.<ending>; nothing here ever deletes it. How the edit was
// made is written on the photo (extended attribute user.andromeda.edit), and a second time beside the original under
// the edited file's own checksum, for drives and tools that drop attributes. So the next edit starts from the original
// again, and going back works after the photo was renamed or moved.
namespace photo_save {

  enum class Problem : std::uint8_t {
    Unreadable, // no photo, or one that cannot be decoded
    Animated,
    Changed, // the file is not the one that was opened
    NoSpace,
    ReadOnly,
    Failed,
  };

  // The image libraries, so tests run without them.
  struct Codec {
    // The upright pixels of a file; `bytes` is its content.
    std::function<std::optional<photo_edit::Picture>(const std::filesystem::path& file, std::string_view bytes)> decode;
    std::function<std::string(const photo_edit::Picture& picture, photo_meta::Format format, bool lossless)> encode;
    // A JPEG to send, a little less exact; none: `encode` does it.
    std::function<std::string(const photo_edit::Picture& picture)> encodeSmall;
    // From the colours of `file`'s own profile; none: they stay.
    std::function<void(std::string_view file, photo_edit::Picture& picture)> toSrgb;
    // photo_raw::developed; none: raw photos keep the camera's own picture.
    std::function<std::optional<photo_raw::Photo>(std::string_view bytes, const photo_edit::Picture& camera)> develop;
  };

  enum class Place : std::uint8_t {
    Here,     // the edit takes the photo's place
    Beside,   // a new file in the same folder: the format cannot be written, or the user asked for a copy
    Pictures, // a new file in Pictures: the photo's folder takes no files
  };

  // How a photo was edited and what it was before.
  struct Kept {
    std::string original; // SHA-256 of the untouched file
    std::string base;     // of the file the recipe starts from: another one when some app changed the photo in between
    std::string extension;
    std::int64_t mtimeNs = 0; // of the untouched file
    photo_edit::Recipe recipe;
  };

  struct Opened {
    std::filesystem::path path;
    std::string check;     // what the file on disk is known by
    std::string bytes;     // the file the recipe starts from
    photo_edit::Picture photo; // its upright pixels
    photo_edit::Picture beyond; // photo_edit::Beyond of a raw photo; empty for any other
    float top = 1.0F;
    bool raw = false;        // never written to: its edit becomes a new photo
    bool developing = false; // `photo` is the camera's own picture; `developed` has the photo itself
    photo_edit::Recipe recipe; // the edit so far
    std::optional<Kept> kept;
    Place place = Place::Here;
    [[nodiscard]] photo_edit::Size size() const { return {.width = photo.width, .height = photo.height}; }
  };

  // How to take back one save or one way back to the original.
  struct Undo {
    std::string check;        // what the photo is known by since; another file is left alone
    std::optional<Kept> kept; // the edit it had, its turns included; none: it was untouched
    photo_meta::Turn turn;    // the untouched file's own orientation
    std::int64_t mtimeNs = 0;
  };

  struct Saved {
    std::filesystem::path path;
    Place place = Place::Here;
    bool original = false; // the untouched file is kept
    Undo undo;             // see takeBack
  };

  // By name alone, for the Edit button: a still picture that Photos can decode, a raw file too.
  [[nodiscard]] bool editable(const std::filesystem::path& file);

  [[nodiscard]] std::expected<Opened, Problem> open(const std::filesystem::path& file, const Codec& codec);
  // A raw photo opens on the camera's own picture, which is there at once. This takes seconds and gives the photo made from
  // the raw data in its place; none when that cannot be done.
  [[nodiscard]] std::optional<Opened> developed(const Opened& photo, const Codec& codec);
  // `copy`: a new file even where the edit could take the photo's place. `pictures`: where a copy goes when the photo's
  // folder takes no files.
  [[nodiscard]] std::expected<Saved, Problem> save(const Opened& photo, const photo_edit::Recipe& recipe, bool copy,
                                                   const std::filesystem::path& pictures, const Codec& codec);

  // Light, color and look of one photo on another one, which keeps its own crop, parts, marks and fillings. None: it has them
  // already.
  [[nodiscard]] std::expected<std::optional<Saved>, Problem> paste(const std::filesystem::path& file, const photo_edit::Grade& grade,
                                                                   const std::filesystem::path& pictures, const Codec& codec);
  // Takes back a save, one that made a new photo too: that one goes, unless it was changed since.
  [[nodiscard]] std::expected<void, Problem> takeBack(const Saved& saved, const Codec& codec);

  // Whether a photo carries an edit made here, told without reading it.
  [[nodiscard]] bool edited(const std::filesystem::path& file);
  // How a photo was edited; none when it was not edited here, or its untouched file is gone.
  [[nodiscard]] std::optional<Kept> keptOf(const std::filesystem::path& file);
  // Where the untouched file of an edited photo is kept.
  [[nodiscard]] std::optional<std::filesystem::path> originalOf(const std::filesystem::path& file);
  // Puts the untouched file back, with its own date. A photo that another app wrote over since its edit is kept beside
  // the untouched one first, so that this too can be taken back.
  [[nodiscard]] std::expected<Undo, Problem> backToOriginal(const std::filesystem::path& file);
  [[nodiscard]] std::expected<void, Problem> undo(const std::filesystem::path& file, const Undo& undo, const Codec& codec);

  [[nodiscard]] std::filesystem::path originalsFolder();

} // namespace photo_save
