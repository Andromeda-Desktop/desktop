#include "library.h"

#include "core/deferred_call.h"
#include "core/log.h"
#include "notes/folder.h"
#include "notes/links.h"
#include "open_note.h"
#include "protocols/async_file_writer.h"
#include "unsaved.h"
#include "util/string_utils.h"

#include <algorithm>
#include <system_error>
#include <utility>

namespace notes {

  using desk::notes::Document;
  using desk::notes::Failure;

  namespace {
    constexpr Logger kLog("notes");
  } // namespace

  bool noteGone(const std::filesystem::path& folder, const std::filesystem::path& note) {
    std::error_code error;
    return std::filesystem::symlink_status(folder / note, error).type() == std::filesystem::file_type::not_found;
  }

  std::expected<Document, Failure> saveNote(
      desk::notes::Store& store, const std::filesystem::path& note, std::string_view base, std::string_view next
  ) {
    if (const auto current = store.load(note); current && otherNote(base, current->text)) {
      return std::unexpected(Failure::Refused);
    }
    return store.save(note, base, next);
  }

  std::expected<void, Failure> editNote(
      desk::notes::Store& store, const std::filesystem::path& folder, const std::filesystem::path& note,
      std::string_view id, const LateEdits& edits
  ) {
    const auto current = store.load(note);
    if (!current) {
      return std::unexpected(current.error());
    }
    if (!id.empty() && noteId(current->text) != id) {
      return std::unexpected(Failure::Missing);
    }
    for (const desk::notes::LineEdit& one : edits(folder / note.parent_path())) {
      if (const auto done = store.edit(note, one); !done) {
        return std::unexpected(done.error());
      }
    }
    return {};
  }

  Library::Library(std::filesystem::path folder, std::filesystem::path cacheFile, std::filesystem::path unsaved,
                   Events events)
      : m_folder(std::move(folder)), m_unsaved(std::move(unsaved)), m_events(std::move(events)),
        m_index(m_folder, std::move(cacheFile)),
        m_store(m_folder, [this](const std::filesystem::path& note, std::string_view id) {
          return m_index.isCopy(note, id);
        }) {
    queue([this] {
      (void)m_index.load();
      publish();
      (void)m_store.recover();
      restoreUnsaved(m_unsaved, m_store);
      startScan();
    });
    watch({});
    m_worker = std::thread([this] { work(); });
  }

  Library::~Library() {
    cancelSearch();
    m_cancelScan.store(true);
    {
      const std::scoped_lock lock(m_mutex);
      m_stopping = true;
    }
    m_wake.notify_all();
    m_worker.join();
    if (m_scanner.joinable()) {
      m_scanner.join();
    }
    (void)m_index.save();
  }

  void Library::queue(Task task) {
    {
      const std::scoped_lock lock(m_mutex);
      m_tasks.push_back(std::move(task));
    }
    m_wake.notify_all();
  }

  void Library::post(Task reply) {
    bool first = false;
    {
      const std::scoped_lock lock(m_mutex);
      first = m_replies.empty();
      m_replies.push_back(std::move(reply));
    }
    if (first) {
      DeferredCall::callLaterIfAlive(m_alive, [this] { deliver(); });
    }
  }

  void Library::deliver() {
    std::deque<Task> replies;
    {
      const std::scoped_lock lock(m_mutex);
      replies.swap(m_replies);
    }
    for (Task& reply : replies) {
      reply();
    }
  }

  void Library::work() {
    std::unique_lock lock(m_mutex);
    for (;;) {
      m_wake.wait(lock, [this] { return !m_tasks.empty() || m_stopping; });
      if (m_tasks.empty()) {
        return;
      }
      Task task = std::move(m_tasks.front());
      m_tasks.pop_front();
      m_busy = true;
      lock.unlock();
      task();
      lock.lock();
      // One catalogue for a run of changes.
      if (m_tasks.empty() && m_catalogueDue) {
        lock.unlock();
        publish();
        lock.lock();
      }
      m_busy = false;
      if (m_tasks.empty()) {
        m_drained.notify_all();
      }
    }
  }

  void Library::finish() {
    {
      std::unique_lock lock(m_mutex);
      m_drained.wait(lock, [this] { return m_tasks.empty() && !m_busy; });
    }
    deliver();
  }

  void Library::startScan() {
    if (m_cancelScan.load()) {
      return;
    }
    if (m_scanner.joinable()) {
      m_scanner.join();
    }
    m_scanning.store(true);
    m_scanner = std::thread([this] { scan(); });
  }

  void Library::scan() {
    (void)m_index.refresh(m_cancelScan, [this](const std::vector<desk::notes::Row>&) { wantCatalogue(); });
    if (!m_cancelScan.load()) {
      (void)m_index.save();
    }
    queue([this] {
      m_scanning.store(false);
      m_catalogueDue = true;
      if (m_scanQueued.exchange(false)) {
        startScan();
      }
    });
  }

  void Library::wantCatalogue() {
    queue([this] { m_catalogueDue = true; });
  }

  void Library::publish() {
    m_catalogueDue = false;
    auto catalogue = std::make_shared<Catalogue>();
    std::error_code error;
    const std::filesystem::directory_iterator listing(m_folder, error);
    catalogue->readable = !error || error == std::errc::no_such_file_or_directory;
    catalogue->scanning = m_scanning.load();
    catalogue->rows = m_index.rows();
    catalogue->deleted = m_index.deleted();
    catalogue->folders = desk::notes::noteFolders(m_folder);
    for (const std::filesystem::path& relative : catalogue->folders) {
      if (!relative.empty() && relative.parent_path().empty() && !relative.string().starts_with('.')) {
        catalogue->notebooks.push_back(relative.string());
      }
    }
    std::ranges::sort(catalogue->notebooks, {}, [](const std::string& name) { return StringUtils::foldForSearch(name); });
    for (const desk::notes::KeyPoint& point : m_index.keyPoints()) {
      if (!point.done && point.when) {
        catalogue->due.push_back({point.path, point.when->date});
      }
    }
    post([this, catalogue = std::shared_ptr<const Catalogue>(std::move(catalogue))] {
      watch(catalogue->folders);
      m_events.catalogue(catalogue);
    });
  }

  void Library::reindex(const std::filesystem::path& note) {
    if (!note.empty() && m_index.update(note)) {
      m_catalogueDue = true;
    }
  }

  template <typename T> void Library::answer(Reply<T> reply, std::expected<T, Failure> result) {
    post([reply = std::move(reply), result = std::move(result)]() mutable { reply(std::move(result)); });
  }

  void Library::read(std::filesystem::path note, Reply<std::string> reply) {
    queue([this, note = std::move(note), reply = std::move(reply)] {
      auto document = m_store.load(note);
      reindex(note);
      answer<std::string>(reply, std::move(document).transform([](Document&& loaded) { return std::move(loaded.text); }));
    });
  }

  void Library::save(std::filesystem::path note, std::string base, std::string next, Reply<std::string> reply) {
    queue([this, note = std::move(note), base = std::move(base), next = std::move(next), reply = std::move(reply)] {
      auto document = saveNote(m_store, note, base, next);
      reindex(note);
      answer<std::string>(reply, std::move(document).transform([](Document&& saved) { return std::move(saved.text); }));
    });
  }

  void Library::create(std::string notebook, std::string text, Reply<Document> reply) {
    queue([this, notebook = std::move(notebook), text = std::move(text), reply = std::move(reply)] {
      auto document = m_store.create(notebook, text);
      if (document) {
        reindex(document->path);
      }
      answer<Document>(reply, std::move(document));
    });
  }

  void Library::followTitle(std::filesystem::path note, Reply<std::filesystem::path> reply) {
    queue([this, note = std::move(note), reply = std::move(reply)] {
      auto renamed = m_store.followTitle(note);
      // The new name first: an index without the old entry would take the note for a copy.
      reindex(renamed.value_or(std::filesystem::path()));
      reindex(note);
      answer<std::filesystem::path>(reply, std::move(renamed));
    });
  }

  void Library::move(std::filesystem::path note, std::string notebook, Reply<std::filesystem::path> reply) {
    queue([this, note = std::move(note), notebook = std::move(notebook), reply = std::move(reply)] {
      auto moved = m_store.move(note, notebook);
      reindex(moved.value_or(std::filesystem::path()));
      reindex(note);
      answer<std::filesystem::path>(reply, std::move(moved));
    });
  }

  void Library::remove(std::filesystem::path note, Reply<std::filesystem::path> reply) {
    queue([this, note = std::move(note), reply = std::move(reply)] {
      auto removed = m_store.remove(note);
      reindex(removed.value_or(std::filesystem::path()));
      reindex(note);
      answer<std::filesystem::path>(reply, std::move(removed));
    });
  }

  void Library::restore(std::filesystem::path note, Reply<std::filesystem::path> reply) {
    queue([this, note = std::move(note), reply = std::move(reply)] {
      auto restored = m_store.restore(note);
      reindex(restored.value_or(std::filesystem::path()));
      reindex(note);
      answer<std::filesystem::path>(reply, std::move(restored));
    });
  }

  void Library::deleteForever(std::filesystem::path note, Reply<void> reply) {
    queue([this, note = std::move(note), reply = std::move(reply)] {
      auto deleted = m_store.deleteForever(note);
      reindex(note);
      answer<void>(reply, std::move(deleted));
    });
  }

  void Library::edit(std::filesystem::path note, std::string id, LateEdits edits, Reply<void> reply) {
    queue([this, note = std::move(note), id = std::move(id), edits = std::move(edits), reply = std::move(reply)] {
      auto edited = editNote(m_store, m_folder, note, id, edits);
      reindex(note);
      answer<void>(reply, std::move(edited));
    });
  }

  void Library::attach(std::vector<desk::notes::Attachment> files, Reply<std::vector<std::filesystem::path>> reply) {
    queue([this, files = std::move(files), reply = std::move(reply)] {
      std::expected<std::vector<std::filesystem::path>, Failure> kept;
      for (const desk::notes::Attachment& file : files) {
        auto path = desk::notes::attach(m_folder, file);
        if (!path) {
          kept = std::unexpected(path.error());
          break;
        }
        kept->push_back(std::move(*path));
      }
      answer<std::vector<std::filesystem::path>>(reply, std::move(kept));
    });
  }

  void Library::createNotebook(std::string name, Reply<std::string> reply) {
    queue([this, name = std::move(name), reply = std::move(reply)] {
      const std::string folder = desk::notes::safeFileName(name);
      const auto opened = desk::notes::Folder::open(m_folder, folder, true);
      m_catalogueDue = true;
      std::expected<std::string, Failure> result = folder;
      if (!opened) {
        result = std::unexpected(opened.error());
      }
      answer<std::string>(reply, std::move(result));
    });
  }

  void Library::discardEmpty(std::filesystem::path note, std::string made, Reply<bool> reply) {
    queue([this, note = std::move(note), made = std::move(made), reply = std::move(reply)] {
      auto discarded = m_store.discardEmpty(note, made);
      reindex(note);
      answer<bool>(reply, std::move(discarded));
    });
  }

  void Library::writeCopy(std::filesystem::path file, std::filesystem::path from, std::string text, Reply<void> reply) {
    queue([this, file = std::move(file), from = std::move(from), text = std::move(text), reply = std::move(reply)] {
      std::expected<void, Failure> result;
      if (!andromeda::writeFileReplacing(file, desk::notes::rebaseTargets(text, m_folder / from, file.parent_path()))) {
        result = std::unexpected(Failure::Io);
      }
      answer<void>(reply, std::move(result));
    });
  }

  void Library::keep(std::filesystem::path note, std::string text) {
    queue([this, note = std::move(note), text = std::move(text)] {
      if (!keepUnsaved(m_unsaved, note, text)) {
        kLog.error("the unsaved text of {} is lost: it cannot be kept in {}", note.string(), m_unsaved.string());
      }
    });
  }

  void Library::search(std::string query, std::function<void(std::vector<desk::notes::Row>)> reply) {
    cancelSearch();
    m_search = std::make_shared<std::atomic<bool>>(false);
    queue([this, query = std::move(query), cancel = m_search, reply = std::move(reply)] {
      if (cancel->load()) {
        return;
      }
      if (auto rows = m_index.search(query, *cancel)) {
        post([cancel, reply, rows = std::move(*rows)]() mutable {
          if (!cancel->load()) {
            reply(std::move(rows));
          }
        });
      }
    });
  }

  void Library::cancelSearch() {
    if (m_search != nullptr) {
      m_search->store(true);
    }
  }

  void Library::touched(const std::filesystem::path& note) {
    queue([this, note] { reindex(note); });
    m_events.fileChanged(note);
  }

  void Library::reportRename(const std::filesystem::path& from, const std::filesystem::path& to) {
    queue([this, from, to] {
      // The new name first: an index without the old entry would take the note for a copy.
      reindex(to);
      reindex(from);
      const bool renamed = noteGone(m_folder, from);
      post([this, from, to, renamed] {
        if (renamed) {
          m_events.fileRenamed(from, to);
        }
        m_events.fileChanged(from);
        m_events.fileChanged(to);
      });
    });
  }

  void Library::watch(const std::vector<std::filesystem::path>& folders) {
    std::erase_if(m_watches, [&](const auto& watch) {
      if (watch.first.empty() || std::ranges::find(folders, watch.first) != folders.end()) {
        return false;
      }
      m_watcher.unwatch(watch.second);
      return true;
    });
    const auto add = [this](const std::filesystem::path& folder) {
      if (m_watches.contains(folder)) {
        return;
      }
      const auto id = m_watcher.watch(
          folder.empty() ? m_folder : m_folder / folder,
          [this, folder](DirectoryWatcher::Event event, const std::string& name, const std::string& newName) {
            onEvent(folder, event, name, newName);
          },
          folder.empty() ? DirectoryWatcher::Follow::Path : DirectoryWatcher::Follow::Inode
      );
      if (id >= 0) {
        m_watches.emplace(folder, id);
      }
    };
    add({});
    for (const std::filesystem::path& folder : folders) {
      add(folder);
    }
  }

  void Library::onEvent(const std::filesystem::path& folder, DirectoryWatcher::Event event, const std::string& name,
                        const std::string& newName) {
    using Event = DirectoryWatcher::Event;
    const auto rescan = [this] {
      queue([this] {
        m_catalogueDue = true;
        if (m_scanning.load()) {
          m_scanQueued.store(true);
        } else {
          startScan();
        }
      });
    };
    if (event == Event::Gone || event == Event::Overflow) {
      rescan();
      return;
    }
    if (event == Event::Changed) {
      return;
    }
    const bool renamedToNote = event == Event::Renamed && desk::notes::isNoteName(newName);
    if (desk::notes::isNoteName(name)) {
      if (renamedToNote) {
        reportRename(folder / name, folder / newName);
      } else {
        touched(folder / name);
      }
      return;
    }
    if (renamedToNote) {
      touched(folder / newName);
      return;
    }
    // A notebook came, went or was renamed.
    const bool top = folder.empty() || folder == desk::notes::kDeletedFolder;
    if (top && (!name.starts_with('.') || name == desk::notes::kDeletedFolder)) {
      rescan();
    }
  }

} // namespace notes
