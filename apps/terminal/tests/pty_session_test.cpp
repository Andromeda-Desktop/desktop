#include <format>
#include "holder_client.h"
#include "pty_session.h"
#include "window_workspaces.h"
#include "workspace_watcher.h"

#include <cstdlib>
#include <filesystem>
#include <signal.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <functional>
#include <random>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

using namespace term;

namespace {

int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

struct Waker {
  std::mutex m;
  std::condition_variable cv;
  bool woke = false;
  void wake() { std::lock_guard l(m); woke = true; cv.notify_all(); }
  // Waits for wakes until pred holds or 10 s pass.
  template <typename P> bool waitFor(PtySession& s, P pred) {
    auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    for (;;) {
      s.takeWake();
      if (pred()) return true;
      std::unique_lock l(m);
      if (!cv.wait_until(l, end, [&] { return woke; })) return pred();
      woke = false;
    }
  }
};

std::string screenText(PtySession& s) {
  return s.withTerminal([](GhosttyTerminal t) {
    GhosttyRenderState rs{};
    GhosttyRenderStateRowIterator it{};
    GhosttyRenderStateRowCells cells{};
    ghostty_render_state_new(nullptr, &rs);
    ghostty_render_state_update(rs, t);
    ghostty_render_state_row_iterator_new(nullptr, &it);
    ghostty_render_state_row_cells_new(nullptr, &cells);
    ghostty_render_state_get(rs, GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, &it);
    std::string out;
    while (ghostty_render_state_row_iterator_next(it)) {
      ghostty_render_state_row_get(it, GHOSTTY_RENDER_STATE_ROW_DATA_CELLS, &cells);
      while (ghostty_render_state_row_cells_next(cells)) {
        std::uint8_t b[16];
        GhosttyBuffer buf{b, sizeof b, 0};
        ghostty_render_state_row_cells_get(cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_UTF8, &buf);
        out.append(buf.len ? std::string(reinterpret_cast<char*>(b), buf.len) : " ");
      }
      out += '\n';
    }
    ghostty_render_state_row_cells_free(cells);
    ghostty_render_state_row_iterator_free(it);
    ghostty_render_state_free(rs);
    return out;
  });
}

void transitionsKeepInvariants() {
  std::mt19937 rng(7);
  for (int run = 0; run < 2000; ++run) {
    SessionState s = SessionState::Idle;
    bool spawned = false;
    for (int i = 0; i < 12; ++i) {
      auto e = static_cast<SessionEvent>(rng() % 2);
      auto next = transition(s, e);
      if (!next) continue;
      if (s == SessionState::Exited) CHECK(false);
      if (*next == SessionState::Exited) CHECK(spawned);
      if (e == SessionEvent::Spawned) { CHECK(!spawned); spawned = true; }
      s = *next;
    }
  }
}

void runsCommandAndReportsExit() {
  Waker w;
  PtySession s([&] { w.wake(); });
  CHECK(s.spawn({.argv = {"/bin/sh", "-c", "printf 'hello andromeda'; exit 3"}}));
  CHECK(w.waitFor(s, [&] { return s.state() == SessionState::Exited; }));
  CHECK(s.exitStatus() == 3);
  CHECK(screenText(s).find("hello andromeda") != std::string::npos);
}

void answersDeviceStatusReport() {
  // The program asks for the cursor position; the reply must come back through the PTY.
  Waker w;
  PtySession s([&] { w.wake(); });
  CHECK(s.spawn({.argv = {"/bin/bash", "-c",
                          "stty -echo; printf 'ab\\e[6n'; IFS= read -rsd R r; printf '|%s|' \"${r#*[}\"; exit 0"}}));
  CHECK(w.waitFor(s, [&] { return s.state() == SessionState::Exited; }));
  CHECK(screenText(s).find("|1;3|") != std::string::npos);
}

struct History {
  std::uint64_t pages = 0;
  std::uint64_t packed = 0;
  std::uint64_t bytes = 0;
};

History history(PtySession& s) {
  return s.withTerminal([](GhosttyTerminal t) {
    GhosttyTerminalMemoryUsage usage = GHOSTTY_INIT_SIZED(GhosttyTerminalMemoryUsage);
    ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_MEMORY_USAGE, &usage);
    return History{usage.primary_pages, usage.primary_compressed_pages, usage.primary_resident_bytes};
  });
}

std::string allText(PtySession& s) {
  return s.withTerminal([](GhosttyTerminal t) {
    GhosttyFormatter formatter = nullptr;
    std::uint8_t* text = nullptr;
    std::size_t length = 0;
    CHECK(ghostty_formatter_terminal_new(nullptr, &formatter, t) == GHOSTTY_SUCCESS);
    CHECK(ghostty_formatter_format_alloc(formatter, nullptr, &text, &length) == GHOSTTY_SUCCESS);
    std::string out(reinterpret_cast<const char*>(text), length);
    ghostty_free(nullptr, text, length);
    ghostty_formatter_free(formatter);
    return out;
  });
}

// Old rows take little memory while a session rests, whether its program still runs or has ended, and read the same.
void restingHistoryIsPacked() {
  const auto packs = [](PtySession& s) {
    for (int i = 0; i < 200; ++i) {
      // The page on screen and the one being written stay as they are.
      if (const History h = history(s); h.pages > 10 && h.packed + 2 >= h.pages) return true;
      ::usleep(50'000);
    }
    return false;
  };
  Waker w;
  PtySession s([&] { w.wake(); });
  CHECK(s.spawn({.argv = {"/bin/sh", "-c", "seq -f 'row %.0f of a build log' 12000; echo ready; read x; exit"}}));
  CHECK(w.waitFor(s, [&] { return screenText(s).find("ready") != std::string::npos; }));
  const std::string before = allText(s);
  const std::uint64_t unpacked = history(s).bytes;
  s.historyRead();
  CHECK(packs(s));
  CHECK(history(s).bytes * 5 < unpacked);
  CHECK(allText(s) == before);
  CHECK(history(s).packed == 0);
  s.write(std::array<std::uint8_t, 1>{'\n'});
  CHECK(w.waitFor(s, [&] { return s.state() == SessionState::Exited; }));
  CHECK(packs(s));
  CHECK(allText(s).starts_with(before));
  CHECK(history(s).packed == 0);
  s.historyRead();
  CHECK(packs(s));
}

void keyInputReachesProgram() {
  Waker w;
  PtySession s([&] { w.wake(); });
  CHECK(s.spawn({.argv = {"/bin/bash", "-c", "IFS= read -r line; printf 'got:%s' \"$line\"; exit 0"}}));
  std::string in = "typed\r";
  s.write({reinterpret_cast<const std::uint8_t*>(in.data()), in.size()});
  CHECK(w.waitFor(s, [&] { return s.state() == SessionState::Exited; }));
  CHECK(screenText(s).find("got:typed") != std::string::npos);
}

void abandonedRenderHoldWakesAnIdleSession() {
  Waker w;
  PtySession s([&] { w.wake(); });
  const std::string first = "\x1b[?2026hwaiting";
  CHECK(s.spawn({.argv = {"/bin/bash", "-c", R"(stty -echo
printf '\e[?2026hwaiting'
IFS= read -r line
printf '\e[?2026hgot:%s\e[?2026l' "$line"
IFS= read -r done
)"}}));
  const auto start = std::chrono::steady_clock::now();
  CHECK(w.waitFor(s, [&] { return s.bytesRead() >= first.size() && !s.renderHeld(); }));
  CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(3));
  CHECK(s.state() == SessionState::Running);
  CHECK(screenText(s).find("waiting") != std::string::npos);
  s.withTerminal([](GhosttyTerminal t) {
    GhosttyTerminalModeConfig mode{.mode = GHOSTTY_MODE_SYNCHRONIZED_OUTPUT, .value = true};
    CHECK(ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_MODE, &mode) == GHOSTTY_SUCCESS && !mode.value);
  });
  const std::string in = "typed\n";
  s.write({reinterpret_cast<const std::uint8_t*>(in.data()), in.size()});
  CHECK(w.waitFor(s, [&] { return !s.renderHeld() && screenText(s).find("got:typed") != std::string::npos; }));
}

std::string vtText(GhosttyTerminal t) {
  GhosttyFormatter f = nullptr;
  ghostty_formatter_terminal_new(nullptr, &f, t);
  GhosttyFormatterFormat emit = GHOSTTY_FORMATTER_FORMAT_VT;
  ghostty_formatter_set(f, GHOSTTY_FORMATTER_OPT_EMIT, &emit);
  std::uint8_t* p = nullptr;
  std::size_t n = 0;
  ghostty_formatter_format_alloc(f, nullptr, &p, &n);
  std::string out(reinterpret_cast<char*>(p), n);
  ghostty_free(nullptr, p, n);
  ghostty_formatter_free(f);
  return out;
}

GhosttyTerminalScreen activeScreen(GhosttyTerminal t) {
  GhosttyTerminalScreen screen{};
  ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &screen);
  return screen;
}

// A closed window detaches its held shells: they keep running, crash recovery does not list them, and an
// explicit attach takes them over with their input working.
void detachedSessionOutlivesItsWindow() {
  std::uint64_t id = 0;
  {
    Waker w;
    PtySession s([&] { w.wake(); });
    CHECK(s.spawn({.argv = {"/bin/cat"}}) && s.heldId().has_value());
    if (!s.heldId()) return;
    id = *s.heldId();
    s.detach();
  }
  const auto orphans = holder::listOrphans();
  CHECK(std::find(orphans.begin(), orphans.end(), id) == orphans.end());
  Waker w;
  PtySession s([&] { w.wake(); });
  CHECK(s.attach(id));
  s.write({reinterpret_cast<const std::uint8_t*>("alive\n"), 6});
  CHECK(w.waitFor(s, [&] { return screenText(s).find("alive") != std::string::npos; }));
}

// A terminal process runs `script` in a held session and dies once `ready` returns true; the session's id.
std::uint64_t sessionOfACrashedTerminal(const std::string& script, const std::function<bool(PtySession&, Waker&)>& ready) {
  int ids[2];
  CHECK(::pipe(ids) == 0);
  const pid_t crashing = ::fork();
  if (crashing == 0) {
    Waker w;
    auto* s = new PtySession([&] { w.wake(); });
    if (!s->spawn({.argv = {"/bin/bash", "-c", script}}) || !s->heldId()) _exit(2);
    if (!ready(*s, w)) _exit(3);
    const std::uint64_t id = *s->heldId();
    (void)::write(ids[1], &id, sizeof id);
    _exit(0);
  }
  ::close(ids[1]);
  std::uint64_t id = 0;
  CHECK(::read(ids[0], &id, sizeof id) == sizeof id);
  ::close(ids[0]);
  int status = 0;
  ::waitpid(crashing, &status, 0);
  CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
  return id;
}

// The holder sees the hang-up of the dead process asynchronously.
bool attachOrphan(PtySession& s, std::uint64_t id) {
  for (int i = 0; i < 500; ++i) {
    const auto orphans = holder::listOrphans();
    if (std::find(orphans.begin(), orphans.end(), id) != orphans.end() && s.attach(id)) return true;
    ::usleep(10'000);
  }
  return false;
}

// The terminal process dies while a full-screen program sits mid escape sequence on the alternate screen.
// A new process reattaches: its screen must equal a terminal that parsed the whole stream in one go, and the
// program must not get a second reply to a query it sent before the crash. `snapshotted`: the holder keeps a
// snapshot at the crash point (--snapshot-at 1), else the reattach replays all output.
void reattachRestoresScreenMidEscape(bool snapshotted) {
  const std::string before = "\033[6n\033[?1049h\033[2J\033[HTOP\r\n\033[3";
  const std::string after = "1mRED<x>";
  const std::string script = "stty -echo; printf '\\033[6n'; IFS= read -rsd R r; "
                             "printf '\\033[?1049h\\033[2J\\033[HTOP\\n\\033[3'; IFS= read -r x; "
                             "printf '1mRED<%q>' \"$x\"; exec cat";
  const std::uint64_t id = sessionOfACrashedTerminal(script, [&](PtySession& s, Waker& w) {
    return w.waitFor(s, [&] { return (snapshotted ? s.savedOffset() : s.bytesRead()) == before.size(); });
  });

  Waker w;
  PtySession s([&] { w.wake(); });
  CHECK(attachOrphan(s, id));
  if (!s.heldId()) return;
  // Type only after the replay: a reply the replay wrongly sends then lands in this line, where %q shows it.
  CHECK(w.waitFor(s, [&] { return s.bytesRead() == (snapshotted ? 0 : before.size()); }));
  s.write({reinterpret_cast<const std::uint8_t*>("x\n"), 2});
  CHECK(w.waitFor(s, [&] { return screenText(s).find("RED<") != std::string::npos; }));

  GhosttyTerminal reference = nullptr;
  ghostty_terminal_new(nullptr, &reference, 80, 24);
  const std::string all = before + after;
  ghostty_terminal_vt_write(reference, reinterpret_cast<const std::uint8_t*>(all.data()), all.size());
  s.withTerminal([&](GhosttyTerminal t) {
    CHECK(activeScreen(t) == GHOSTTY_TERMINAL_SCREEN_ALTERNATE);
    CHECK(vtText(t) == vtText(reference));
    return 0;
  });
  ghostty_terminal_free(reference);
}

// The program drew for a 120-column window. A replay at any other width wraps its lines over each other, also when the
// new window asks for its own size before the replay ends.
void reattachReplaysAtTheProgramsSize(bool snapshotted) {
  const std::string drawn = "\033[2J\033[1;1H" + std::string(100, 'a') + "\033[3;110Hend";
  const std::string script = "stty -echo; until [ \"$(stty size)\" = '30 120' ]; do sleep 0.02; done; printf %s '" + drawn
                           + "'; exec cat";
  const std::uint64_t id = sessionOfACrashedTerminal(script, [&](PtySession& s, Waker& w) {
    s.resize(120, 30, 8, 16);
    return w.waitFor(s, [&] {
      return screenText(s).find("end") != std::string::npos && (!snapshotted || s.savedOffset() == s.bytesRead());
    });
  });
  GhosttyTerminal reference = nullptr;
  ghostty_terminal_new(nullptr, &reference, 120, 30);
  ghostty_terminal_vt_write(reference, reinterpret_cast<const std::uint8_t*>(drawn.data()), drawn.size());
  ghostty_terminal_resize(reference, 100, 30, 8, 16);
  Waker w;
  PtySession s([&] { w.wake(); });
  CHECK(attachOrphan(s, id));
  s.resize(100, 30, 8, 16);
  CHECK(w.waitFor(s, [&] { return s.withTerminal([&](GhosttyTerminal t) { return vtText(t) == vtText(reference); }); }));
  ghostty_terminal_free(reference);
}

void programEffectsReachTheApp() {
  // Title, OSC 52 copy (clipboard and primary), OSC 9 and 777 notifications, and XTVERSION naming the app.
  Waker w;
  std::mutex m;
  std::vector<std::string> got;
  const auto log = [&](std::string line) {
    std::lock_guard lock(m);
    got.push_back(std::move(line));
  };
  PtySession s([&] { w.wake(); }, {}, {}, {},
               {.title = [&](std::string t) { log("title:" + t); },
                .clipboard = [&](std::string t, bool primary) { log((primary ? "primary:" : "clip:") + t); },
                .notify = [&](Notice n) { log("note:" + n.title + "/" + n.body); }});
  CHECK(s.spawn({.argv = {"/bin/bash", "-c", R"(stty -echo
printf '\e]2;my title\a\e]52;c;aGk=\a\e]52;p;eW8=\a\e]9;built\a\e]777;notify;Tests;all pass\a\e[>q'
IFS= read -rsd '\' r; printf '|%s|' "${r:4:18}"; exit 0)"}}));
  CHECK(w.waitFor(s, [&] { return s.state() == SessionState::Exited; }));
  CHECK(screenText(s).find("|Andromeda Terminal|") != std::string::npos);
  std::lock_guard lock(m);
  for (const char* want : {"title:my title", "clip:hi", "primary:yo", "note:/built", "note:Tests/all pass"}) {
    if (!std::ranges::contains(got, std::string(want))) {
      std::fprintf(stderr, "FAIL missing effect %s\n", want);
      CHECK(false);
    }
  }
}

void kittyNotificationsReachTheApp() {
  // OSC 99: title, buttons and a base64 body in chunks of one id with options, a close, and a query that gets a reply.
  Waker w;
  std::mutex m;
  std::vector<std::string> got;
  PtySession s([&] { w.wake(); }, {}, {}, {},
               {.notify =
                    [&](Notice n) {
                      std::string buttons;
                      for (const std::string& b : n.buttons) buttons += "[" + b + "]";
                      std::lock_guard lock(m);
                      got.push_back(std::format("{}:{}/{} u{} f{} r{} o{} {}", n.key, n.title, n.body, n.urgency, n.focus,
                                                n.report, static_cast<int>(n.when), buttons));
                    },
                .closeNotice =
                    [&](std::string key) {
                      std::lock_guard lock(m);
                      got.push_back("close:" + key);
                    }});
  CHECK(s.spawn({.argv = {"/bin/bash", "-c", R"(stty -echo
printf '\e]99;i=b1:d=0:u=2:a=report,-focus;Build\e\\'; printf '\e]99;i=b1:d=0:o=unfocused:p=buttons;Retry\xe2\x80\xa8Open\e\\'
printf '\e]99;i=b1:p=body:e=1;ZG9uZQ==\e\\'; printf '\e]99;i=b1:p=close;\e\\'; printf '\e]99;i=q:p=?;\e\\'
IFS= read -rsd '\' r; printf '|%s|' "${r:1:16}"; exit 0)"}}));
  CHECK(w.waitFor(s, [&] { return s.state() == SessionState::Exited; }));
  CHECK(screenText(s).find("|]99;i=q:p=?;a=fo|") != std::string::npos);
  std::lock_guard lock(m);
  CHECK((got == std::vector<std::string>{"b1:Build/done u2 ffalse rtrue o1 [Retry][Open]", "close:b1"}));
}

void shellBranchReachesThePrompt() {
  // OSC 1337 SetUserVar=git_branch after 133;A names the prompt's branch; a sequence split across writes still counts.
  Waker w;
  PtySession s([&] { w.wake(); });
  CHECK(s.spawn({.argv = {"/bin/bash", "-c", R"(printf '\e]133;A\a\e]1337;SetUser'; sleep 0.1; printf 'Var=git_branch=ZmVhdC/DqS14\a'
printf '\e]1337;SetUserVar=other=eA==\a'; exit 0)"}}));
  CHECK(w.waitFor(s, [&] { return s.state() == SessionState::Exited; }));
  const std::string branch = s.withCommands([](GhosttyTerminal, const CommandIndex& index) {
    return index.entries().empty() ? std::string("<none>") : index.entries().back().branch;
  });
  CHECK(branch == "feat/\xc3\xa9-x");
}

// The shell exits while a job it started in the background still holds the pty: the session reports the exit,
// and closing it hangs up the job.
void reportsShellExitWhileAJobHoldsThePty() {
  pid_t job = 0;
  {
    Waker w;
    PtySession s([&] { w.wake(); });
    CHECK(s.spawn({.argv = {"/bin/bash", "-c", "set -m; sleep 30 & printf 'job=%s.' $!; exit 4"}}));
    CHECK(w.waitFor(s, [&] { return s.state() == SessionState::Exited; }));
    CHECK(s.exitStatus() == 4);
    const std::string text = screenText(s);
    if (const auto at = text.find("job="); at != std::string::npos) job = std::atoi(text.c_str() + at + 4);
    CHECK(job > 0 && ::kill(job, 0) == 0);
  }
  bool gone = false;
  for (int i = 0; i < 500 && !(gone = ::kill(job, 0) != 0); ++i) ::usleep(10'000);
  CHECK(gone);
  if (!gone) ::kill(job, SIGKILL);
}

// A prompt that ends and prints nothing: the window leaves its secret mode while the script goes on in silence, and
// when the program dies at its prompt.
void secretEndsWithoutOutput() {
  for (const bool answered : {true, false}) {
    Waker w;
    std::atomic<int> secret{-1};
    PtySession s([&] { w.wake(); }, {}, {}, [&](bool on) { secret = on ? 1 : 0; w.wake(); });
    const char* script = answered ? "read -rsp 'Password: ' x; exec sleep 60"
                                  : "stty -echo; printf 'Password: '; sleep 0.3; kill -9 $$";
    CHECK(s.spawn({.argv = {"/bin/bash", "-c", script}}));
    CHECK(w.waitFor(s, [&] { return secret == 1; }));
    if (answered) {
      const std::string line = "pw\r";
      s.write({reinterpret_cast<const std::uint8_t*>(line.data()), line.size()});
      CHECK(w.waitFor(s, [&] { return secret == 0; }) && s.state() == SessionState::Running);
    } else {
      CHECK(w.waitFor(s, [&] { return s.state() == SessionState::Exited; }) && secret == 0);
    }
  }
}

// A program that let go of its tty and runs on keeps the session, and closing the tab does not wait for it.
void closesWhileTheProgramRunsWithoutItsTty() {
  Waker w;
  std::optional<PtySession> s;
  s.emplace([&] { w.wake(); });
  CHECK(s->spawn({.argv = {"/bin/bash", "-c", "printf gone; exec sleep 20 <&- >&- 2>&-"}}));
  CHECK(w.waitFor(*s, [&] { return screenText(*s).find("gone") != std::string::npos; }));
  ::usleep(300'000); // the sleep has the pty no more
  CHECK(s->state() == SessionState::Running);
  const auto closed = std::chrono::steady_clock::now();
  s.reset();
  CHECK(std::chrono::steady_clock::now() - closed < std::chrono::seconds(2));
}

void runSessionTests() {
  closesWhileTheProgramRunsWithoutItsTty();
  secretEndsWithoutOutput();
  reportsShellExitWhileAJobHoldsThePty();
  shellBranchReachesThePrompt();
  kittyNotificationsReachTheApp();
  runsCommandAndReportsExit();
  programEffectsReachTheApp();
  answersDeviceStatusReport();
  restingHistoryIsPacked();
  keyInputReachesProgram();
  abandonedRenderHoldWakesAnIdleSession();
}

// Another client's workspace edit reaches the watcher, and the watcher's own socket never blocks the caller.
// Viewer frames are written raw: the window client has no encoders for them.
std::vector<std::uint8_t> viewerFrame(std::uint8_t tag, std::uint64_t id, std::vector<std::uint16_t> size = {}) {
  std::vector<std::uint8_t> f{0, 0, 0, 0, tag};
  for (int i = 0; i < 8; ++i) f.push_back(static_cast<std::uint8_t>(id >> (8 * i)));
  for (const auto v : size) f.insert(f.end(), {static_cast<std::uint8_t>(v), static_cast<std::uint8_t>(v >> 8)});
  const auto len = static_cast<std::uint32_t>(f.size() - 4);
  for (int i = 0; i < 4; ++i) f[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(len >> (8 * i));
  return f;
}

// Phone layout: a viewer's size holds until the window acts. A key, a grid change or the viewer's ReleaseSize gives
// the pty the window's size again.
void windowActsTakeTheSizeBack() {
  Waker w;
  PtySession s([&] { w.wake(); });
  CHECK(s.spawn({.argv = {"sh", "-c", "stty -echo; while :; do stty size; sleep 0.05; done"}}));
  const auto id = s.heldId();
  CHECK(id.has_value());
  if (!id) return;
  s.resize(80, 24, 8, 16);
  // The newest size the program printed.
  const auto latest = [&] {
    const std::string t = screenText(s);
    std::string last;
    std::size_t from = 0;
    while (from <= t.size()) {
      const std::size_t to = std::min(t.find('\n', from), t.size());
      std::string l = t.substr(from, to - from);
      while (!l.empty() && l.back() == ' ') l.pop_back();
      if (!l.empty()) last = l;
      from = to + 1;
    }
    return last;
  };
  // The window's TakeSize goes out from the I/O thread; a phone take that reached ptyd first would lose to it.
  CHECK(w.waitFor(s, [&] { return latest() == "24 80"; }));
  const int viewer = holder::connectSocket();
  CHECK(viewer >= 0);
  std::vector<std::uint8_t> buf;
  int fd = -1;
  CHECK(holder::sendAll(viewer, holder::encodeHello()));
  CHECK(holder::receiveOne(viewer, buf, fd).has_value());
  const auto phone = [&] {
    CHECK(holder::sendAll(viewer, viewerFrame(26, *id, {40, 10, 0, 0})));
    CHECK(w.waitFor(s, [&] { return latest() == "10 40"; }));
    CHECK(w.waitFor(s, [&] { return s.viewerGrid() == PtySession::ViewerGrid{40, 10}; }));
  };
  const auto window = [&] { return w.waitFor(s, [&] { return !s.viewerGrid().has_value(); }); };
  // The holder handles one connection's messages in order: TakeSize lands after View.
  CHECK(holder::sendAll(viewer, viewerFrame(23, *id)));
  phone();
  const std::uint8_t key = 'x';
  s.write({&key, 1});
  CHECK(w.waitFor(s, [&] { return latest() == "24 80"; }));
  CHECK(window());
  phone();
  s.resize(100, 30, 8, 16);
  CHECK(w.waitFor(s, [&] { return latest() == "30 100"; }));
  phone();
  CHECK(holder::sendAll(viewer, viewerFrame(49, *id)));
  CHECK(w.waitFor(s, [&] { return latest() == "30 100"; }));
  CHECK(window());
  ::close(viewer);
}

void watcherFollowsWorkspaceTable() {
  int changes = 0;
  WorkspaceWatcher watcher({.changed = [&] { ++changes; }, .disconnected = {}, .reconnected = [](const auto&) {}});
  CHECK(watcher.connect());
  auto pumpOn = [](WorkspaceWatcher& w, auto pred) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!pred() && std::chrono::steady_clock::now() < end) {
      std::vector<pollfd> fds;
      const std::size_t start = w.addPollFds(fds);
      if (::poll(fds.data(), fds.size(), 100) > 0) w.dispatch(fds, start);
    }
    return pred();
  };
  auto pump = [&](auto pred) { return pumpOn(watcher, pred); };
  CHECK(pump([&] { return changes > 0; }));
  const int editor = holder::connectSocket();
  CHECK(editor >= 0);
  CHECK(holder::sendAll(editor, holder::encodePutWorkspace(1, 0, "web", "/srv/web", "globe")));
  CHECK(pump([&] {
    const auto& ws = watcher.workspaces().workspaces;
    return std::ranges::any_of(ws, [](const holder::WorkspaceInfo& w) { return w.name == "web" && w.root == "/srv/web"; });
  }));
  ::close(editor);

  // A folder name that is not UTF-8 (Latin-1 "é") keeps the connection: the holder answers the put.
  std::optional<std::uint64_t> latin;
  CHECK(watcher.put({.name = "caf\xE9", .root = "/srv/caf\xE9"}, [&](std::uint32_t, std::optional<std::uint64_t> id) { latin = id.value_or(0); }));
  CHECK(pump([&] { return latin.has_value(); }) && latin.value_or(0) != 0);

  std::optional<std::uint64_t> made;
  const auto req = watcher.put({.name = "api", .root = "/srv/api"}, [&](std::uint32_t, std::optional<std::uint64_t> id) { made = id.value_or(0); });
  CHECK(req.has_value() && pump([&] { return made.has_value(); }));
  Waker w;
  PtySession s([&] { w.wake(); });
  CHECK(s.spawn({.argv = {"/bin/sleep", "5"}}) && s.heldId().has_value() && made.has_value());
  if (!s.heldId() || !made) return;
  watcher.setSession(*s.heldId(), *made);
  CHECK(pump([&] {
    return std::ranges::any_of(watcher.workspaces().sessions, [&](const holder::SessionInfo& info) {
      return info.id == *s.heldId() && info.workspace == *made;
    });
  }));

  // A new connection closes the workspaces left with no shell ("web") and keeps those with one ("api").
  std::optional<std::set<std::uint64_t>> kept;
  WorkspaceWatcher second({.changed = [] {}, .disconnected = {}, .reconnected = [&](const auto& ids) { kept = ids; }});
  CHECK(second.connect());
  auto count = [&](const std::string& name) {
    return std::ranges::count(second.workspaces().workspaces, name, &holder::WorkspaceInfo::name);
  };
  CHECK(pumpOn(second, [&] { return count("web") == 0 && count("api") == 1; }));
  CHECK(kept == std::set{*made});

  // A put that opens the connection: its workspace has no shell yet and stays.
  std::optional<std::uint64_t> fresh;
  bool listed = false;
  WorkspaceWatcher third({.changed = [&] { listed = true; }, .disconnected = {}, .reconnected = [](const auto&) {}});
  CHECK(third.put({.name = "fresh", .root = "/srv"}, [&](std::uint32_t, std::optional<std::uint64_t> id) { fresh = id; }));
  CHECK(pumpOn(third, [&] { return fresh.has_value() && listed; }));
  CHECK(pump([&] { return std::ranges::contains(watcher.workspaces().workspaces, "fresh", &holder::WorkspaceInfo::name); }));
  std::optional<std::uint64_t> next; // its table comes after whatever `third` sent
  (void)third.put({.name = "next", .root = "/srv"}, [&](std::uint32_t, std::optional<std::uint64_t> id) { next = id; });
  CHECK(pumpOn(third, [&] {
    return next && std::ranges::contains(third.workspaces().workspaces, *next, &holder::WorkspaceInfo::id);
  }));
  CHECK(std::ranges::contains(third.workspaces().workspaces, "fresh", &holder::WorkspaceInfo::name));
}

} // namespace

// A window resize with no output after it reaches a viewer as SizeChanged: the window tells the holder.
void windowResizeReachesViewers() {
  Waker w;
  PtySession s([&] { w.wake(); });
  CHECK(s.spawn({.argv = {"sh", "-c", "exec cat"}}));
  const auto id = s.heldId();
  CHECK(id.has_value());
  if (!id) return;
  const int viewer = holder::connectSocket();
  CHECK(viewer >= 0);
  std::vector<std::uint8_t> buf;
  int fd = -1;
  CHECK(holder::sendAll(viewer, holder::encodeHello()));
  CHECK(holder::receiveOne(viewer, buf, fd).has_value());
  // Reads holder frames until `want` accepts one; false after 5 s.
  const auto readUntil = [&](auto want) {
    for (const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
         std::chrono::steady_clock::now() < until;) {
      if (buf.size() >= 5) {
        const std::size_t len = 4 + (buf[0] | buf[1] << 8 | buf[2] << 16 | static_cast<std::size_t>(buf[3]) << 24);
        if (buf.size() >= len) {
          const bool done = want(std::span<const std::uint8_t>(buf.data(), len));
          buf.erase(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(len));
          if (done) return true;
          continue;
        }
      }
      pollfd p{viewer, POLLIN, 0};
      if (::poll(&p, 1, 100) <= 0) continue;
      std::uint8_t chunk[4096];
      const ssize_t n = ::recv(viewer, chunk, sizeof chunk, 0);
      if (n <= 0) return false;
      buf.insert(buf.end(), chunk, chunk + n);
    }
    return false;
  };
  CHECK(holder::sendAll(viewer, viewerFrame(23, *id)));
  CHECK(readUntil([](std::span<const std::uint8_t> f) { return f[4] == 27; }));
  s.resize(100, 30, 8, 16);
  const bool seen = readUntil([](std::span<const std::uint8_t> f) {
    std::optional<holder::Message> msg;
    if (f[4] != 29 || holder::decode(f, msg) != f.size() || !msg) return false;
    const auto& c = std::get<holder::SizeChanged>(*msg);
    return c.size.cols == 100 && c.size.rows == 30 && c.owner == holder::SizeOwner::Window;
  });
  CHECK(seen);
  ::close(viewer);
}

pid_t startHolder(const char* ptyd, const std::string& sock, const char* snapshotAt) {
  const pid_t pid = ::fork();
  if (pid == 0) {
    ::execl(ptyd, ptyd, "--socket", sock.c_str(), "--snapshot-at", snapshotAt, nullptr);
    _exit(127);
  }
  for (int i = 0; i < 500 && !std::filesystem::exists(sock); ++i) ::usleep(10'000);
  CHECK(std::filesystem::exists(sock));
  return pid;
}

void stopHolder(pid_t pid) {
  ::kill(pid, SIGKILL);
  ::waitpid(pid, nullptr, 0);
}

// A window that outlives its holder closes without ending the shells a newer window has in the next one.
void windowOutlivesItsHolder(const char* ptyd, const std::string& sock) {
  pid_t holderPid = startHolder(ptyd, sock, "1000000");
  std::optional<WindowWorkspaces> windows;
  std::optional<WorkspaceWatcher> watcher;
  int disconnects = 0;
  watcher.emplace(WorkspaceWatcher::Port{
      .changed = [] {},
      .disconnected = [&] { ++disconnects; windows->disconnected(); },
      .reconnected = [&](const auto& ids) { windows->reconnected(ids); }});
  windows.emplace(WindowWorkspaces::Port{
      .put = [&](const std::string& name, const std::string& root) {
        return watcher->put({.name = name, .root = root}, [&](std::uint32_t req, std::optional<std::uint64_t> id) {
          if (id) windows->answered(req, *id);
          else windows->lost(req);
        });
      },
      .setSession = [&](std::uint64_t held, std::uint64_t id) { watcher->setSession(held, id); },
      .close = [&](std::uint64_t id) { watcher->close(id); }});
  const auto pump = [&](auto pred) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!pred() && std::chrono::steady_clock::now() < end) {
      std::vector<pollfd> fds;
      const std::size_t start = watcher->addPollFds(fds);
      if (::poll(fds.data(), fds.size(), 20) > 0) watcher->dispatch(fds, start);
    }
    return pred();
  };
  const int oldWindow = 0, newWindow = 0;
  Waker w;
  PtySession before([&] { w.wake(); });
  CHECK(watcher->connect() && before.spawn({.argv = {"/bin/sleep", "60"}}) && before.heldId().has_value());
  if (!before.heldId()) return;
  windows->opened(&oldWindow, std::nullopt);
  windows->sessionStarted(&oldWindow, *before.heldId(), "/srv");
  CHECK(pump([&] { return windows->workspaceOf(&oldWindow).has_value(); }));
  const auto id = windows->workspaceOf(&oldWindow);

  stopHolder(holderPid);
  std::filesystem::remove(sock);
  CHECK(pump([&] { return disconnects == 1; }));
  holderPid = startHolder(ptyd, sock, "1000000");
  PtySession after([&] { w.wake(); });
  CHECK(after.spawn({.argv = {"/bin/sleep", "60"}}) && after.heldId().has_value());
  if (!after.heldId()) return;
  windows->opened(&newWindow, std::nullopt);
  windows->sessionStarted(&newWindow, *after.heldId(), "/srv");
  CHECK(pump([&] { return windows->workspaceOf(&newWindow).has_value(); }));
  CHECK(windows->workspaceOf(&newWindow) == id); // the new holder counts from the start again
  CHECK(!windows->workspaceOf(&oldWindow));

  const auto listed = [&] {
    return std::ranges::any_of(watcher->workspaces().sessions, [&](const holder::SessionInfo& s) { return s.id == *after.heldId(); });
  };
  CHECK(pump(listed));
  windows->closed(&oldWindow);
  bool answered = false; // a later answer: the holder has read whatever the close sent
  (void)watcher->put({.name = "later", .root = "/srv"}, [&](std::uint32_t, std::optional<std::uint64_t>) { answered = true; });
  CHECK(pump([&] { return answered; }));
  ::usleep(200'000);
  CHECK(after.state() == SessionState::Running);
  watcher.reset();
  stopHolder(holderPid);
}

int main(int argc, char** argv) {
  transitionsKeepInvariants();
  ::setenv("ANDROMEDA_PTYD_SOCKET", "/nonexistent/ptyd.sock", 1);
  runSessionTests();

  if (argc == 2 && std::string_view(argv[1]) == "--local-only") return failures == 0 ? 0 : 1;
  if (argc < 2) {
    std::fprintf(stderr, "FAIL usage: pty_session_test <andromeda-ptyd>\n");
    return 1;
  }
  char dir[] = "/tmp/pty-session-test-XXXXXX";
  CHECK(::mkdtemp(dir) != nullptr);
  for (const bool snapshotted : {true, false}) {
    const std::string sock = std::string(dir) + (snapshotted ? "/snap.sock" : "/tail.sock");
    const pid_t holderPid = startHolder(argv[1], sock, snapshotted ? "1" : "1000000");
    ::setenv("ANDROMEDA_PTYD_SOCKET", sock.c_str(), 1);
    if (snapshotted) {
      runSessionTests();
      Waker w;
      PtySession s([&] { w.wake(); });
      CHECK(s.spawn({.argv = {"/bin/true"}}) && s.heldId().has_value());
      detachedSessionOutlivesItsWindow();
      windowActsTakeTheSizeBack();
      windowResizeReachesViewers();
      watcherFollowsWorkspaceTable();
    }
    reattachRestoresScreenMidEscape(snapshotted);
    reattachReplaysAtTheProgramsSize(snapshotted);
    ::kill(holderPid, SIGTERM);
    ::waitpid(holderPid, nullptr, 0);
  }
  const std::string restarted = std::string(dir) + "/restart.sock";
  ::setenv("ANDROMEDA_PTYD_SOCKET", restarted.c_str(), 1);
  windowOutlivesItsHolder(argv[1], restarted);
  std::filesystem::remove_all(dir);
  if (failures == 0) std::puts("pty_session: all passed");
  return failures == 0 ? 0 : 1;
}
