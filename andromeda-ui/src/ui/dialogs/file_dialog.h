#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

enum class FileDialogMode : std::uint8_t {
  Open,
  Save,
  SelectFolder,
};

enum class FileDialogViewMode : std::uint8_t {
  List,
  Grid,
};

struct FileDialogOptions {
  FileDialogMode mode = FileDialogMode::Open;
  FileDialogViewMode defaultViewMode = FileDialogViewMode::List;
  std::filesystem::path startDirectory;
  std::vector<std::string> extensions;
  std::string defaultFilename;
  std::string title;
  bool showHiddenFiles = false;
  // Save: the first extension is added to a name without it, and an existing file is taken only after "Replace".
  bool confirmReplace = false;
  // Open: a button with this label takes the selected folder, or the one shown. Empty: no such button.
  std::string chooseFolderLabel = {};

  FileDialogOptions& withHiddenFiles(bool show = true) {
    showHiddenFiles = show;
    return *this;
  }
};

class FileDialogPresenter {
public:
  virtual ~FileDialogPresenter() = default;

  [[nodiscard]] virtual bool openFileDialog() = 0;
  virtual void closeFileDialogWithoutResult() = 0;
};

class FileDialog {
public:
  using CompletionCallback = std::function<void(std::optional<std::filesystem::path>)>;

  static void setPresenter(FileDialogPresenter* presenter) noexcept;
  [[nodiscard]] static bool open(FileDialogOptions options, CompletionCallback callback);
  static void complete(std::optional<std::filesystem::path> result);
  // Ends the request now (a cancel or a new open no longer sees it) and returns the call that hands `result` to its
  // callback, for the popup to run once its fade is over.
  [[nodiscard]] static std::function<void()> settle(std::optional<std::filesystem::path> result);
  static void cancelIfPending();
  static void setLastBrowsedDirectory(std::filesystem::path directory) noexcept;
  // For a dialog that picks pictures: the last browsed folder, before the first one Pictures instead of home.
  [[nodiscard]] static std::filesystem::path pictureStartDirectory();

  [[nodiscard]] static const FileDialogOptions& currentOptions();
};
