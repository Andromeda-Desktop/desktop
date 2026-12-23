#pragma once

#include "app/command_table.h"
#include "app/prefs_inspector.h"
#include "session.h"
#include "settings.h"
#include "ui/themes/theme_store.h"

#include <filesystem>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

class AppWindow;
class Flex;
class Node;
class RenderContext;
class Renderer;
struct KeyboardEvent;
namespace desk::text {
  class DocumentInput;
}

namespace editor {

  // The path with the home folder as "~".
  [[nodiscard]] std::string tildePath(const std::filesystem::path& path);
  // The chord's keys as shown ("Ctrl", ",").
  [[nodiscard]] std::vector<std::string> chordKeys(const KeyChord& chord);
  // The chord as keycaps, one per key ("Ctrl", ",").
  [[nodiscard]] std::unique_ptr<Flex> keycaps(const KeyChord& chord, float scale);

  // The Preferences window: a PrefsInspector whose preview is the active document in the settings being edited.
  // Every control writes through the host's change(); the editor tells the window when the settings changed.
  class PrefsWindow {
  public:
    struct Host {
      std::function<const EditorSettings&()> settings;
      std::function<void(const std::function<void(EditorSettings&)>&)> change; // the one writer
      std::function<const std::optional<SettingsError>&()> error;
      std::function<Session::Tab()> active; // the document the preview shows; null: an empty draft
      std::function<desk::themes::ThemeSpec()> scheme;
      std::function<RenderContext&()> context; // measures the preview's line numbers
      desk::themes::ThemeStore* themes = nullptr;
      CommandTable* commands = nullptr;
      std::filesystem::path file;                  // editor.toml
      std::function<void()> openThemes;            // the themes folder in the file manager
      std::function<void()> openFile;              // editor.toml as a document in the editor
    };
    PrefsWindow(AppWindow& window, Host host);
    PrefsWindow(const PrefsWindow&) = delete;
    PrefsWindow& operator=(const PrefsWindow&) = delete;

    // The settings, the scheme or the file's error changed: rebuild the preview and the column after the running
    // callback returns.
    void refresh() { m_inspector.scheduleRefill(); }
    // The active document was switched, edited or re-indented: a rebuild only when what the window says about it
    // changed; an edit alone reloads the preview's text.
    void documentChanged();

  private:
    using Row = PrefsInspector::Row;
    using Group = PrefsInspector::Group;
    static constexpr const char* kLanguagesPane = "languages";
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

    [[nodiscard]] std::vector<Group> groups() const;
    [[nodiscard]] std::vector<Group> languageGroups() const;
    [[nodiscard]] std::vector<Group> keyboardGroups() const;
    [[nodiscard]] std::vector<PrefsInspector::Notice> fileNotices() const;
    [[nodiscard]] std::unique_ptr<Node> preview(float scale, float width, float height) const;
    [[nodiscard]] std::unique_ptr<Node> schemeTiles(float scale, float width);
    void setCapture(Capture next);
    bool captureKey(const KeyboardEvent& event);
    void change(const std::function<void(EditorSettings&)>& edit) { m_host.change(edit); }

    AppWindow& m_window;
    Host m_host;
    Capture m_capture;
    std::vector<std::string> m_monoFonts;
    [[nodiscard]] std::string documentKey() const;
    desk::text::DocumentInput* m_previewInput = nullptr; // the newest preview's field; replaced on every refill
    std::string m_documentKey;
    std::uint64_t m_previewRevision = 0;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
    PrefsInspector m_inspector; // last: it reads the members above once the window builds its content
  };

} // namespace editor
