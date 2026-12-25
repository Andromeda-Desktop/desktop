#pragma once

#include "app/command_table.h"
#include "app/prefs_inspector.h"
#include "files_settings.h"
#include "ui/files/file_browser.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

class AppWindow;
class Node;
class Renderer;
struct KeyboardEvent;

// Files Settings (Ctrl+,): a PrefsInspector whose preview is a small Files window in the settings being edited. Every
// control writes through the host's change(); the app calls refresh() when the settings changed.
class SettingsWindow {
public:
  struct Host {
    std::function<const FilesSettings&()> settings;
    std::function<void(const std::function<void(FilesSettings&)>&)> change; // the one writer
    std::function<const SettingsFileError*()> error; // null when the file is good
    std::function<FileBrowserViewState()> newView; // what a folder without a view of its own opens with
    std::function<void(const FileBrowserViewState&)> setNewView;
    std::function<bool(const std::string& command)> changeable; // the command has a row under Keyboard shortcuts
    CommandTable* commands = nullptr;
    std::filesystem::path file;                                                 // files.toml
    std::function<void()> openFile;                                             // files.toml in its default app
    std::function<void(std::function<void(std::filesystem::path)>)> pickFolder; // runs the callback only on a choice
  };

  SettingsWindow(AppWindow& window, Host host);
  SettingsWindow(const SettingsWindow&) = delete;
  SettingsWindow& operator=(const SettingsWindow&) = delete;

  // Rebuilds the preview and the column after the running callback returns.
  void refresh() { m_inspector.scheduleRefill(); }

private:
  using Row = PrefsInspector::Row;
  using Group = PrefsInspector::Group;
  static constexpr const char* kSidebarPane = "sidebar";
  static constexpr const char* kKeyboardPane = "keyboard";

  struct Idle {};
  struct Recording {
    std::string command;
  };
  struct Replacing {
    std::string command;
    KeyChord chord;
    std::string other; // the command that holds the chord
  };
  using Capture = std::variant<Idle, Recording, Replacing>;

  [[nodiscard]] std::vector<Group> groups();
  [[nodiscard]] Group sidebarGroup();
  [[nodiscard]] std::vector<Group> keyboardGroups();
  [[nodiscard]] Row link(const char* label, std::string detail, const char* pane, const char* keywords);
  [[nodiscard]] std::unique_ptr<Node> preview(Renderer& renderer, float scale, float width, float height) const;
  void setCapture(Capture next);
  bool captureKey(const KeyboardEvent& event);
  void change(const std::function<void(FilesSettings&)>& edit) { m_host.change(edit); }

  Host m_host;
  Capture m_capture;
  PrefsInspector m_inspector; // last: it reads the members above once the window builds its content
};
