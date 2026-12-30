#include "autosave.h"
#include "session.h"

#include <cstdio>
#include <cstdlib>
#include <string>

using namespace editor;

namespace {
  void check(bool ok, const std::string& what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what.c_str());
      std::exit(1);
    }
  }

  const char* name(Autosave state) {
    switch (state) {
      case Autosave::Idle: return "Idle";
      case Autosave::Armed: return "Armed";
      case Autosave::Writing: return "Writing";
      case Autosave::Conflict: return "Conflict";
      case Autosave::Failed: return "Failed";
    }
    return "?";
  }

  const char* name(AutosaveEvent event) {
    switch (event) {
      case AutosaveEvent::Edit: return "Edit";
      case AutosaveEvent::TimerFired: return "TimerFired";
      case AutosaveEvent::WriteStarted: return "WriteStarted";
      case AutosaveEvent::WriteDone: return "WriteDone";
      case AutosaveEvent::WriteFailed: return "WriteFailed";
      case AutosaveEvent::ExternalChange: return "ExternalChange";
      case AutosaveEvent::ConflictResolved: return "ConflictResolved";
      case AutosaveEvent::SettingOff: return "SettingOff";
      case AutosaveEvent::Close: return "Close";
    }
    return "?";
  }

  // I Idle, A Armed, W Writing, C Conflict, F Failed, - the event cannot happen. Per event: wanted, not wanted.
  // Event order: Edit, TimerFired, WriteStarted, WriteDone, WriteFailed, ExternalChange, ConflictResolved,
  // SettingOff, Close.
  constexpr const char* kExpected[5][9] = {
    /* Idle     */ {"AI", "--", "WW", "--", "--", "CC", "--", "II", "II"},
    /* Armed    */ {"AI", "WI", "WW", "--", "--", "CC", "--", "II", "II"},
    /* Writing  */ {"WW", "--", "--", "AI", "FF", "CC", "--", "WW", "II"},
    /* Conflict */ {"CC", "--", "CC", "--", "CC", "CC", "AI", "CC", "II"},
    /* Failed   */ {"AI", "--", "WW", "--", "--", "CC", "--", "II", "II"},
  };

  std::optional<Autosave> decode(char code) {
    switch (code) {
      case 'I': return Autosave::Idle;
      case 'A': return Autosave::Armed;
      case 'W': return Autosave::Writing;
      case 'C': return Autosave::Conflict;
      case 'F': return Autosave::Failed;
      default: return std::nullopt;
    }
  }

  std::string label(Autosave state, AutosaveEvent event, Eligibility eligible) {
    return std::string(name(state)) + " + " + name(event) + (eligible == Eligibility::Yes ? " (wanted)" : " (not wanted)");
  }

  void table() {
    for (auto state : kAutosaveStates) {
      for (auto event : kAutosaveEvents) {
        const auto* cell = kExpected[static_cast<int>(state)][static_cast<int>(event)];
        check(decode(cell[0]) == step(state, event, Eligibility::Yes), label(state, event, Eligibility::Yes));
        check(decode(cell[1]) == step(state, event, Eligibility::No), label(state, event, Eligibility::No));
      }
    }
  }

  void rules() {
    for (auto state : kAutosaveStates) {
      for (auto event : kAutosaveEvents) {
        for (auto eligible : {Eligibility::Yes, Eligibility::No}) {
          const auto next = step(state, event, eligible);
          const auto what = label(state, event, eligible);
          // Only a tab autosave wants is ever armed, and only an edit-like event or the end of a write arms it.
          if (next == Autosave::Armed) {
            check(eligible == Eligibility::Yes, "armed without being wanted: " + what);
            check(event == AutosaveEvent::Edit || event == AutosaveEvent::WriteDone ||
                      event == AutosaveEvent::ConflictResolved, "armed by an unrelated event: " + what);
          }
          // One write at a time: a write that is in flight is never started again, and the timer cannot start one.
          if (state == Autosave::Writing) {
            check(event != AutosaveEvent::WriteStarted || !next, "second write while writing: " + what);
            check(event != AutosaveEvent::TimerFired || !next, "timer fired while writing: " + what);
            check(!next || *next != Autosave::Writing || event == AutosaveEvent::Edit || event == AutosaveEvent::SettingOff,
                  "writing restarts itself: " + what);
          }
          // Only the timer starts an autosave write, and only from Armed.
          if (next == Autosave::Writing && event == AutosaveEvent::TimerFired)
            check(state == Autosave::Armed && eligible == Eligibility::Yes, "timer write from " + what);
          // A conflict is left only when the tab and its file agree again, or by closing.
          if (state == Autosave::Conflict && next && *next != Autosave::Conflict)
            check(event == AutosaveEvent::ConflictResolved || event == AutosaveEvent::Close, "left conflict: " + what);
          // Nothing turns the setting off into an armed or writing tab, and nothing leaves a closed tab live.
          if (event == AutosaveEvent::SettingOff && next) check(*next != Autosave::Armed, "armed by SettingOff");
          if (event == AutosaveEvent::Close) check(next == Autosave::Idle, "Close ends in Idle: " + what);
          // Failure comes only from a write that ended, a conflict only from a foreign change to the file.
          if (next == Autosave::Failed) check(state == Autosave::Writing, "failure without a write: " + what);
          if (next == Autosave::Conflict && state != Autosave::Conflict)
            check(event == AutosaveEvent::ExternalChange, "conflict without a foreign change: " + what);
        }
      }
    }
  }

  void exits() {
    for (auto state : kAutosaveStates) {
      bool exits = false;
      for (auto event : kAutosaveEvents)
        for (auto eligible : {Eligibility::Yes, Eligibility::No}) {
          const auto next = step(state, event, eligible);
          exits = exits || (next && *next != state);
        }
      check(exits, std::string("no exit from ") + name(state));
    }
    // The ordinary way out of each state without closing the tab.
    check(step(Autosave::Idle, AutosaveEvent::Edit, Eligibility::Yes) == Autosave::Armed, "Idle arms on an edit");
    check(step(Autosave::Armed, AutosaveEvent::TimerFired, Eligibility::Yes) == Autosave::Writing, "Armed writes");
    check(step(Autosave::Writing, AutosaveEvent::WriteDone, Eligibility::No) == Autosave::Idle, "Writing ends");
    check(step(Autosave::Writing, AutosaveEvent::WriteDone, Eligibility::Yes) == Autosave::Armed,
          "an edit made while writing arms again");
    check(step(Autosave::Conflict, AutosaveEvent::ConflictResolved, Eligibility::No) == Autosave::Idle, "Conflict resolves");
    check(step(Autosave::Failed, AutosaveEvent::Edit, Eligibility::Yes) == Autosave::Armed, "the next edit re-arms a failure");
  }
}

namespace {
  // A document says something only while the user has to know or do something: there is no saved message.
  void attention() {
    Page page;
    page.path = "/tmp/notes.txt";
    check(page.attention(true).empty(), "a saved file says nothing");
    page.modified = true;
    check(page.attention(true).empty(), "edits that autosave will write say nothing");
    check(!page.attention(false).empty(), "with autosave off, edits wait for the user");
    page.path.clear();
    check(!page.attention(true).empty(), "a draft without a file waits for the user");
    page.modified = false;
    check(page.attention(true).empty(), "an empty new draft says nothing");
    page.readOnly = true;
    check(!page.attention(true).empty(), "a read-only document says so");
    page.readOnly = false;
    page.path = "/tmp/notes.txt";
    page.conflictPath = "/tmp/notes.txt.disk";
    check(!page.attention(false).empty(), "a file changed on disk says so");
  }
} // namespace

int main() {
  table();
  rules();
  exits();
  attention();
}
