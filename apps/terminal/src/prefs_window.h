#pragma once

#include "app/prefs_inspector.h"
#include "settings_store.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

class AppWindow;
class Node;
class Renderer;
struct KeyboardEvent;

namespace term {

  // The Preferences window: a PrefsInspector with a live preview of the current settings; every setting sits in its
  // one searchable column, with the shortcut list as its one sub-page. Every control writes the preferences
  // file at once; the file's changes (also hand edits) rebuild the preview and the column.
  class PrefsWindow {
  public:
    // The Add theme tile's menu.
    struct ThemeActions {
      std::function<void()> createWithAgent; // a new window with an agent session that makes a theme with the user
      std::function<void()> openFolder;      // the themes folder in the file manager
      std::function<void()> importPackage;   // asks for a package folder, then calls importTheme with it
      std::function<void(const std::filesystem::path&)> openPath; // a file or folder in its default app
    };
    PrefsWindow(AppWindow& window, SettingsStore& store, ThemeActions actions);
    // Copies the package into the themes folder and uses it; a bad package shows an error card instead.
    void importTheme(const std::filesystem::path& folder);
    PrefsWindow(const PrefsWindow&) = delete;
    PrefsWindow& operator=(const PrefsWindow&) = delete;

  private:
    using Row = PrefsInspector::Row;
    using Group = PrefsInspector::Group;
    // The sub-page with the shortcut list.
    static constexpr const char* kKeyboardPane = "keyboard";
    // Agent chat: the hook in each agent's user config, as `andromeda-term-hook status` reports it.
    enum class Hook : std::uint8_t { Missing, Installed, Stale, Foreign };
    enum class HookChange : std::uint8_t { Install, Uninstall };
    struct HookChecking {};
    struct HookReady {
      Hook status;
      std::string path; // the config file the hook lives in
    };
    struct HookBusy {
      HookChange change;
    };
    struct HookFailed {
      HookChange change;
      HookReady now;
      std::string message;
    };
    struct HookUnknown {
      std::string message; // status itself failed
    };
    // Claude Code reads the system drop-in that the package installs.
    enum class ClaudeHook : std::uint8_t { Checking, On, Off };
    using HookState = std::variant<HookChecking, HookReady, HookBusy, HookFailed, HookUnknown>;
    static constexpr std::array<std::string_view, 3> kHookAgents{"codex", "agy", "opencode"};
    // HOME, CODEX_HOME and XDG_CONFIG_HOME as the user's login shell sets them; nullopt unsets one.
    using HookEnv = std::vector<std::pair<std::string, std::optional<std::string>>>;
    struct HookProbe {
      std::array<HookState, kHookAgents.size()> hooks;
      ClaudeHook claude;
      HookEnv env;
    };
    // Runs on the blocking pool: HookReady, or HookUnknown when status fails.
    [[nodiscard]] static HookState probeHook(std::string_view agent, const HookEnv& env);
    void probeHooks();
    void checkHook(std::size_t agent);
    void runHook(std::size_t agent, HookChange change);
    void setHook(std::size_t agent, HookState state);
    [[nodiscard]] Row hookRow(std::size_t agent, std::string label) const;

    [[nodiscard]] std::vector<Group> groups() const;
    // The error cards above the column (the settings file) and under the theme tiles (the import, the packages).
    [[nodiscard]] std::vector<PrefsInspector::Notice> fileNotices() const;
    [[nodiscard]] std::vector<PrefsInspector::Notice> themeNotices() const;
    [[nodiscard]] std::function<void()> opener(std::filesystem::path path) const;
    [[nodiscard]] std::unique_ptr<Node> preview(Renderer& renderer, float scale, float width, float height) const;
    [[nodiscard]] std::unique_ptr<Node> themeTiles(float scale, float width);
    [[nodiscard]] std::unique_ptr<Node> materialTiles(float scale, float width);
    // Shortcut capture on the Keyboard pane: Recording waits for a chord for the action; Replacing holds a chord
    // another action uses until the same chord comes again.
    struct Idle {};
    struct Recording {
      Action action;
    };
    struct Replacing {
      Action action;
      Chord chord;
      Action other;
    };
    using Capture = std::variant<Idle, Recording, Replacing>;
    void setCapture(Capture next);
    bool captureKey(const KeyboardEvent& event);
    void change(const std::function<void(Settings&)>& edit);

    AppWindow& m_window;
    SettingsStore& m_store;
    ThemeActions m_actions;
    struct ImportError {
      std::string folder;
      themes::ThemeError error;
    };
    std::optional<ImportError> m_importError; // the last import, when it failed
    Capture m_capture;
    std::vector<std::string> m_monoFonts; // families with fixed-width faces, sorted
    std::vector<std::string> m_shells;    // /etc/shells entries that exist
    Signal<>::ScopedConnection m_storeChanged;
    std::array<HookState, kHookAgents.size()> m_hooks{};
    ClaudeHook m_claude = ClaudeHook::Checking;
    HookEnv m_hookEnv;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
    PrefsInspector m_inspector; // last: it reads the members above once the window builds its content
  };

} // namespace term
