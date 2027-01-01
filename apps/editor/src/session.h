#pragma once

#include "core/files/file_watcher.h"
#include "core/timer_manager.h"
#include "app/state_store.h"
#include "autosave.h"
#include "editorconfig.h"
#include "indentation.h"
#include "settings.h"
#include "storage.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string_view>

namespace editor {
  using Done=std::function<void(bool saved)>;

  struct Page {
    Path path, journal, conflictPath, requested;
    bool explicitlySaved=false, closePending=false, discarded=false, writing=false;
    Done settled;
    std::optional<Version> external;
    std::shared_ptr<desk::text::Document> comparison;
    Version original;
    Encoding encoding=Encoding::Utf8;
    std::shared_ptr<desk::text::Document> buffer = std::make_shared<desk::text::Document>();
    Selection view, other;
    std::optional<desk::text::Viewport> viewport, otherViewport;
    bool secondary=false;
    Selection& activeView() { return secondary && split ? other : view; }
    std::optional<desk::text::Viewport>& activeViewport() { return secondary && split ? otherViewport : viewport; }
    void rebasePeer();
    std::string ending = "LF", language = "Plain text", notice;
    std::uint64_t sequence = 0, persisted = 0;
    std::uintmax_t chunk = 0;
    bool modified = false, readOnly = false, bom = false, saving = false, failed = false;
    bool preview = false, split = false;
    std::optional<bool> proseFont; // a Markdown tab's own pick of the interface font; empty: the setting decides
    std::optional<IndentRule> indentPick, detected;
    EditorConfig editorconfig;
    ResolvedIndent indent;
    using Symbols=std::vector<std::pair<std::string,std::size_t>>;
    Symbols symbols;
    Timer outlineTimer;
    bool indexing=false;
    bool outlineLate=false; // the last outline ran out of time: showing the tab again retries it
    static constexpr std::uint64_t kNoOutline=UINT64_MAX; // a symbolVersion no revision has: outline it again
    std::uint64_t symbolVersion=0;
    struct Save { Path path; std::optional<Version> prior; bool overwrite=false; Done done; bool transform=true; };
    std::optional<Save> pending;
    Timer debounce;
    Autosave autosave=Autosave::Idle;
    Timer autosaveTimer; // runs only in Autosave::Armed
    unsigned prompts=0;  // save sheets and confirmations open for this tab
    Path followed;       // the path `watch` is on; empty: none
    FileWatcher::WatchId watch=-1;
    std::uint64_t looks=0; // at the file: only the last one's answer counts
    [[nodiscard]] Draft capture() const { return {path, original, view, buffer->text(), bom, ending, sequence, split, split && secondary, split ? other : Selection{},encoding}; }
    [[nodiscard]] std::string title() const;
    // Autosave waits for the user's choice after another program changed the file; a Conflict with autosave off is
    // kept for when it turns back on, but nothing is paused.
    [[nodiscard]] bool paused(bool autosaving) const { return autosaving && autosave==Autosave::Conflict; }
    // What the user has to know or do about this document; empty when nothing (no saved message).
    [[nodiscard]] std::string attention(bool autosaving) const;
  };

  // The banner of a tab whose file another program changed or deleted.
  [[nodiscard]] std::string conflictNotice(bool deleted);

  class WaitRequest {
  public:
    static std::optional<WaitRequest> parse(int argc, char* argv[]);
    [[nodiscard]] int status() const;

  private:
    friend class Session;
    struct Target { bool started=false, closed=false; std::optional<Version> saved; };
    std::map<Path,Target> m_targets;
    bool complete(const Path& path, const Page* page);
  };

  class Session : public std::enable_shared_from_this<Session> {
  public:
    using Tab = std::shared_ptr<Page>;
    // A document's outline for its language, on a worker; nullopt: out of time, keep the last one. Null: no outline.
    using Outliner=std::optional<Page::Symbols>(*)(std::string_view language,std::string_view text);
    // `files`: tabs follow their file on disk as it changes; it outlives the session. Null: only checkFiles() looks.
    Session(Path directory,StateStore& state,Outliner outliner=nullptr,FileWatcher* files=nullptr)
        : m_folder(std::move(directory)),m_store(state),m_outliner(outliner),m_files(files) {}
    ~Session();
    Session(const Session&)=delete;
    Session& operator=(const Session&)=delete;
    // Looks at every open file: for when events may be missing, as on a network drive.
    void checkFiles();
    void viewChanged();
    void setSettings(EditorSettings settings);
    [[nodiscard]] const EditorSettings& settings() const { return m_settings; }
    // The tab's language, or its indentation rule (nullopt drops the pick); both re-resolve the indentation.
    void setLanguage(const Tab& tab, std::string language);
    void pickIndent(const Tab& tab, std::optional<IndentRule> rule);
    void restore();
    void startWait(WaitRequest& wait);
    struct Project {
      Path root;
      std::vector<Path> files;
      bool pending=true, limited=false;
    };
    std::shared_ptr<Project> project;
    void chooseProject(Path root);
    void open(Path path, std::uintmax_t chunk = 0, Tab into = {}, std::optional<Path> projectRoot = {},
              std::optional<std::uintmax_t> byte = {});
    void gotoSymbol(const Tab& page,std::uint64_t revision,std::size_t offset);
    std::function<void()> outlineChanged;
    struct Match {
      Tab tab;
      Path path;
      Snapshot before;
      std::vector<Selection> hits;
      bool opened = false;
    };
    struct Review {
      std::string query, replacement;
      std::vector<Match> files;
      std::size_t skipped = 0, count = 0;
      bool folder = false, pending = true, overLimit = false;
    };
    void review(std::string query, std::string replacement, bool folder);
    bool applyReview();
    void selectMatch(std::size_t file, std::size_t hit);
    void compare(const Tab& tab);
    std::shared_ptr<Review> reviewPlan;
    void create();
    void focus(Tab tab);
    void edit(const Tab& tab);
    // `transform`: apply the save transforms first; autosave leaves them to the user's own save, so the line being
    // typed keeps its trailing space.
    void write(const Tab& tab, Path path, std::optional<Version> prior, bool overwrite = false, Done done = {},
               bool transform = true);
    // A path the user picked in the save sheet: its own file keeps the changed-on-disk check, unless that file was
    // deleted; any other path, or the deleted file, is created or replaced.
    void saveChosen(const Tab& tab, Path path, Done done = {});
    void close(const Tab& tab);
    // A save sheet or confirmation opens (true) or closes (false) for the tab; autosave waits while one is open.
    void prompting(const Tab& tab, bool open);
    void requestClose(const Tab& tab);
    bool requestExit();
    bool allowExit();
    enum class Answer { Save, Discard, Cancel };
    std::function<void(Tab, std::function<void(Answer)>)> confirm;
    std::function<void(Tab, Done)> chooseSave;
    std::function<void()> redraw, update, finish;
    // The tab now shows what another program wrote, at the places its views were.
    std::function<void(const Tab&)> reloaded;
    // A write to the focused tab found the file changed (nullopt: deleted); a background tab gets conflictNotice and
    // keeps its place until the user opens it.
    std::function<void(Tab, Path, std::optional<Version>)> conflict;
    std::string warning;
    [[nodiscard]] const std::vector<Tab>& tabs() const { return m_tabs; }
    [[nodiscard]] Tab active() const { return m_active; }
    // The last session's tabs or a file are still being read: no tab does not mean no document yet.
    [[nodiscard]] bool loading() const { return m_restoring || m_opening > 0; }

  private:
    void queueOutline(const Tab& page);
    // Watches the file of a tab that joined or whose path changed, and looks at it once.
    void follow(const Tab& tab);
    void unfollow(Page& page);
    // Reads what is on disk now: a tab without unsaved work shows it, one with work keeps its own and says so.
    void look(const Tab& tab);
    struct Seen;
    void take(const Tab& tab,Seen& seen);
    void reload(const Tab& tab,Seen& seen);
    void diverged(const Tab& tab,std::optional<Version> external);
    void agreed(const Tab& tab);
    void flush(const Tab& tab);
    void erase(const Tab& tab);
    void drain();
    void release();
    void ask(const Tab& tab, std::function<void()> next);
    void afterWrite(const Tab& tab, std::function<void()> then);
    void discard(const Tab& tab);
    void continueExit();
    bool contains(const Tab& tab) const;
    void saveView();
    void refreshIndent(Page& page) const;
    void mark(const Tab& tab);
    bool trimForSave(const Tab& tab);
    [[nodiscard]] Eligibility wantsAutosave(const Page& page) const;
    std::optional<Autosave> autosaveEvent(const Tab& tab, AutosaveEvent event);
    void autosaveFired(const Tab& tab);
    EditorSettings m_settings;
    Path m_folder;
    StateStore& m_store;
    Outliner m_outliner;
    FileWatcher* m_files;
    Timer m_viewTimer;
    bool m_restoring=false;
    std::size_t m_opening=0; // files being read
    WaitRequest* m_wait=nullptr;
    std::vector<Tab> m_tabs;
    Tab m_active;
    bool m_exit = false, m_released = false;
  };
}
