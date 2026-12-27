#include "skip_rules.h"

#include <array>
#include <algorithm>

namespace andromeda::index {

  bool skipFolderName(std::string_view name) {
    static constexpr std::array<std::string_view, 7> kNames{
        "node_modules", "__pycache__", "lost+found", "core-dumps", "CVS",
        "$RECYCLE.BIN", "System Volume Information", // on every drive Windows has used
    };
    return std::ranges::contains(kNames, name);
  }

  bool skipMarkerName(std::string_view name) {
    // Build output is found by what it holds, not by name: "build-tools" or a "target" folder can be documents.
    // CACHEDIR.TAG marks Cargo and Meson output and caches; build.ninja and CMakeCache.txt mark Ninja and CMake trees.
    // .knownPackages marks an Android SDK.
    static constexpr std::array<std::string_view, 8> kMarkers{
        ".knownPackages",
        ".hg", ".nomedia", ".andromedaignore", ".trackerignore", "CACHEDIR.TAG", "build.ninja", "CMakeCache.txt",
    };
    return std::ranges::contains(kMarkers, name);
  }

  bool programFile(std::string_view folded) {
    static constexpr std::array<std::string_view, 14> kNames{
        "package.json", "cargo.toml", "pyproject.toml", "cmakelists.txt", "meson.build", "makefile", "go.mod",
        "build.gradle", "pom.xml", "composer.json", "project.godot", "pyvenv.cfg", "androidmanifest.xml", "data.win",
    };
    // Libraries, the data packs of games, and the projects of sound, film and 3D programs.
    static constexpr std::array<std::string_view, 31> kExtensions{
        "dll", "so", "dylib", "asar", "pak", "pck", "vpk", "bsa", "ba2", "rpa", "uasset", "unity3d", "assets", "xcodeproj",
        "als", "flp", "rpp", "ardour", "mmpz", "aup", "aup3", "band", "ptx",
        "kdenlive", "prproj", "aep", "drp", "blend", "c4d", "uproject", "sln",
    };
    const std::size_t dot = folded.rfind('.');
    const bool versioned = !folded.empty() && folded.back() >= '0' && folded.back() <= '9'; // libm.so.6
    return std::ranges::contains(kNames, folded) || (versioned && folded.contains(".so."))
        || (dot != std::string_view::npos && dot != 0 && std::ranges::contains(kExtensions, folded.substr(dot + 1)));
  }

  bool programFolder(std::string_view folded) {
    static constexpr std::array<std::string_view, 8> kNames{
        "steamapps", "ringtones", "notifications", "alarms", "ui_sounds",
        "whatsapp voice notes", "whatsapp stickers", "whatsapp animated gifs",
    };
    return std::ranges::contains(kNames, folded);
  }

} // namespace andromeda::index
