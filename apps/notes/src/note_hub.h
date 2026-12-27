#pragma once

#include "core/timer_manager.h"
#include "library.h"
#include "open_note.h"
#include "page.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

class AppWindow;
class Display;
class SessionBus;

namespace desk {
  class FileChooser;
}

namespace notes {

  // The one owner of the open notes' text: it shows them in the pages of its views, writes them, and keeps the last
  // window open until nothing is left to write.
  class NoteHub {
  public:
    class Host {
    public:
      [[nodiscard]] virtual Page& page() = 0;
      [[nodiscard]] virtual AppWindow& window() = 0;
      // A line for what was asked and failed.
      virtual void failed(const char* key) = 0;
      // A batch of jobs ran: what the view shows, its name and its trouble may have changed.
      virtual void settled() = 0;

    protected:
      ~Host() = default;
    };

    NoteHub(Library& library, Display& display, SessionBus* bus);
    ~NoteHub();
    NoteHub(const NoteHub&) = delete;
    NoteHub& operator=(const NoteHub&) = delete;

    void attach(View view, Host& host);
    // The view's window is gone: its note is left, and written if it has to be.
    void detach(View view);
    [[nodiscard]] bool attached(View view) const { return host(view) != nullptr; }

    [[nodiscard]] OpenNotes& notes() { return m_notes; }
    [[nodiscard]] Library& library() { return m_library; }
    [[nodiscard]] PageEvents events(View view);

    // Shows a note, just read or already held, in the view's page.
    void open(View view, const std::filesystem::path& note, std::string text, bool editable, bool made = false);
    void hide(View view);
    // A change asked of a note by its file, open or not.
    void edit(const std::filesystem::path& note, const std::string& noteId, std::vector<desk::notes::LineEdit> edits);
    void apply(Jobs jobs);

    // Holds the note the view shows until the last copy of the result is gone.
    [[nodiscard]] std::shared_ptr<void> holdShown(View view);

    // Whether the view's window may close now; else it writes, or asks, and closes the window itself.
    [[nodiscard]] bool mayClose(View view);
    // The user went on to something else: the close is given up.
    void stayOpen() { m_closing.reset(); }
    [[nodiscard]] bool closing(View view) const { return m_closing == view; }

    // For the end of the process: what is still in no file.
    [[nodiscard]] std::vector<Unsaved> saveAll();

  private:
    // What a view's page was last given.
    struct Seen {
      std::filesystem::path folder;
      std::uint64_t note = 0;
      std::size_t front = 0;
    };

    [[nodiscard]] Host* host(View view) const { return m_hosts[static_cast<std::size_t>(view)]; }
    // Null also for a window whose surface went with the compositor: its nodes went with it.
    [[nodiscard]] Host* drawn(View view) const;
    [[nodiscard]] Seen& seen(View view) { return m_seen[static_cast<std::size_t>(view)]; }
    // The view's page takes what the view shows now; `anew`: with a document of its own, another's note or not.
    void present(View view, bool anew = false);
    void share(View view, View with);
    void followFolders();
    void followRooms();
    void failed(const char* key);
    void settled();

    void openLink(View view, const std::string& uri);
    void pickPictures(View view, Files files);
    void keepFiles(View view, std::vector<desk::notes::Attachment> files, std::function<void(Copied)> done);

    // Shows or takes down the question a close asks while a note cannot be written.
    void askAboutUnsaved();
    void giveUpClose();
    void saveCopies();
    void copyNext(std::vector<Unsaved> texts);

    template <typename T> std::function<void(T)> guarded(std::function<void(T)> callback) {
      return [alive = std::weak_ptr<int>(m_alive), callback = std::move(callback)](T value) {
        if (!alive.expired()) {
          callback(std::move(value));
        }
      };
    }

    Library& m_library;
    Display& m_display;
    std::unique_ptr<desk::FileChooser> m_chooser;
    OpenNotes m_notes;
    Host* m_hosts[2] = {nullptr, nullptr};
    Seen m_seen[2];
    std::map<SessionId, Timer> m_timers;
    int m_copies = 0; // files on their way into a note
    std::shared_ptr<void> m_picked; // the hold of the dialog whose files are being taken
    std::optional<View> m_closing;  // the window waiting to close
    Host* m_asking = nullptr;       // the question about unsaved text is up in its window
    bool m_copying = false;         // the user is choosing where a copy goes
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };

} // namespace notes
