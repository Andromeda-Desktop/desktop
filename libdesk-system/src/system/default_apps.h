#pragma once

#include "protocols/async_file_writer.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The one owner of default-app associations (XDG MIME Applications spec): which app opens a type, the apps that can,
// and the user's pick, written to $XDG_CONFIG_HOME/mimeapps.list's [Default Applications]. Settings, the launcher,
// the desktop and Files all read and set defaults here.
namespace default_apps {

  enum class Category : std::uint8_t {
    WebBrowser,
    Mail,
    FileManager,
    Terminal,
    TextEditor,
    ImageViewer,
    VideoPlayer,
    MusicPlayer,
    PdfViewer,
  };

  struct CategorySpec {
    Category category;
    std::string_view mimeType;     // the [Default Applications] key this category is stored under
    std::string_view mainCategory; // Categories= fallback when no app declares this MimeType
    // The types a pick also takes when the app declares them; "image/*" covers a whole media type. A type named
    // exactly by another category stays with it (text/html is the browser's, not the editor's).
    std::string_view family;
  };

  [[nodiscard]] std::span<const CategorySpec> categories();

  [[nodiscard]] std::filesystem::path mimeAppsListPath();

  // Desktop file id ("org.mozilla.firefox.desktop") currently set for a category, empty when unset.
  [[nodiscard]] std::string currentDefault(const std::filesystem::path& path, Category category);
  // The default the desktop uses: the first entry over every mimeapps.list in XDG order (user, desktop-specific
  // such as /usr/share/applications/andromeda-mimeapps.list, system), as xdg-mime and GIO resolve it.
  [[nodiscard]] std::string effectiveDefault(Category category);
  // effectiveDefault() of every category, without empties or repeats.
  [[nodiscard]] std::vector<std::string> effectiveDefaults();
  // The types a pick of an app declaring `declaredMimeTypes` (MimeType=, semicolon-separated) sets: the category's
  // key first, then each declared type in its family.
  [[nodiscard]] std::vector<std::string> pickedTypes(Category category, std::string_view declaredMimeTypes);

  using SetDefaultDone = std::function<void(bool ok, const std::filesystem::path& failedPath)>;
  // The user's pick for pickedTypes(): written to ~/.config/mimeapps.list and to each ~/.config/<desktop>-mimeapps.list
  // that sets one of them, since those are read first; so the pick is what effectiveDefault() returns. `done` gets one
  // result for all files on the main loop, with the first failed path.
  void setUserDefault(Category category, const std::string& desktopId, SetDefaultDone done = {});

  // The kind a content type belongs to: the category whose family holds it (video/x-matroska → VideoPlayer), none
  // for a type of no kind (application/zip). Aliases and subclasses resolve through the shared MIME database.
  [[nodiscard]] std::optional<Category> kindOf(std::string_view contentType);
  // What "Always open with" changes for `contentType` and `desktopId`: with a kind, pickedTypes() of that kind for
  // the app plus `contentType` itself; else `contentType` alone. The clicked type always comes first.
  [[nodiscard]] std::vector<std::string> scopeTypes(std::string_view contentType, const std::string& desktopId);
  // Makes `desktopId` the default for scopeTypes(), written as setUserDefault() writes.
  void setDefaultFor(std::string_view contentType, const std::string& desktopId, SetDefaultDone done = {});

  struct Handler {
    std::string id;          // desktop id with ".desktop"
    std::string name;        // display name
    std::string genericName; // GenericName=, else Comment=, else empty
    bool isDefault = false;
  };
  // The apps that can open `contentType` and show in menus: the default first, then GIO's recommended and fallback
  // order, one per display name (Chrome ships two desktop files for one app).
  [[nodiscard]] std::vector<Handler> handlersFor(std::string_view contentType);
  // The app that opens `contentType` now (GIO's resolution, which Files' open path uses, with a pick just written
  // already in it), empty when none.
  [[nodiscard]] std::string defaultFor(std::string_view contentType);

  // The usual file extension of a MIME type, upper case without the dot ("MKV"): the first simple glob of the type's
  // own file in the shared MIME database, else its highest-weight one in globs2; empty when it has none. Read once
  // per type.
  [[nodiscard]] std::string extensionOf(std::string_view mimeType);

  // Sets each of mimeTypes to desktopId, rewriting every line of the type under an alias too. Preserves every other
  // line and section; inserts [Default Applications] if missing. False when mimeTypes is empty: nothing is written
  // and `done` is not called.
  [[nodiscard]] bool setDefault(
      const std::filesystem::path& path, std::span<const std::string> mimeTypes, const std::string& desktopId,
      andromeda::WriteDone done = {}
  );

} // namespace default_apps
