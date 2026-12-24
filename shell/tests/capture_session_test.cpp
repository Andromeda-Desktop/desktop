// Model and table tests of the capture session core.
//
// Model: seeded random commands, replies (also late, repeated, unknown and unasked ones) and a small world that carries
// out the effects. Invariants after every step: at most one overlay, and only while selecting; at most one live still,
// held only by the session that needs it; no reply changes another session; a reply that nothing asked for changes
// nothing; after the world answers all requests, every session ended as delivered, cancelled or with one message.
#include "capture/capture_session.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <map>
#include <optional>
#include <print>
#include <random>
#include <set>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

using namespace capture_session;

namespace {

  template <class... F> struct Overload : F... {
    using F::operator()...;
  };

  int g_failures = 0;
  std::string g_where;

  void check(bool ok, const std::string& what) {
    if (!ok) {
      ++g_failures;
      if (g_failures <= 20) {
        std::println(stderr, "FAIL {}: {}", g_where, what);
      }
    }
  }

  const char* name(const Phase& phase) {
    return std::visit(
        Overload{
            [](const Idle&) { return "Idle"; },
            [](const Stilling&) { return "Stilling"; },
            [](const Selecting&) { return "Selecting"; },
            [](const Reading&) { return "Reading"; },
            [](const Delivering&) { return "Delivering"; },
            [](const Recording&) { return "Recording"; },
        },
        phase
    );
  }

  const char* name(const Event& event) {
    return std::visit(
        Overload{
            [](const Print&) { return "Print"; },
            [](const RecordStart&) { return "RecordStart"; },
            [](const RecordStop&) { return "RecordStop"; },
            [](const ScreenRemoved&) { return "ScreenRemoved"; },
            [](const ScreenLocked&) { return "ScreenLocked"; },
            [](const StillReady&) { return "StillReady"; },
            [](const StillFailed&) { return "StillFailed"; },
            [](const SelectionMade&) { return "SelectionMade"; },
            [](const Cancelled&) { return "Cancelled"; },
            [](const ReadBackDone&) { return "ReadBackDone"; },
            [](const ReadBackFailed&) { return "ReadBackFailed"; },
            [](const ClipboardOffered&) { return "ClipboardOffered"; },
            [](const ClipboardFailed&) { return "ClipboardFailed"; },
            [](const EncodeDone&) { return "EncodeDone"; },
            [](const EncodeFailed&) { return "EncodeFailed"; },
            [](const FileWritten&) { return "FileWritten"; },
            [](const FileFailed&) { return "FileFailed"; },
            [](const RecordFinished&) { return "RecordFinished"; },
            [](const RecordFailed&) { return "RecordFailed"; },
        },
        event
    );
  }

  const char* name(const Effect& effect) {
    return std::visit(
        Overload{
            [](const AskStill&) { return "AskStill"; },
            [](const ReleaseStill&) { return "ReleaseStill"; },
            [](const ShowOverlay&) { return "ShowOverlay"; },
            [](const CloseOverlay&) { return "CloseOverlay"; },
            [](const FocusOverlay&) { return "FocusOverlay"; },
            [](const ReadBack&) { return "ReadBack"; },
            [](const OfferClipboard&) { return "OfferClipboard"; },
            [](const EndOffer&) { return "EndOffer"; },
            [](const StartEncode&) { return "StartEncode"; },
            [](const WriteFile&) { return "WriteFile"; },
            [](const StartRecording&) { return "StartRecording"; },
            [](const StopRecording&) { return "StopRecording"; },
            [](const TellUser&) { return "TellUser"; },
        },
        effect
    );
  }

  SessionId sessionOf(const Effect& effect) {
    return std::visit([](const auto& e) { return e.session; }, effect);
  }

  // The session of a reply; nothing for a command.
  std::optional<SessionId> replyTo(const Event& event) {
    return std::visit(
        []<class E>(const E& e) -> std::optional<SessionId> {
          if constexpr (requires { e.session; }) {
            return e.session;
          } else {
            return std::nullopt;
          }
        },
        event
    );
  }

  std::string names(const std::vector<Effect>& effects) {
    std::string out;
    for (const Effect& effect : effects) {
      if (!out.empty()) {
        out += ',';
      }
      out += name(effect);
    }
    return out;
  }

  template <class T> const T* only(const std::vector<Effect>& effects) {
    const T* found = nullptr;
    for (const Effect& effect : effects) {
      if (const auto* e = std::get_if<T>(&effect)) {
        check(found == nullptr, "an effect comes twice");
        found = e;
      }
    }
    return found;
  }

  const Recording* recordingIn(const Phase& phase) {
    return std::visit(
        Overload{
            [](const Idle&) -> const Recording* { return nullptr; },
            [](const Recording& r) -> const Recording* { return &r; },
            [](const Stilling& s) -> const Recording* { return std::get_if<Recording>(&s.rest); },
            [](const Selecting& s) -> const Recording* { return std::get_if<Recording>(&s.rest); },
            [](const Reading& s) -> const Recording* { return std::get_if<Recording>(&s.rest); },
            [](const Delivering& s) -> const Recording* { return std::get_if<Recording>(&s.rest); },
        },
        phase
    );
  }

  // ---- table -----------------------------------------------------------------------------------------------------

  constexpr std::size_t kPhases = 6;
  static_assert(std::variant_size_v<Phase> == kPhases, "a new state needs a column in the table");

  constexpr SessionId kHeld = 5;
  constexpr Outputs kBoth{.clipboard = true, .file = true};

  Phase samplePhase(std::size_t index, const Rest& rest) {
    switch (index) {
    case 0:
      return Idle{};
    case 1:
      return Stilling{.session = kHeld, .kind = PickMode::Area, .outputs = kBoth, .rest = rest};
    case 2:
      return Selecting{.session = kHeld, .outputs = kBoth, .rest = rest};
    case 3:
      return Reading{.session = kHeld, .outputs = kBoth, .rest = rest};
    case 4:
      return Delivering{
          .delivery = {.session = kHeld, .copy = Offering{}, .file = Encoding{.toFile = true}}, .rest = rest
      };
    default:
      return Recording{.session = kHeld, .stage = RecorderStage::Running};
    }
  }

  Event sample(std::type_identity<Print>) { return Print{.kind = PickMode::Area, .outputs = kBoth}; }
  Event sample(std::type_identity<RecordStart>) { return RecordStart{.target = AllScreensTarget{}}; }
  Event sample(std::type_identity<RecordStop>) { return RecordStop{}; }
  Event sample(std::type_identity<ScreenRemoved>) { return ScreenRemoved{}; }
  Event sample(std::type_identity<ScreenLocked>) { return ScreenLocked{}; }
  Event sample(std::type_identity<StillReady>) { return StillReady{kHeld}; }
  Event sample(std::type_identity<StillFailed>) { return StillFailed{kHeld, "no still"}; }
  Event sample(std::type_identity<SelectionMade>) { return SelectionMade{kHeld, AllScreensTarget{}}; }
  Event sample(std::type_identity<Cancelled>) { return Cancelled{kHeld}; }
  Event sample(std::type_identity<ReadBackDone>) { return ReadBackDone{kHeld}; }
  Event sample(std::type_identity<ReadBackFailed>) { return ReadBackFailed{kHeld, "no pixels"}; }
  Event sample(std::type_identity<ClipboardOffered>) { return ClipboardOffered{kHeld}; }
  Event sample(std::type_identity<ClipboardFailed>) { return ClipboardFailed{kHeld, "no clipboard"}; }
  Event sample(std::type_identity<EncodeDone>) { return EncodeDone{kHeld}; }
  Event sample(std::type_identity<EncodeFailed>) { return EncodeFailed{kHeld, "no encode"}; }
  Event sample(std::type_identity<FileWritten>) { return FileWritten{kHeld}; }
  Event sample(std::type_identity<FileFailed>) { return FileFailed{kHeld, "disk full"}; }
  Event sample(std::type_identity<RecordFinished>) { return RecordFinished{kHeld}; }
  Event sample(std::type_identity<RecordFailed>) { return RecordFailed{kHeld, "no recorder"}; }

  template <std::size_t... I> std::vector<Event> sampleEvents(std::index_sequence<I...>) {
    return {sample(std::type_identity<std::variant_alternative_t<I, Event>>{})...};
  }

  std::vector<Event> sampleEvents() {
    return sampleEvents(std::make_index_sequence<std::variant_size_v<Event>>{});
  }

  struct Row {
    const char* event;
    // Per state: "-" changes nothing and has no effects, else "NextState|Effect,Effect".
    std::array<const char*, kPhases> cells;
  };

  // Columns: Idle, Stilling, Selecting, Reading, Delivering, Recording.
  constexpr auto kTable = std::to_array<Row>({
      {"Print",
       {"Stilling|AskStill", "-", "Selecting|FocusOverlay", "-", "Stilling|AskStill", "Stilling|AskStill"}},
      {"RecordStart",
       {"Recording|StartRecording", "-", "Recording|CloseOverlay,ReleaseStill,StartRecording", "-",
        "Recording|StartRecording", "-"}},
      {"RecordStop", {"-", "-", "-", "-", "-", "Recording|StopRecording"}},
      {"ScreenRemoved",
       {"-", "Idle|ReleaseStill,TellUser", "Idle|CloseOverlay,ReleaseStill,TellUser", "-", "-", "-"}},
      {"ScreenLocked", {"-", "Idle|ReleaseStill", "Idle|CloseOverlay,ReleaseStill", "-", "-", "-"}},
      {"StillReady",
       {"Idle|ReleaseStill", "Selecting|ShowOverlay", "-", "-", "Delivering|ReleaseStill", "Recording|ReleaseStill"}},
      {"StillFailed",
       {"-", "Idle|ReleaseStill,TellUser", "Idle|CloseOverlay,ReleaseStill,TellUser", "-", "-", "-"}},
      {"SelectionMade", {"-", "-", "Reading|CloseOverlay,ReadBack", "-", "-", "-"}},
      {"Cancelled", {"-", "Idle|ReleaseStill", "Idle|CloseOverlay,ReleaseStill", "-", "-", "-"}},
      {"ReadBackDone", {"-", "-", "-", "Delivering|ReleaseStill,OfferClipboard,StartEncode", "-", "-"}},
      {"ReadBackFailed", {"-", "-", "-", "Idle|ReleaseStill,TellUser", "-", "-"}},
      {"ClipboardOffered", {"-", "-", "-", "-", "Delivering|", "-"}},
      {"ClipboardFailed", {"-", "-", "-", "-", "Delivering|", "-"}},
      {"EncodeDone", {"-", "-", "-", "-", "Delivering|WriteFile", "-"}},
      {"EncodeFailed", {"-", "-", "-", "-", "Idle|EndOffer,TellUser", "-"}},
      {"FileWritten", {"-", "-", "-", "-", "-", "-"}},
      {"FileFailed", {"-", "-", "-", "-", "-", "-"}},
      {"RecordFinished", {"-", "-", "-", "-", "-", "Idle|"}},
      {"RecordFailed", {"-", "-", "-", "-", "-", "Idle|TellUser"}},
  });
  static_assert(kTable.size() == std::variant_size_v<Event>, "a new event needs a row in the table");

  void testTable() {
    const std::vector<Event> events = sampleEvents();
    for (std::size_t e = 0; e < events.size(); ++e) {
      check(std::string(kTable[e].event) == name(events[e]), std::string("row order: ") + name(events[e]));
      for (std::size_t p = 0; p < kPhases; ++p) {
        const State before{.phase = samplePhase(p, Idle{}), .earlier = {}, .lastSession = kHeld};
        g_where = std::string("table ") + name(before.phase) + " x " + name(events[e]);
        const char* cell = kTable[e].cells[p];
        if (cell == nullptr) {
          check(false, "no decision");
          continue;
        }
        const Transition after = transition(before, events[e]);
        if (std::string(cell) == "-") {
          check(after.state == before && after.effects.empty(),
                std::string("must change nothing, got ") + name(after.state.phase) + "|" + names(after.effects));
        } else {
          const std::string got = std::string(name(after.state.phase)) + "|" + names(after.effects);
          check(got == cell, "expected " + std::string(cell) + ", got " + got);
          check(!(after.state == before) || !after.effects.empty(), "nothing happened");
        }
      }
    }
  }

  void testOtherSessions() {
    const std::vector<Event> events = sampleEvents();
    for (std::size_t p = 0; p < kPhases; ++p) {
      // A reply with an id that no state holds.
      const State before{.phase = samplePhase(p, Idle{}), .earlier = {}, .lastSession = kHeld};
      for (Event event : events) {
        if (!replyTo(event)) {
          continue;
        }
        std::visit(
            []<class E>(E& e) {
              if constexpr (requires { e.session; }) {
                e.session = kHeld - 1;
              }
            },
            event
        );
        g_where = std::string("stale ") + name(before.phase) + " x " + name(event);
        const Transition after = transition(before, event);
        check(after.state == before, "a stale reply changed the state");
        if (std::holds_alternative<StillReady>(event)) {
          const auto* release = only<ReleaseStill>(after.effects);
          check(after.effects.size() == 1 && release != nullptr && release->session == kHeld - 1,
                "a stale still is not released");
        } else {
          check(after.effects.empty(), "a stale reply had effects: " + names(after.effects));
        }
      }

      // A delivery of an earlier session goes on in every state.
      State withEarlier = before;
      withEarlier.earlier.push_back({.session = 2, .copy = Offered{}, .file = Encoding{.toFile = true}});
      g_where = std::string("earlier delivery in ") + name(before.phase);
      Transition step = transition(withEarlier, EncodeDone{2});
      const auto* write = only<WriteFile>(step.effects);
      check(write != nullptr && write->session == 2 && step.effects.size() == 1, "no write: " + names(step.effects));
      check(step.state.phase == before.phase, "the phase changed");
      step = transition(step.state, FileWritten{2});
      check(step.state == before && step.effects.empty(), "the earlier delivery did not end silently");
    }

    // A recording under a picture session.
    const Recording running{.session = 3, .stage = RecorderStage::Running};
    for (std::size_t p = 1; p + 1 < kPhases; ++p) {
      const State before{.phase = samplePhase(p, running), .earlier = {}, .lastSession = kHeld};
      g_where = std::string("recording under ") + name(before.phase);
      Transition step = transition(before, RecordStop{});
      const auto* stop = only<StopRecording>(step.effects);
      const Recording* recording = recordingIn(step.state.phase);
      check(stop != nullptr && stop->session == 3 && step.effects.size() == 1, "stop does not reach the recording");
      check(recording != nullptr && recording->stage == RecorderStage::Stopping, "the recording is not stopping");
      check(transition(step.state, RecordStop{}).effects.empty(), "a second stop had effects");
      Transition finished = transition(step.state, RecordFinished{3});
      check(finished.state.phase == samplePhase(p, Idle{}) && finished.effects.empty(), "finish not applied");
      Transition failed = transition(before, RecordFailed{3, "gone"});
      const auto* told = only<TellUser>(failed.effects);
      check(failed.state.phase == samplePhase(p, Idle{}), "a failed recording stays");
      check(told != nullptr && told->session == 3 && told->failure == Failure::Recording && told->reason == "gone",
            "a failed recording is not told");
      Transition again = transition(before, sample(std::type_identity<RecordStart>{}));
      check(again.state == before && again.effects.empty(), "a second recording started");
    }
  }

  // The message of one delivery whose replies are `events`.
  struct Told {
    std::optional<Failure> failure;
    std::string reason;
    int messages = 0;
    bool offerEnded = false;
    bool over = false;
  };

  Told deliver(Outputs outputs, const std::vector<Event>& events) {
    Transition step{
        .state = {.phase = Reading{.session = kHeld, .outputs = outputs, .rest = Idle{}}, .lastSession = kHeld},
        .effects = {}
    };
    step = transition(step.state, ReadBackDone{kHeld});
    check((only<OfferClipboard>(step.effects) != nullptr) == outputs.clipboard, "offer does not follow the outputs");
    Told told;
    for (const Event& event : events) {
      step = transition(step.state, event);
      if (const auto* message = only<TellUser>(step.effects)) {
        ++told.messages;
        told.failure = message->failure;
        told.reason = message->reason;
      }
      told.offerEnded = told.offerEnded || only<EndOffer>(step.effects) != nullptr;
    }
    told.over = std::holds_alternative<Idle>(step.state.phase);
    return told;
  }

  void testDeliveryMessages() {
    const Event offered = ClipboardOffered{kHeld};
    const Event refused = ClipboardFailed{kHeld, "refused"};
    const Event encoded = EncodeDone{kHeld};
    const Event written = FileWritten{kHeld};
    const Event unwritten = FileFailed{kHeld, "disk full"};
    constexpr Outputs kCopy{.clipboard = true, .file = false};
    constexpr Outputs kFile{.clipboard = false, .file = true};
    constexpr Outputs kNeither{.clipboard = false, .file = false};

    const auto expect = [](const char* what, const Told& told, std::optional<Failure> failure, const char* reason) {
      g_where = std::string("delivery: ") + what;
      check(told.over, "not over");
      check(told.failure == failure, "wrong message");
      check(told.messages == (failure ? 1 : 0), "wrong number of messages");
      check(told.reason == reason, "wrong reason: " + told.reason);
      check(told.offerEnded == (failure == Failure::Encode), "offer ended wrongly");
    };
    expect("all good", deliver(kBoth, {offered, encoded, written}), std::nullopt, "");
    expect("copy only", deliver(kCopy, {encoded, offered}), std::nullopt, "");
    expect("file only", deliver(kFile, {encoded, written}), std::nullopt, "");
    expect("encode only", deliver(kNeither, {encoded}), std::nullopt, "");
    expect("full disk keeps the clipboard", deliver(kBoth, {offered, encoded, unwritten}), Failure::NotSaved,
           "disk full");
    expect("full disk before the offer", deliver(kBoth, {encoded, unwritten, offered}), Failure::NotSaved,
           "disk full");
    expect("full disk without a copy", deliver(kFile, {encoded, unwritten}), Failure::NotDelivered, "disk full");
    expect("both fail", deliver(kBoth, {refused, encoded, unwritten}), Failure::NotDelivered, "refused");
    expect("copy fails", deliver(kBoth, {refused, encoded, written}), Failure::NotCopied, "refused");
    expect("copy fails last", deliver(kBoth, {encoded, written, refused}), Failure::NotCopied, "refused");
    expect("encode fails", deliver(kBoth, {offered, EncodeFailed{kHeld, "no memory"}}), Failure::Encode, "no memory");

    g_where = "take without a pick";
    const Target area = AreaTarget{.rect = {.x = 1, .y = 2, .width = 30, .height = 40}};
    Transition step = transition(State{}, Print{.kind = area, .outputs = kBoth});
    step = transition(step.state, StillReady{step.state.lastSession});
    const auto* read = only<ReadBack>(step.effects);
    check(std::holds_alternative<Reading>(step.state.phase) && step.effects.size() == 1 && read != nullptr
              && read->target == area,
          "a known target is not read back at once: " + names(step.effects));
  }

  // ---- model -----------------------------------------------------------------------------------------------------

  enum class Request { Still, Overlay, ReadBack, Clipboard, Encode, File, Record };

  struct Session {
    Outputs outputs{.clipboard = false, .file = false};
    bool cancelled = false;
    bool recording = false;
    bool recorded = false;
    bool copied = false;
    bool copyFailed = false;
    bool encoded = false;
    bool encodeFailed = false;
    bool written = false;
    bool writeFailed = false;
    int messages = 0;
    std::optional<Failure> failure;
  };

  struct Coverage {
    std::set<std::size_t> phases;
    std::set<Failure> failures;
    std::set<std::string> effects;
    int printOverRecording = 0;
    int earlierDeliveries = 0;
    int cancelled = 0;
    int delivered = 0;
  };

  using Data = std::variant<Stilling, Selecting, Reading, Delivery, Recording>;
  using Sessions = std::map<SessionId, std::vector<Data>>;

  Sessions sessionsIn(const State& state) {
    Sessions out;
    const auto picture = [&](auto copy) {
      if (const auto* recording = std::get_if<Recording>(&copy.rest)) {
        out[recording->session].push_back(*recording);
      }
      copy.rest = Idle{};
      out[copy.session].push_back(copy);
    };
    std::visit(
        Overload{
            [](const Idle&) {},
            [&](const Recording& r) { out[r.session].push_back(r); },
            [&](const Stilling& s) { picture(s); },
            [&](const Selecting& s) { picture(s); },
            [&](const Reading& s) { picture(s); },
            [&](const Delivering& s) {
              if (const auto* recording = std::get_if<Recording>(&s.rest)) {
                out[recording->session].push_back(*recording);
              }
              out[s.delivery.session].push_back(s.delivery);
            },
        },
        state.phase
    );
    for (const Delivery& delivery : state.earlier) {
      out[delivery.session].push_back(delivery);
    }
    return out;
  }

  // The session that waits for its still, picks on it or reads it.
  std::optional<SessionId> stillHolder(const Phase& phase) {
    return std::visit(
        Overload{
            [](const Stilling& s) -> std::optional<SessionId> { return s.session; },
            [](const Selecting& s) -> std::optional<SessionId> { return s.session; },
            [](const Reading& s) -> std::optional<SessionId> { return s.session; },
            [](const Idle&) -> std::optional<SessionId> { return std::nullopt; },
            [](const Delivering&) -> std::optional<SessionId> { return std::nullopt; },
            [](const Recording&) -> std::optional<SessionId> { return std::nullopt; },
        },
        phase
    );
  }

  class World {
  public:
    World(unsigned seed, Coverage& coverage) : m_rng(seed), m_coverage(coverage) {}

    void run(int steps) {
      for (m_step = 0; m_step < steps && g_failures == 0; ++m_step) {
        randomStep();
      }
      while (!m_pending.empty() && g_failures == 0) {
        ++m_step;
        answerOne();
      }
      if (g_failures == 0) {
        checkEnd();
      }
    }

    [[nodiscard]] int step() const { return m_step; }

  private:
    unsigned pick(unsigned n) { return m_rng() % n; }
    bool chance(unsigned percent) { return pick(100) < percent; }

    Target randomTarget() {
      switch (pick(4)) {
      case 0:
        return AreaTarget{.rect = {.x = 0, .y = 0, .width = 8, .height = 8}};
      case 1:
        return WindowTarget{.window = pick(4)};
      case 2:
        return ScreenTarget{.output = "DP-1"};
      default:
        return AllScreensTarget{};
      }
    }

    Event randomPrint() {
      PrintKind kind = chance(60) ? PrintKind{static_cast<PickMode>(pick(3))} : PrintKind{randomTarget()};
      return Print{.kind = std::move(kind), .outputs = {.clipboard = chance(75), .file = chance(75)}};
    }

    void randomStep() {
      const unsigned roll = pick(100);
      if (roll < 45 && !m_pending.empty()) {
        answerOne();
      } else if (roll < 60) {
        feed(randomPrint(), false);
      } else if (roll < 64) {
        feed(RecordStart{randomTarget()}, false);
      } else if (roll < 68) {
        feed(RecordStop{}, false);
      } else if (roll < 70) {
        feed(chance(50) ? Event{ScreenRemoved{}} : Event{ScreenLocked{}}, false);
      } else if (roll < 73) {
        // Escape before the overlay has asked for anything.
        if (const auto holder = stillHolder(m_state.phase)) {
          feed(Cancelled{*holder}, false);
        }
      } else if (roll < 76) {
        if (!m_stills.empty()) {
          feed(StillFailed{*m_stills.begin(), "compositor"}, false);
        }
      } else if (roll < 79) {
        if (!m_recorders.empty()) {
          const SessionId id = *m_recorders.begin();
          m_recorders.erase(m_recorders.begin());
          std::erase(m_pending, std::pair{Request::Record, id});
          if (chance(50)) {
            m_sessions[id].recorded = true;
            feed(RecordFinished{id}, false);
          } else {
            feed(RecordFailed{id, "recorder"}, false);
          }
        }
      } else if (roll < 89) {
        if (!m_answered.empty()) {
          feed(m_answered[pick(static_cast<unsigned>(m_answered.size()))], true);
        }
      } else {
        unasked();
      }
    }

    // A reply that no request waits for: an id from another time, or a reply out of turn.
    void unasked() {
      const SessionId id = pick(static_cast<unsigned>(m_state.lastSession) + 4);
      const auto waits = [&](Request request) { return std::ranges::find(m_pending, std::pair{request, id}) != m_pending.end(); };
      switch (pick(9)) {
      case 0:
        if (!waits(Request::Still)) {
          feed(StillReady{id}, true);
        }
        break;
      case 1:
        if (!waits(Request::Overlay)) {
          feed(SelectionMade{id, randomTarget()}, true);
        }
        break;
      case 2:
        if (!waits(Request::ReadBack)) {
          feed(chance(50) ? Event{ReadBackDone{id}} : Event{ReadBackFailed{id, "x"}}, true);
        }
        break;
      case 3:
        if (!waits(Request::Clipboard)) {
          feed(chance(50) ? Event{ClipboardOffered{id}} : Event{ClipboardFailed{id, "x"}}, true);
        }
        break;
      case 4:
        if (!waits(Request::Encode)) {
          feed(chance(50) ? Event{EncodeDone{id}} : Event{EncodeFailed{id, "x"}}, true);
        }
        break;
      case 5:
        if (!waits(Request::File)) {
          feed(chance(50) ? Event{FileWritten{id}} : Event{FileFailed{id, "x"}}, true);
        }
        break;
      case 6:
        if (!m_stills.contains(id)) {
          feed(StillFailed{id, "x"}, true);
        }
        break;
      case 7:
        if (!m_recorders.contains(id)) {
          feed(chance(50) ? Event{RecordFinished{id}} : Event{RecordFailed{id, "x"}}, true);
        }
        break;
      default:
        if (stillHolder(m_state.phase) != id) {
          feed(Cancelled{id}, true);
        }
        break;
      }
    }

    void answerOne() {
      const auto at = pick(static_cast<unsigned>(m_pending.size()));
      const auto [request, id] = m_pending[at];
      m_pending.erase(m_pending.begin() + static_cast<std::ptrdiff_t>(at));
      Session& session = m_sessions[id];
      const bool ok = chance(75);
      Event reply = Cancelled{id};
      switch (request) {
      case Request::Still:
        reply = ok ? Event{StillReady{id}} : Event{StillFailed{id, "still"}};
        break;
      case Request::Overlay:
        reply = ok ? Event{SelectionMade{id, randomTarget()}} : Event{Cancelled{id}};
        break;
      case Request::ReadBack:
        reply = ok ? Event{ReadBackDone{id}} : Event{ReadBackFailed{id, "read"}};
        break;
      case Request::Clipboard:
        (ok ? session.copied : session.copyFailed) = true;
        if (!ok) {
          m_offers.erase(id);
        }
        reply = ok ? Event{ClipboardOffered{id}} : Event{ClipboardFailed{id, "clipboard"}};
        break;
      case Request::Encode:
        (ok ? session.encoded : session.encodeFailed) = true;
        reply = ok ? Event{EncodeDone{id}} : Event{EncodeFailed{id, "encode"}};
        break;
      case Request::File:
        (ok ? session.written : session.writeFailed) = true;
        reply = ok ? Event{FileWritten{id}} : Event{FileFailed{id, "file"}};
        break;
      case Request::Record:
        m_recorders.erase(id);
        session.recorded = ok;
        reply = ok ? Event{RecordFinished{id}} : Event{RecordFailed{id, "recorder"}};
        break;
      }
      feed(reply, false);
      m_answered.push_back(reply);
    }

    void feed(const Event& event, bool mustBeIgnored) {
      const State before = m_state;
      const std::string what = std::string(name(before.phase)) + " x " + name(event);
      // A locked screen ends the unpicked session as its user cancelling it would.
      const auto* cancel = std::get_if<Cancelled>(&event);
      const bool locked = std::holds_alternative<ScreenLocked>(event);
      const bool picking =
          std::holds_alternative<Stilling>(before.phase) || std::holds_alternative<Selecting>(before.phase);
      if (picking && (locked || (cancel != nullptr && stillHolder(before.phase) == cancel->session))) {
        m_sessions[*stillHolder(before.phase)].cancelled = true;
        ++m_coverage.cancelled;
      }
      if (std::holds_alternative<Print>(event) && std::holds_alternative<Recording>(before.phase)) {
        ++m_coverage.printOverRecording;
      }
      // A reply that carries a still hands the world a live one, whoever asked.
      if (const auto* ready = std::get_if<StillReady>(&event)) {
        m_stills.insert(ready->session);
      }

      Transition after = transition(m_state, event);
      m_state = std::move(after.state);

      if (mustBeIgnored) {
        check(m_state == before, "a reply that nothing asked for changed the state: " + what);
        for (const Effect& effect : after.effects) {
          check(std::holds_alternative<StillReady>(event) && std::holds_alternative<ReleaseStill>(effect),
                "a reply that nothing asked for had an effect: " + what + " " + name(effect));
        }
      }
      const std::optional<SessionId> reply = replyTo(event);
      const Sessions was = sessionsIn(before);
      const Sessions is = sessionsIn(m_state);
      if (reply) {
        for (const Effect& effect : after.effects) {
          check(sessionOf(effect) == *reply, "a reply acted on another session: " + what + " " + name(effect));
        }
      }
      if (reply || std::holds_alternative<Print>(event)) {
        for (const auto& [id, data] : was) {
          if (reply != id) {
            const auto it = is.find(id);
            check(it != is.end() && it->second == data, "another session changed: " + what);
          }
        }
        for (const auto& [id, data] : is) {
          check(reply == id || was.contains(id) || id > before.lastSession, "a session came back: " + what);
        }
      }

      for (const Effect& effect : after.effects) {
        perform(effect, event, what);
      }
      checkInvariants(what);
    }

    void once(const char* effect, SessionId id, const std::string& what) {
      check(m_done.insert({effect, id}).second, std::string(effect) + " twice for one session: " + what);
    }

    void perform(const Effect& effect, const Event& event, const std::string& what) {
      m_coverage.effects.insert(name(effect));
      std::visit(
          Overload{
              [&](const AskStill& e) {
                once("AskStill", e.session, what);
                m_sessions[e.session].outputs = std::get<Print>(event).outputs;
                m_stills.insert(e.session);
                m_pending.emplace_back(Request::Still, e.session);
              },
              [&](const ReleaseStill& e) { m_stills.erase(e.session); },
              [&](const ShowOverlay& e) {
                once("ShowOverlay", e.session, what);
                m_overlays.insert(e.session);
                m_pending.emplace_back(Request::Overlay, e.session);
              },
              [&](const CloseOverlay& e) {
                check(m_overlays.erase(e.session) == 1, "closed an overlay that is not open: " + what);
              },
              [&](const FocusOverlay& e) {
                check(m_overlays.contains(e.session), "focused an overlay that is not open: " + what);
              },
              [&](const ReadBack& e) {
                once("ReadBack", e.session, what);
                check(m_stills.contains(e.session), "read back of a released still: " + what);
                m_pending.emplace_back(Request::ReadBack, e.session);
              },
              [&](const OfferClipboard& e) {
                once("OfferClipboard", e.session, what);
                check(m_sessions[e.session].outputs.clipboard, "offered without being asked to: " + what);
                m_offers.insert(e.session);
                m_pending.emplace_back(Request::Clipboard, e.session);
              },
              [&](const EndOffer& e) {
                check(m_offers.erase(e.session) == 1, "ended an offer that is not live: " + what);
              },
              [&](const StartEncode& e) {
                once("StartEncode", e.session, what);
                m_pending.emplace_back(Request::Encode, e.session);
              },
              [&](const WriteFile& e) {
                once("WriteFile", e.session, what);
                const Session& session = m_sessions[e.session];
                check(session.encoded && session.outputs.file, "write without a picture or without a file: " + what);
                m_pending.emplace_back(Request::File, e.session);
              },
              [&](const StartRecording& e) {
                once("StartRecording", e.session, what);
                check(m_recorders.empty(), "two recordings: " + what);
                m_sessions[e.session].recording = true;
                m_recorders.insert(e.session);
              },
              [&](const StopRecording& e) {
                once("StopRecording", e.session, what);
                check(m_recorders.contains(e.session), "stopped a recording that does not run: " + what);
                m_pending.emplace_back(Request::Record, e.session);
              },
              [&](const TellUser& e) {
                Session& session = m_sessions[e.session];
                ++session.messages;
                session.failure = e.failure;
                m_coverage.failures.insert(e.failure);
              },
          },
          effect
      );
    }

    void checkInvariants(const std::string& what) {
      m_coverage.phases.insert(m_state.phase.index());
      m_coverage.earlierDeliveries += m_state.earlier.empty() ? 0 : 1;

      std::set<SessionId> overlay;
      if (const auto* selecting = std::get_if<Selecting>(&m_state.phase)) {
        overlay.insert(selecting->session);
      }
      check(m_overlays == overlay, "the overlay does not follow the selection: " + what);

      std::set<SessionId> still;
      if (const auto holder = stillHolder(m_state.phase)) {
        still.insert(*holder);
      }
      check(m_stills == still, "live stills differ from the one that is needed: " + what);

      const Recording* recording = recordingIn(m_state.phase);
      std::set<SessionId> recorder;
      if (recording != nullptr) {
        recorder.insert(recording->session);
      }
      check(m_recorders == recorder, "the recorder and the state disagree: " + what);

      for (const SessionId id : m_offers) {
        check(!m_sessions[id].encodeFailed, "an offer outlived its failed encode: " + what);
      }

      std::vector<SessionId> deliveries;
      for (const Delivery& delivery : m_state.earlier) {
        deliveries.push_back(delivery.session);
      }
      if (const auto* delivering = std::get_if<Delivering>(&m_state.phase)) {
        deliveries.push_back(delivering->delivery.session);
      }
      for (const SessionId id : deliveries) {
        check(std::ranges::count(deliveries, id) == 1, "a delivery twice: " + what);
        check(std::ranges::any_of(m_pending, [&](const auto& p) { return p.second == id; }),
              "a delivery that waits for nothing: " + what);
      }
    }

    void checkEnd() {
      const std::string what = std::string("at the end, in ") + name(m_state.phase);
      const bool rests =
          std::holds_alternative<Idle>(m_state.phase) || std::holds_alternative<Recording>(m_state.phase);
      check(rests, "not at rest " + what);
      check(m_state.earlier.empty(), "deliveries left " + what);
      check(m_stills.empty() && m_overlays.empty(), "a still or an overlay left " + what);
      const Recording* running = recordingIn(m_state.phase);
      check(running == nullptr || running->stage == RecorderStage::Running, "a stop without an end " + what);
      for (const auto& [id, s] : m_sessions) {
        const std::string which = " (session " + std::to_string(id) + ")";
        check(s.messages <= 1, "more than one message" + which);
        check(!(s.cancelled && s.messages > 0), "a message after a cancel" + which);
        if (s.cancelled) {
          check(!m_offers.contains(id), "cancelled but offered" + which);
        } else if (s.messages == 1) {
          checkMessage(id, s, which);
        } else if (s.recording) {
          check(s.recorded || (running != nullptr && running->session == id), "a recording vanished" + which);
        } else {
          ++m_coverage.delivered;
          check(s.encoded, "ended without a picture" + which);
          check(!s.outputs.clipboard || (s.copied && m_offers.contains(id)), "the clipboard lacks it" + which);
          check(!s.outputs.file || s.written, "no file" + which);
        }
      }
    }

    void checkMessage(SessionId id, const Session& s, const std::string& which) {
      switch (*s.failure) {
      case Failure::Capture:
      case Failure::ScreenRemoved:
        check(!s.encoded && !m_offers.contains(id), "a capture failure after a picture" + which);
        break;
      case Failure::Encode:
        check(s.encodeFailed && !m_offers.contains(id), "wrong encode message" + which);
        break;
      case Failure::NotCopied:
        check(s.copyFailed && !s.writeFailed && (s.written || !s.outputs.file), "wrong not-copied message" + which);
        break;
      case Failure::NotSaved:
        check(s.writeFailed && s.copied && m_offers.contains(id), "wrong not-saved message" + which);
        break;
      case Failure::NotDelivered:
        check(s.writeFailed && !s.copied, "wrong not-delivered message" + which);
        break;
      case Failure::Recording:
        check(s.recording && !s.recorded, "wrong recording message" + which);
        break;
      }
    }

    std::mt19937 m_rng;
    Coverage& m_coverage;
    int m_step = 0;
    State m_state;
    std::vector<std::pair<Request, SessionId>> m_pending;
    std::vector<Event> m_answered;
    std::set<SessionId> m_stills;
    std::set<SessionId> m_overlays;
    std::set<SessionId> m_offers;
    std::set<SessionId> m_recorders;
    std::set<std::pair<std::string, SessionId>> m_done;
    std::map<SessionId, Session> m_sessions;
  };

  void testModel() {
    Coverage coverage;
    for (unsigned seed = 1; seed <= 3000 && g_failures == 0; ++seed) {
      g_where = "model seed " + std::to_string(seed);
      World world(seed, coverage);
      world.run(120);
      if (g_failures != 0) {
        std::println(stderr, "model failed with seed {} at step {}", seed, world.step());
      }
    }
    if (g_failures != 0) {
      return;
    }
    g_where = "model coverage";
    check(coverage.phases.size() == kPhases, "a state was never reached");
    check(coverage.effects.size() == std::variant_size_v<Effect>, "an effect never happened");
    check(coverage.failures.size() == 7, "a failure message never happened");
    check(coverage.printOverRecording > 0 && coverage.earlierDeliveries > 0, "a parallel session never happened");
    check(coverage.cancelled > 0 && coverage.delivered > 0, "an outcome never happened");
  }

} // namespace

int main() {
  // The model first: it stops at its first failing seed, whatever the fixed cases say.
  testModel();
  testTable();
  testOtherSessions();
  testDeliveryMessages();
  if (g_failures != 0) {
    std::println(stderr, "{} failures", g_failures);
  }
  return g_failures == 0 ? 0 : 1;
}
