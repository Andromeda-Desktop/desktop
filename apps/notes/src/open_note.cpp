#include "open_note.h"

#include "notes/links.h"
#include "notes/merge.h"
#include "notes/note.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace notes {

  using desk::notes::Failure;

  namespace {
    const std::string kNoText;
  }

  std::string noteId(std::string_view text) {
    return desk::notes::Note::parse(std::string(text)).field("id").value_or(std::string());
  }

  bool otherNote(std::string_view base, std::string_view text) {
    const std::string before = noteId(base);
    const std::string now = noteId(text);
    return !before.empty() && !now.empty() && before != now;
  }

  OpenNotes::OpenNotes(PageBody page, std::filesystem::path folder)
      : m_page(std::move(page)), m_folder(std::move(folder)) {}

  OpenNotes::Session* OpenNotes::find(SessionId id) {
    const auto at = m_sessions.find(id);
    return at != m_sessions.end() ? &at->second : nullptr;
  }

  const OpenNotes::Session* OpenNotes::shown(View view) const {
    const auto at = m_sessions.find(m_shown[static_cast<std::size_t>(view)]);
    return at != m_sessions.end() ? &at->second : nullptr;
  }

  std::optional<View> OpenNotes::viewOf(SessionId id) const {
    for (const View view : kViews) {
      if (id != 0 && m_shown[static_cast<std::size_t>(view)] == id) {
        return view;
      }
    }
    return std::nullopt;
  }

  void OpenNotes::unshow(SessionId id) {
    for (SessionId& shown : m_shown) {
      if (shown == id) {
        shown = 0;
      }
    }
  }

  SessionId OpenNotes::idOf(const std::filesystem::path& path) const {
    // The newest wins: an older one is only writing out its last text.
    for (auto at = m_sessions.rbegin(); at != m_sessions.rend(); ++at) {
      if (at->second.path == path) {
        return at->first;
      }
    }
    return 0;
  }

  bool OpenNotes::holds(const std::filesystem::path& path) const { return idOf(path) != 0; }

  const std::filesystem::path* OpenNotes::shownPath(View view) const {
    const Session* session = shown(view);
    return session != nullptr ? &session->path : nullptr;
  }

  const std::string& OpenNotes::shownBody(View view) const {
    const Session* session = shown(view);
    return session != nullptr ? session->body : kNoText;
  }

  bool OpenNotes::shownEditable(View view) const {
    const Session* session = shown(view);
    return session != nullptr && session->editable;
  }

  const std::string& OpenNotes::shownFront(View view) const {
    const Session* session = shown(view);
    return session != nullptr ? session->front : kNoText;
  }

  bool OpenNotes::shownGone(View view) const {
    const Session* session = shown(view);
    return session != nullptr && std::holds_alternative<Gone>(session->state);
  }

  bool OpenNotes::shownFresh(View view) const {
    const Session* session = shown(view);
    return session != nullptr && session->fresh;
  }

  bool OpenNotes::failing() const {
    return std::ranges::any_of(m_sessions, [](const auto& entry) { return entry.second.trouble == Trouble::NotSaved; });
  }

  std::optional<Failure> OpenNotes::stuck() const {
    if (m_closing) {
      for (const auto& [id, session] : m_sessions) {
        if (session.failures >= 2 && session.revision != session.written) {
          return session.why;
        }
      }
    }
    return std::nullopt;
  }

  std::vector<Unsaved> OpenNotes::unsaved() {
    sync();
    std::vector<Unsaved> texts;
    for (const auto& [id, session] : m_sessions) {
      if (session.revision != session.written) {
        texts.push_back({id, session.revision, session.path, session.front + session.body});
      }
    }
    return texts;
  }

  void OpenNotes::drop(SessionId id, std::uint64_t revision) {
    sync();
    const Session* session = find(id);
    if (session == nullptr || session->revision != revision) {
      return;
    }
    m_sessions.erase(id);
    unshow(id);
  }

  Trouble OpenNotes::trouble(View view) const {
    const Session* session = shown(view);
    return session != nullptr ? session->trouble : Trouble::None;
  }

  void OpenNotes::sync() {
    for (const View view : kViews) {
      if (Session* session = find(shownIn(view)); session != nullptr && session->editable) {
        session->body = m_page(view);
      }
    }
  }

  void OpenNotes::put(SessionId id, Session& session, const std::string& text, bool editable, Jobs& jobs) {
    const std::string_view body = desk::notes::splitSections(text).body;
    session.front = text.substr(0, text.size() - body.size());
    const bool changed = session.body != body;
    if (changed) {
      session.body = body;
    }
    const std::optional<View> view = viewOf(id);
    if (session.editable != editable) {
      session.editable = editable;
      if (view) {
        jobs.emplace_back(ReshowJob{*view});
      }
    } else if (changed && view) {
      jobs.emplace_back(AdoptJob{session.body, *view});
    }
  }

  void OpenNotes::rest(Session& session) {
    if (session.revision != session.written) {
      session.state = Dirty{};
    } else {
      session.state = Clean{};
    }
  }

  void OpenNotes::write(SessionId id, Session& session, Jobs& jobs) {
    std::string next = session.front + session.body;
    jobs.emplace_back(SaveJob{id, session.path, session.base, next});
    session.wait = Wait::None;
    session.state = Writing{std::move(next), session.revision, false};
  }

  void OpenNotes::reread(SessionId id, Session& session, Jobs& jobs) {
    jobs.emplace_back(ReadJob{id, session.path});
    session.stale = false;
    session.state = Merging{};
  }

  void OpenNotes::block(Session& session, Jobs& jobs) {
    if (session.after) {
      const Action action = std::holds_alternative<Delete>(*session.after) ? Action::Delete
          : std::holds_alternative<Restore>(*session.after)                  ? Action::Restore
                                                                             : Action::Move;
      jobs.emplace_back(BlockedJob{action});
      session.after.reset();
    }
  }

  void OpenNotes::fail(SessionId id, Session& session, Failure why, Jobs& jobs) {
    session.trouble = Trouble::NotSaved;
    ++session.failures;
    session.why = why;
    block(session, jobs);
    session.wait = Wait::Retry;
    jobs.emplace_back(TimerJob{id, session.retry});
    session.retry = std::min(session.retry * 2, kSlowestRetry);
    rest(session);
  }

  void OpenNotes::settle(SessionId id, Jobs& jobs) {
    Session* session = find(id);
    if (session == nullptr || std::holds_alternative<Writing>(session->state)
        || std::holds_alternative<Merging>(session->state) || std::holds_alternative<Moving>(session->state)) {
      return;
    }
    const bool left = !viewOf(id);
    if (std::holds_alternative<Dirty>(session->state)) {
      const bool urgent = left || m_closing || session->after.has_value();
      if (session->wait == Wait::None || (session->wait == Wait::Debounce && urgent)) {
        write(id, *session, jobs);
      }
      return;
    }
    const bool gone = std::holds_alternative<Gone>(session->state);
    if (gone) {
      session->after.reset();
    }
    if (!left && session->stale) {
      reread(id, *session, jobs);
      return;
    }
    if (session->after) {
      if (const Refile* refile = std::get_if<Refile>(&*session->after)) {
        jobs.emplace_back(MoveJob{id, session->path, refile->notebook});
      } else if (std::holds_alternative<Restore>(*session->after)) {
        jobs.emplace_back(RestoreJob{id, session->path});
      } else {
        jobs.emplace_back(RemoveJob{id, session->path});
      }
      session->after.reset();
      session->state = Moving{};
      return;
    }
    if ((left || m_closing) && session->renaming && !gone) {
      session->renaming = false;
      jobs.emplace_back(FollowJob{id, session->path});
      session->state = Moving{};
      return;
    }
    if ((left || m_closing) && session->fresh && !gone) {
      // A close waits for no dialog.
      if (session->held > 0 && !m_closing) {
        return;
      }
      jobs.emplace_back(DiscardJob{id, session->path, session->base});
      session->state = Moving{};
      return;
    }
    if (left) {
      m_sessions.erase(id);
    }
  }

  std::uint64_t OpenNotes::shownId(View view) const {
    const Session* session = shown(view);
    return session != nullptr ? session->page : 0;
  }

  SessionId OpenNotes::hold(View view) {
    Session* session = find(shownIn(view));
    if (session == nullptr) {
      return 0;
    }
    ++session->held;
    return shownIn(view);
  }

  Jobs OpenNotes::release(SessionId id) {
    Jobs jobs;
    sync();
    if (Session* session = find(id); session != nullptr && session->held > 0) {
      --session->held;
      settle(id, jobs);
    }
    return jobs;
  }

  void OpenNotes::relocate(const std::filesystem::path& from, const std::filesystem::path& to) {
    for (auto& [id, place] : m_places) {
      if (place.path == from) {
        place.path = to;
      }
    }
  }

  void OpenNotes::forget(const std::filesystem::path& path) {
    std::erase_if(m_places, [&](const auto& entry) { return entry.second.path == path; });
  }

  Jobs OpenNotes::change(std::uint64_t note, LateEdits edits) {
    Jobs jobs;
    sync();
    late(note, std::move(edits), jobs);
    return jobs;
  }

  void OpenNotes::late(std::uint64_t note, LateEdits edits, Jobs& jobs) {
    const auto at = m_places.find(note);
    if (at == m_places.end()) {
      return;
    }
    const Place place = at->second;
    const SessionId holder = idOf(place.path);
    Session* session = find(holder);
    if (session != nullptr && noteId(session->front) != place.noteId) {
      session = nullptr;
    }
    // A job sent now would name the folder the note is leaving.
    if ((session != nullptr && std::holds_alternative<Moving>(session->state))
        || std::ranges::any_of(m_loose, [&](const auto& moving) { return moving.second == place.path; })) {
      m_late.emplace_back(note, std::move(edits));
      return;
    }
    const bool writing = session != nullptr
        && (session->revision != session->written || std::holds_alternative<Writing>(session->state)
            || std::holds_alternative<Merging>(session->state));
    if (!writing) {
      if (session == nullptr || !std::holds_alternative<Gone>(session->state)) {
        jobs.emplace_back(EditJob{place.path, place.noteId, std::move(edits)});
      }
      return;
    }
    // Into the text held here: a write of the file alone would leave the two to be merged.
    if (!amend(holder, *session, edits, Wait::Debounce, jobs)) {
      jobs.emplace_back(DroppedJob{});
    }
  }

  bool OpenNotes::amend(SessionId id, Session& session, const LateEdits& edits, Wait wait, Jobs& jobs) {
    const auto changed =
        desk::notes::editText(session.front + session.body, edits(m_folder / session.path.parent_path()));
    if (!changed) {
      return false;
    }
    if (*changed == session.front + session.body) {
      return true;
    }
    ++session.revision;
    session.fresh = false;
    session.renaming = true;
    if (std::holds_alternative<Clean>(session.state)) {
      session.state = Dirty{};
    }
    if (session.wait != Wait::Retry) {
      session.wait = wait;
      if (wait == Wait::Debounce) {
        jobs.emplace_back(TimerJob{id, kSaveDelay});
      }
    }
    put(id, session, *changed, session.editable, jobs);
    settle(id, jobs);
    return true;
  }

  Jobs OpenNotes::edit(const std::filesystem::path& path, const std::string& of, LateEdits edits) {
    Jobs jobs;
    sync();
    const SessionId id = idOf(path);
    Session* session = find(id);
    if (session != nullptr && !of.empty() && noteId(session->front) != of) {
      session = nullptr;
    }
    if (session == nullptr) {
      jobs.emplace_back(EditJob{path, of, std::move(edits), true});
    } else if (!session->editable || std::holds_alternative<Gone>(session->state)
               || !amend(id, *session, edits, Wait::None, jobs)) {
      jobs.emplace_back(DroppedJob{true});
    }
    return jobs;
  }

  void OpenNotes::releaseLate(Jobs& jobs) {
    auto waiting = std::exchange(m_late, {});
    for (auto& [note, edits] : waiting) {
      late(note, std::move(edits), jobs);
    }
  }

  void OpenNotes::settleAll(Jobs& jobs) {
    std::vector<SessionId> ids;
    ids.reserve(m_sessions.size());
    for (const auto& [id, session] : m_sessions) {
      ids.push_back(id);
    }
    for (const SessionId id : ids) {
      settle(id, jobs);
    }
  }

  Jobs OpenNotes::show(const std::filesystem::path& path, std::string text, bool editable, bool made, View view) {
    Jobs jobs;
    sync();
    const SessionId previous = shownIn(view);
    // A note just made has a name of its own: one still held under it has lost its file.
    SessionId id = made ? 0 : idOf(path);
    if (id == 0) {
      id = m_next++;
      Session session;
      session.path = path;
      const std::string_view body = desk::notes::splitSections(text).body;
      session.front = text.substr(0, text.size() - body.size());
      session.body = body;
      session.editable = editable;
      session.fresh = made;
      session.base = std::move(text);
      // A note shown before keeps its name, so a late change finds it on the page again.
      const std::string front = noteId(session.base);
      const auto known = std::ranges::find_if(m_places, [&](const auto& entry) {
        return entry.second.path == path && entry.second.noteId == front;
      });
      session.page = known != m_places.end() ? known->first : m_nextPlace++;
      m_places[session.page] = {path, front};
      m_sessions.emplace(id, std::move(session));
    }
    shownIn(view) = id;
    m_closing = false;
    if (previous != 0 && previous != id && !viewOf(previous)) {
      if (Session* left = find(previous); left != nullptr && left->trouble == Trouble::SavedBeside) {
        left->trouble = Trouble::None;
      }
      settle(previous, jobs);
    }
    // The page has not taken the new text yet, so nothing below may read it.
    if (Session* session = find(id); session != nullptr && std::holds_alternative<Clean>(session->state)
        && session->stale) {
      reread(id, *session, jobs);
    }
    return jobs;
  }

  Jobs OpenNotes::hide(View view) {
    Jobs jobs;
    sync();
    const SessionId previous = std::exchange(shownIn(view), 0);
    settle(previous, jobs);
    return jobs;
  }

  Jobs OpenNotes::edited(View view) {
    Jobs jobs;
    Session* session = find(shownIn(view));
    if (session == nullptr || !session->editable) {
      return jobs;
    }
    // Typed in this page: its text is the note's, whatever another view still holds.
    session->body = m_page(view);
    ++session->revision;
    session->fresh = false;
    session->renaming = true;
    session->wait = Wait::Debounce;
    jobs.emplace_back(TimerJob{shownIn(view), kSaveDelay});
    if (std::holds_alternative<Clean>(session->state) || std::holds_alternative<Gone>(session->state)) {
      session->state = Dirty{};
    }
    return jobs;
  }

  Jobs OpenNotes::timer(SessionId id) {
    Jobs jobs;
    sync();
    Session* session = find(id);
    if (session == nullptr) {
      return jobs;
    }
    session->wait = Wait::None;
    settle(id, jobs);
    return jobs;
  }

  Jobs OpenNotes::flush() {
    Jobs jobs;
    sync();
    for (auto& [id, session] : m_sessions) {
      if (std::holds_alternative<Dirty>(session.state)) {
        write(id, session, jobs);
      }
    }
    return jobs;
  }

  Jobs OpenNotes::close() {
    m_closing = true;
    Jobs jobs = flush();
    settleAll(jobs);
    return jobs;
  }

  bool OpenNotes::idle() const {
    return m_late.empty() && std::ranges::all_of(m_sessions, [](const auto& entry) {
      const Session& session = entry.second;
      // A re-read still has the rename after the title, or the discard of an empty note, ahead of it.
      const bool ahead = (session.renaming || session.fresh) && std::holds_alternative<Merging>(session.state);
      return session.revision == session.written && !session.after && !ahead
          && !std::holds_alternative<Writing>(session.state) && !std::holds_alternative<Moving>(session.state);
    });
  }

  Jobs OpenNotes::changed(const std::filesystem::path& path) {
    Jobs jobs;
    sync();
    for (auto& [id, session] : m_sessions) {
      if (session.path != path) {
        continue;
      }
      if (std::holds_alternative<Writing>(session.state) || std::holds_alternative<Merging>(session.state)
          || std::holds_alternative<Moving>(session.state)) {
        session.stale = true;
      } else {
        reread(id, session, jobs);
      }
    }
    return jobs;
  }

  Jobs OpenNotes::renamed(const std::filesystem::path& from, const std::filesystem::path& to) {
    relocate(from, to);
    for (auto& [id, session] : m_sessions) {
      if (session.path == from) {
        session.path = to;
        session.fresh = false;
        if (Merging* merging = std::get_if<Merging>(&session.state)) {
          merging->moved = true;
        }
      }
    }
    return {};
  }

  Jobs OpenNotes::move(const std::filesystem::path& path, const std::string& notebook) {
    Jobs jobs;
    sync();
    const SessionId id = idOf(path);
    if (Session* session = find(id)) {
      if (session->failures > 0) {
        jobs.emplace_back(BlockedJob{Action::Move});
        return jobs;
      }
      session->after = Refile{notebook};
      settle(id, jobs);
    } else {
      jobs.emplace_back(MoveJob{loose(path), path, notebook});
    }
    return jobs;
  }

  SessionId OpenNotes::loose(const std::filesystem::path& path) {
    const SessionId id = m_next++;
    m_loose.emplace(id, path);
    return id;
  }

  Jobs OpenNotes::restore(const std::filesystem::path& path) {
    Jobs jobs;
    sync();
    const SessionId id = idOf(path);
    if (Session* session = find(id)) {
      if (session->failures > 0) {
        jobs.emplace_back(BlockedJob{Action::Restore});
        return jobs;
      }
      session->after = Restore{};
      settle(id, jobs);
    } else {
      jobs.emplace_back(RestoreJob{loose(path), path});
    }
    return jobs;
  }

  Jobs OpenNotes::remove(const std::filesystem::path& path) {
    Jobs jobs;
    sync();
    const SessionId id = idOf(path);
    if (Session* session = find(id)) {
      if (session->failures > 0) {
        jobs.emplace_back(BlockedJob{Action::Delete});
        return jobs;
      }
      session->after = Delete{};
      settle(id, jobs);
    } else {
      jobs.emplace_back(RemoveJob{loose(path), path});
    }
    return jobs;
  }

  Jobs OpenNotes::saved(SessionId id, std::expected<std::string, Failure> result) {
    Jobs jobs;
    sync();
    Session* session = find(id);
    if (session == nullptr) {
      return jobs;
    }
    Writing* writing = std::get_if<Writing>(&session->state);
    if (writing == nullptr) {
      return jobs;
    }
    const std::string sent = std::move(writing->sent);
    const std::uint64_t revision = writing->revision;
    const bool newer = session->revision != revision;
    if (result) {
      std::string mine = session->front + session->body;
      const std::string text = newer ? desk::notes::merge(sent, mine, *result) : *result;
      session->base = std::move(*result);
      session->written = text == session->base ? session->revision : revision;
      session->retry = kFirstRetry;
      session->failures = 0;
      if (session->trouble == Trouble::NotSaved) {
        session->trouble = Trouble::None;
      }
      put(id, *session, text, session->editable, jobs);
      rest(*session);
      settle(id, jobs);
      return jobs;
    }
    switch (result.error()) {
    case Failure::Refused:
    case Failure::Outside: {
      std::string text = session->front + session->body;
      jobs.emplace_back(BesideJob{id, session->path.parent_path().string(), text});
      session->state = Writing{std::move(text), session->revision, true};
      break;
    }
    case Failure::Missing:
      // Nothing to write and the file is gone.
      session->written = revision;
      rest(*session);
      if (!newer) {
        session->state = Gone{};
      }
      settle(id, jobs);
      break;
    case Failure::LineNotFound:
    case Failure::Busy:
    case Failure::Io:
      fail(id, *session, result.error(), jobs);
      break;
    }
    return jobs;
  }

  Jobs OpenNotes::created(SessionId id, std::expected<desk::notes::Document, Failure> result) {
    Jobs jobs;
    sync();
    Session* session = find(id);
    if (session == nullptr) {
      return jobs;
    }
    Writing* writing = std::get_if<Writing>(&session->state);
    if (writing == nullptr) {
      return jobs;
    }
    if (!result) {
      fail(id, *session, result.error(), jobs);
      return jobs;
    }
    const std::string sent = std::move(writing->sent);
    const std::uint64_t revision = writing->revision;
    const std::string mine = session->front + session->body;
    const std::string text =
        session->revision != revision ? desk::notes::merge(sent, mine, result->text) : result->text;
    session->path = result->path;
    m_places[session->page] = {result->path, noteId(result->text)};
    session->base = std::move(result->text);
    session->written = text == session->base ? session->revision : revision;
    session->retry = kFirstRetry;
    session->failures = 0;
    session->trouble = Trouble::SavedBeside;
    // A move or a delete was meant for the note that could not be written.
    block(*session, jobs);
    session->stale = false;
    put(id, *session, text, true, jobs);
    rest(*session);
    settle(id, jobs);
    return jobs;
  }

  Jobs OpenNotes::read(SessionId id, std::expected<std::string, Failure> result) {
    Jobs jobs;
    sync();
    Session* session = find(id);
    if (session == nullptr || !std::holds_alternative<Merging>(session->state)) {
      return jobs;
    }
    const bool moved = std::get<Merging>(session->state).moved;
    const bool unsaved = session->revision != session->written;
    rest(*session);
    if (moved) {
      reread(id, *session, jobs);
      return jobs;
    }
    if (result && otherNote(session->base, *result)) {
      result = std::unexpected(Failure::Missing);
    }
    if (!result) {
      if (result.error() == Failure::Missing && !unsaved) {
        session->state = Gone{};
        session->renaming = false;
      }
    } else if (*result != session->base) {
      session->fresh = false;
      if (!desk::notes::editable(*result)) {
        // A text that cannot be merged stays on disk; unsaved edits go beside it when their write is refused.
        if (!unsaved) {
          session->base = *result;
          put(id, *session, session->base, false, jobs);
        }
      } else {
        const std::string text =
            unsaved ? desk::notes::merge(session->base, session->front + session->body, *result) : *result;
        session->base = std::move(*result);
        if (text == session->base) {
          session->written = session->revision;
          session->state = Clean{};
        }
        // A deleted note stays read-only.
        const bool deleted = !session->path.empty() && *session->path.begin() == desk::notes::kDeletedFolder;
        put(id, *session, text, !deleted, jobs);
      }
    }
    settle(id, jobs);
    return jobs;
  }

  void OpenNotes::retarget(SessionId id, Session& session, const std::filesystem::path& from,
                           const std::filesystem::path& to, Jobs& jobs) {
    // A text the store cannot edit keeps its bytes there too.
    if (!desk::notes::editable(session.base)) {
      return;
    }
    session.base = desk::notes::rebaseTargets(session.base, from, to);
    const std::string mine = desk::notes::rebaseTargets(session.front + session.body, from, to);
    put(id, session, mine, session.editable, jobs);
  }

  Jobs OpenNotes::moved(SessionId id, std::expected<std::filesystem::path, Failure> result) {
    Jobs jobs;
    sync();
    if (const auto moving = m_loose.find(id); moving != m_loose.end()) {
      if (result) {
        relocate(moving->second, *result);
      }
      m_loose.erase(moving);
      releaseLate(jobs);
      return jobs;
    }
    Session* session = find(id);
    if (session == nullptr || !std::holds_alternative<Moving>(session->state)) {
      return jobs;
    }
    const std::filesystem::path from = session->path;
    if (result) {
      session->path = *result;
      relocate(from, *result);
    }
    rest(*session);
    const bool unsaved = session->revision != session->written;
    const bool crossed = result && from.parent_path() != result->parent_path();
    if (crossed) {
      retarget(id, *session, from.parent_path(), result->parent_path(), jobs);
    }
    if (!result && result.error() == Failure::Missing && !unsaved) {
      session->state = Gone{};
    }
    // The file differs from what was saved here: it is read again for the next write's base.
    if (crossed && (viewOf(id) || unsaved)) {
      reread(id, *session, jobs);
    } else {
      settle(id, jobs);
    }
    releaseLate(jobs);
    return jobs;
  }

  Jobs OpenNotes::discarded(SessionId id, std::expected<bool, Failure> result) {
    Jobs jobs;
    sync();
    Session* session = find(id);
    if (session == nullptr || !std::holds_alternative<Moving>(session->state)) {
      return jobs;
    }
    const bool gone = result ? *result : result.error() == Failure::Missing;
    const bool unsaved = session->revision != session->written;
    session->fresh = false;
    rest(*session);
    if (gone && !unsaved) {
      forget(session->path);
      m_sessions.erase(id);
      unshow(id);
      releaseLate(jobs);
      return jobs;
    }
    // Typed while it went away: the write brings it back.
    settle(id, jobs);
    releaseLate(jobs);
    return jobs;
  }

  Jobs OpenNotes::removed(SessionId id, std::expected<std::filesystem::path, Failure> result) {
    if (!result || m_loose.contains(id)) {
      return moved(id, std::move(result));
    }
    Jobs jobs;
    sync();
    Session* session = find(id);
    if (session == nullptr || !std::holds_alternative<Moving>(session->state)) {
      return jobs;
    }
    // Typed while the note went away: it is written into the deleted note.
    if (session->revision != session->written) {
      return moved(id, std::move(result));
    }
    relocate(session->path, *result);
    m_sessions.erase(id);
    unshow(id);
    releaseLate(jobs);
    return jobs;
  }

} // namespace notes
