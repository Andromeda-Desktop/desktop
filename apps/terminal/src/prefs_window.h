#pragma once

#include "settings_store.h"
#include "render/scene/input_area.h"
#include "ui/controls/scroll_view.h"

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
class Flex;
class Input;
class Node;
class Renderer;
struct KeyboardEvent;

namespace term {

  class SlideSlot;

  // The Preferences window: a live preview of the current settings fills the window; every setting sits in one
  // searchable column beside it, with the shortcut list as its one sub-page. Every control writes the preferences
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
    enum class Pane : std::uint8_t { Main, Keyboard };
    // How the column's new content replaces the old (rulebook P12 page slide, P13 content fade).
    enum class Transition : std::uint8_t { None, Fade, Forward, Back };
    struct Row {
      std::string label;
      std::string detail; // a second line under the label; empty for none
      std::function<std::unique_ptr<Node>(float scale, float width)> control; // width: the card's inner width
      bool wide = false; // the control fills the card; no label column
      std::function<void()> onClick; // the whole row is the hit area, one control row high
      enum class Tone : std::uint8_t { Plain, Warning, Danger };
      Tone detailTone = Tone::Plain; // Warning and Danger put an alert glyph before the detail
    };
    struct Group {
      Pane pane;
      std::string title; // empty: no heading
      std::vector<Row> rows;
      bool bare = false;        // the rows sit on the window, not in a card (tile grids)
      bool themeErrors = false; // the theme and import error cards follow this group
      std::string footer;       // a line under the card; empty for none
    };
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
    [[nodiscard]] std::unique_ptr<Node> buildColumn(float width, float height);
    [[nodiscard]] std::unique_ptr<Node> preview(Renderer& renderer, float scale, float width, float height) const;
    [[nodiscard]] std::unique_ptr<Node> themeTiles(float scale, float width);
    [[nodiscard]] std::unique_ptr<Node> materialTiles(float scale, float width);
    // The selected tile's swatch with the accent check badge at its bottom-right corner.
    [[nodiscard]] static std::unique_ptr<Node> checked(std::unique_ptr<Node> swatch, bool on, float scale);
    // A clickable choice tile: the swatch (tileW x tileH, ringed and checked when on) over its name.
    [[nodiscard]] static std::unique_ptr<Node> tile(std::unique_ptr<Flex> swatch, std::string_view name, bool on, float scale,
                                                    float tileW, float tileH, bool ownRing,
                                                    std::function<void(const InputArea::PointerData&)> pick);
    [[nodiscard]] std::unique_ptr<Flex> card(const Group& group, float scale, float width) const;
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
    void showPane(Pane pane);
    void setQuery(std::string query);
    void refill(Transition transition = Transition::None);

    AppWindow& m_window;
    SettingsStore& m_store;
    ThemeActions m_actions;
    struct ImportError {
      std::string folder;
      themes::ThemeError error;
    };
    std::optional<ImportError> m_importError; // the last import, when it failed
    Pane m_pane = Pane::Main;
    Capture m_capture;
    std::string m_query;
    Input* m_search = nullptr;
    ScrollViewState m_scroll;
    // refill() swaps the content of both slots; the search field above the column keeps its focus.
    SlideSlot* m_previewSlot = nullptr;
    SlideSlot* m_slot = nullptr;
    std::string m_previewTheme; // the theme the preview shows: a change crossfades the preview
    std::optional<std::pair<float, float>> m_ringAt; // the theme selection ring's last place in the tile grid
    float m_previewWidth = 0.0F;
    float m_previewHeight = 0.0F;
    float m_slotWidth = 0.0F;
    float m_slotHeight = 0.0F;
    std::vector<std::string> m_monoFonts; // families with fixed-width faces, sorted
    std::vector<std::string> m_shells;    // /etc/shells entries that exist
    Signal<>::ScopedConnection m_storeChanged;
    std::array<HookState, kHookAgents.size()> m_hooks{};
    ClaudeHook m_claude = ClaudeHook::Checking;
    HookEnv m_hookEnv;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace term
