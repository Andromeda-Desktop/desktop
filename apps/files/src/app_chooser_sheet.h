#pragma once

#include "app_chooser_portal.h"
#include "core/files/file_info.h"
#include "ui/app_icon.h"
#include "ui/controls/scroll_view.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class Input;
class Node;
class ThumbnailService;

// Open With (FILES-UI-SPEC §11, mockup files-open-with §B): the file and what opens it now, the apps that declare its
// type, every other app with search, and "Always use" with the scope it changes. Used by the AppChooser portal and by
// Files' own Open With. `answer` gets 0 + the desktop id (no ".desktop"), or 1 (cancelled).
class AppChooserSheet {
public:
  struct App {
    std::string id; // desktop id without ".desktop"
    std::string name;
    std::string genericName; // what the app is ("Media Player"), "" = none
    std::string icon;        // icon file path, "" = none found
  };

  // `focus` puts the keyboard focus on the search field (the window's input); unset leaves it to the caller.
  AppChooserSheet(AppChooserPortal::ChooseRequest request, std::function<void(std::uint32_t, const std::string&)> answer,
                  std::function<void()> rebuild, std::function<void(Input&)> focus = {});

  // The files being opened: the file card shows the first one's icon and name, or the item count and total size.
  void setFile(const std::vector<std::filesystem::path>& paths, ThumbnailService* thumbnails);
  void setAlwaysUse(bool on) { m_alwaysUse = on; }
  void updateChoices(const std::vector<std::string>& choices);
  // Keyboard and test actions (chooser.select / .accept / .cancel).
  void select(const std::string& id);
  void accept() { open(); }
  void cancel();
  [[nodiscard]] std::unique_ptr<Node> build(float scale);

  // The installed apps that show in menus, sorted by name.
  [[nodiscard]] static std::vector<App> allApps();

private:
  void open();
  void reloadHandlers();
  void moveSelection(int step);
  [[nodiscard]] std::string selectedName() const;

  AppChooserPortal::ChooseRequest m_request;
  std::function<void(std::uint32_t, const std::string&)> m_answer;
  std::function<void()> m_rebuild;
  std::function<void(Input&)> m_focus;
  ThumbnailService* m_thumbnails = nullptr;
  std::optional<FileInfo> m_file; // the first file, or a stand-in made from the request
  std::filesystem::path m_filePath;
  std::string m_fileName;
  std::string m_fileDetail; // "Matroska video · 1.9 GB"
  std::vector<App> m_handlers; // the apps for the type: the request's choices, else those that declare it
  std::vector<App> m_all;
  std::vector<std::string> m_order; // ids in the order the last build showed them, for Up and Down
  std::string m_default; // the type's current default app id
  std::string m_defaultName;
  std::string m_defaultIcon;
  std::string m_selected;
  std::string m_search;
  ScrollViewState m_handlersScroll;
  ScrollViewState m_othersScroll;
  bool m_alwaysUse = false;
  bool m_answered = false;
  bool m_revealSelected = false; // the next build scrolls the selected row into view (arrow keys)
  std::chrono::steady_clock::time_point m_lastClick;
  static constexpr std::chrono::milliseconds kDoubleClick{400};
  static constexpr std::size_t kAllAppsShown = 200; // rows built at most; search narrows the rest
};

// The Access portal dialog (FILES-UI-SPEC §11): icon, title, subtitle, body, choices, Deny / Grant.
class AccessSheet {
public:
  AccessSheet(AppChooserPortal::AccessRequest request,
              std::function<void(std::uint32_t, const std::vector<AppChooserPortal::AccessChoice>&)> answer);
  [[nodiscard]] std::unique_ptr<Node> build(float scale);
  void answer(bool grant); // access.grant / access.deny

private:
  AppChooserPortal::AccessRequest m_request;
  std::function<void(std::uint32_t, const std::vector<AppChooserPortal::AccessChoice>&)> m_answer;
  bool m_answered = false;
};
