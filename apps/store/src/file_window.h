#pragma once

#include "app/desk_app.h"
#include "core/timer_manager.h"
#include "dbus/andromeda/store_service.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class AppWindow;
class FileOpsClient;
class Flex;
class Label;
class Node;
class ProgressBar;
class Renderer;
class SessionBus;

// The window for a downloaded AppImage, Debian package or Android app: what it is, whether the store has the same app, and
// the choice between the two. Nothing of the file runs before the person asks for it.
class FileWindow {
public:
  struct Actions {
    std::function<void()> yours; // shows the apps on this computer in the store
    // Starts an app by its desktop file, from this window; false when it did not start.
    std::function<bool(const std::string& launch, AppWindow& from)> launch;
    std::function<void(const char* page)> settings; // opens a page of Settings
  };

  // `opener`: the name of the app that asked for the file, or empty.
  FileWindow(DeskApp& app, std::string path, std::string opener, Actions actions);
  ~FileWindow();

  FileWindow(const FileWindow&) = delete;
  FileWindow& operator=(const FileWindow&) = delete;

  [[nodiscard]] const std::string& path() const noexcept { return m_path; }
  // Null until the file is known, which takes a moment, and again once it is closed.
  [[nodiscard]] AppWindow* window() const noexcept { return m_window; }
  void raise(const std::string& activationToken);
  // Looks at the file again, for a new try or because somebody opened it again; not while its install runs.
  void again();

private:
  enum class Step : std::uint8_t { Looking, Choice, Working, Done, Failed };
  // A fact about an install: a symbol, what it says, and whether it is a warning.
  struct Fact {
    std::string symbol;
    std::string text;
    bool warning = false;
  };

  void known(std::optional<StoreFile> file, const std::string& reason);
  void openWindow();
  void rebuild();
  void jobsMoved();
  [[nodiscard]] const StoreJob* job() const;
  void install();
  void installFromStore();
  void openOnce();
  void openApp();
  void trash();
  // `words`: the installer's own, or empty.
  void failed(const std::string& reason, const std::string& words = {});
  // Whether the install that waits or runs can still be taken back.
  [[nodiscard]] bool stoppable() const;

  [[nodiscard]] std::unique_ptr<Node> build(Renderer& renderer, float width, float height);
  [[nodiscard]] std::unique_ptr<Flex> header();
  [[nodiscard]] std::unique_ptr<Flex> choice();
  [[nodiscard]] std::unique_ptr<Flex> twoWays();
  [[nodiscard]] std::unique_ptr<Flex> oneWay();
  [[nodiscard]] std::unique_ptr<Flex> noWay(const std::string& why);
  [[nodiscard]] std::unique_ptr<Flex> stopped();
  [[nodiscard]] std::unique_ptr<Flex> said(const std::string& words) const;
  [[nodiscard]] std::unique_ptr<Flex> working();
  [[nodiscard]] std::unique_ptr<Flex> cancelButton();
  [[nodiscard]] std::unique_ptr<Flex> done();
  [[nodiscard]] std::unique_ptr<Flex> footer();
  void showProgress();
  [[nodiscard]] std::vector<Fact> storeFacts() const;
  [[nodiscard]] std::vector<Fact> fileFacts(bool brief) const;
  [[nodiscard]] std::unique_ptr<Flex> actions(std::vector<std::unique_ptr<Node>> buttons) const;
  struct Way {
    std::unique_ptr<Node> icon;
    std::string title;
    std::vector<Fact> facts;
    std::string button;
    bool suggested = false;
    std::function<void()> press;
  };
  // Both boxes have the same rows at the same heights, however long the words of either are.
  [[nodiscard]] std::unique_ptr<Flex> ways(Way first, Way second) const;
  [[nodiscard]] std::unique_ptr<Label> text(std::string value, float size, int lines = 1, bool quiet = false) const;
  [[nodiscard]] std::unique_ptr<Node> button(const std::string& name, bool primary, std::function<void()> press) const;
  [[nodiscard]] std::unique_ptr<Node> link(const std::string& name, std::function<void()> press, const char* key = nullptr) const;
  [[nodiscard]] bool isDeb() const noexcept { return m_file.kind == "deb"; }
  [[nodiscard]] bool isImage() const noexcept { return m_file.kind == "appimage"; }
  [[nodiscard]] bool isAndroid() const noexcept { return m_file.kind == "apk"; }
  [[nodiscard]] bool isApp() const noexcept { return isDeb() || isImage() || isAndroid(); }
  // An install that needs a second thought: it was changed on its way, or is not by who made the app here.
  [[nodiscard]] bool risky() const noexcept { return isAndroid() && !m_file.accept.empty(); }
  // The version as people say it. Android's makers write it for people already.
  [[nodiscard]] std::string shown(const std::string& version) const;
  [[nodiscard]] std::string fileName() const;

  DeskApp& m_app;
  DeskApp::Lease m_lease; // until the first window: without one the app would end
  std::string m_path;
  std::string m_opener;
  Actions m_actions;
  StoreBusService m_store;
  std::unique_ptr<FileOpsClient> m_files;
  AppWindow* m_window = nullptr;
  Renderer* m_renderer = nullptr;
  float m_scale = 1.0F;
  std::string m_token; // of the launch, for the first window

  Step m_step = Step::Looking;
  StoreFile m_file;
  bool m_whole = false; // lookInside answered
  bool m_unreadable = false;
  std::string m_reason;      // of Failed
  std::string m_said;        // of Failed, in the installer's words
  bool m_fromStore = false;  // the install that runs, or ran, is the store's
  std::uint32_t m_job = 0;   // 0 while the service has not named it
  std::uint32_t m_before = 0; // the newest job before the store's own was asked for
  std::string m_launch;      // the desktop file of what was installed
  std::string m_id;          // its id among the installed apps
  bool m_partsShown = false;
  bool m_stoppable = true;   // as the page shows it
  bool m_trashed = false;
  bool m_opening = false;    // once
  std::uint32_t m_height = 0; // of the window, in logical px
  Timer m_patience;
  ProgressBar* m_bar = nullptr;
  Label* m_what = nullptr;
  Label* m_howFar = nullptr;
};

// The name of the app that sent a message on the session bus, or empty: this app, a portal or a program without a
// launcher entry.
[[nodiscard]] std::string senderAppName(SessionBus& bus, const std::string& sender);
