#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

// The Android apps that keep files (Nextcloud, Drive, Termux...): droiduin's service shows each as a folder in
// $XDG_RUNTIME_DIR/droiduin-documents. Naming them starts no app; opening a folder starts its own.
struct AndroidPlace {
  std::string name;
  std::string package;
  std::filesystem::path path;
  // How many accounts or drives it gave when it was last opened; 0: nobody is signed in. Unset: not opened yet, or it
  // did not answer.
  std::optional<int> roots;
  std::string icon; // a picture file; empty: none

  bool operator==(const AndroidPlace&) const = default;
  // The desktop entry that opens the app, without ".desktop".
  [[nodiscard]] std::string desktopId() const { return "droiduin-" + package; }
};

// The folder they are in; empty without a runtime directory.
[[nodiscard]] std::filesystem::path androidPlacesFolder();
// By name, without icons. Blocking: for a worker.
[[nodiscard]] std::vector<AndroidPlace> readAndroidPlaces(const std::filesystem::path& folder);
// The place `path` is in; nullptr for any other path.
[[nodiscard]] const AndroidPlace* androidPlaceOf(const std::vector<AndroidPlace>& places, const std::filesystem::path& path);
