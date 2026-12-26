// Model and table tests of the capture session core and of its owner.
//
// Model: seeded random commands, replies (also late, repeated, unknown and unasked ones) and a small world that carries
// out the effects. Invariants after every step: at most one overlay, and only while selecting; a countdown only while
// counting; at most one live still, held only by the session that needs it; no reply changes another session; a reply
// that nothing asked for changes nothing; a newer picture's offer is never followed by an older one's; after the world
// answers all requests, every session ended as delivered, opened in the editor, cancelled or with one message.
//
// Owner: the same random run through capture::CaptureSession over fake ports, which see the effects as calls.
#include "capture/capture_session.h"
#include "capture/capture_session_owner.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <print>
#include <random>
#include <set>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

using namespace capture_session;

namespace capture {

  // The test's own: which job a picture belongs to.
  struct CaptureSettings {
    int serial = 0;
  };

} // namespace capture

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
            [](const Counting&) { return "Counting"; },
            [](const Reading&) { return "Reading"; },
            [](const Growing&) { return "Growing"; },
            [](const Delivering&) { return "Delivering"; },
        },
        phase
    );
  }

  const char* name(const Event& event) {
    return std::visit(
        Overload{
            [](const Print&) { return "Print"; },
            [](const ScreenRemoved&) { return "ScreenRemoved"; },
            [](const ScreenLocked&) { return "ScreenLocked"; },
            [](const Deliver&) { return "Deliver"; },
            [](const StillReady&) { return "StillReady"; },
            [](const StillFailed&) { return "StillFailed"; },
            [](const SelectionMade&) { return "SelectionMade"; },
            [](const Cancelled&) { return "Cancelled"; },
            [](const CountdownDone&) { return "CountdownDone"; },
            [](const ReadBackDone&) { return "ReadBackDone"; },
            [](const ReadBackFailed&) { return "ReadBackFailed"; },
            [](const PageDone&) { return "PageDone"; },
            [](const PageFailed&) { return "PageFailed"; },
            [](const ClipboardOffered&) { return "ClipboardOffered"; },
            [](const ClipboardFailed&) { return "ClipboardFailed"; },
            [](const EncodeDone&) { return "EncodeDone"; },
            [](const EncodeFailed&) { return "EncodeFailed"; },
            [](const FileWritten&) { return "FileWritten"; },
            [](const FileFailed&) { return "FileFailed"; },
        },
        event
    );
  }

  const char* name(const Effect& effect) {
    return std::visit(
        Overload{
            [](const AskStill&) { return "AskStill"; },
            [](const ReleaseStill&) { return "ReleaseStill"; },
            [](const PrepareOverlay&) { return "PrepareOverlay"; },
            [](const ShowOverlay&) { return "ShowOverlay"; },
            [](const CloseOverlay&) { return "CloseOverlay"; },
            [](const FocusOverlay&) { return "FocusOverlay"; },
            [](const StartCountdown&) { return "StartCountdown"; },
            [](const StopCountdown&) { return "StopCountdown"; },
            [](const ReadBack&) { return "ReadBack"; },
            [](const StartPage&) { return "StartPage"; },
            [](const FinishPage&) { return "FinishPage"; },
            [](const StopPage&) { return "StopPage"; },
            [](const OfferClipboard&) { return "OfferClipboard"; },
            [](const EndOffer&) { return "EndOffer"; },
            [](const StartEncode&) { return "StartEncode"; },
            [](const OpenEditor&) { return "OpenEditor"; },
            [](const Publish&) { return "Publish"; },
            [](const WriteFile&) { return "WriteFile"; },
            [](const Saved&) { return "Saved"; },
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

  // ---- table -----------------------------------------------------------------------------------------------------

  constexpr std::size_t kPhases = 7;
  static_assert(std::variant_size_v<Phase> == kPhases, "a new state needs a column in the table");

  constexpr SessionId kHeld = 5;
  constexpr Outputs kBoth{.clipboard = true, .file = true};

  Phase samplePhase(std::size_t index) {
    switch (index) {
    case 0:
      return Idle{};
    case 1:
      return Stilling{.session = kHeld, .kind = PickMode::Area, .outputs = kBoth};
    case 2:
      return Selecting{.session = kHeld, .outputs = kBoth};
    case 3:
      return Counting{.session = kHeld, .target = AllScreensTarget{}, .outputs = kBoth};
    case 4:
      return Reading{.session = kHeld, .outputs = kBoth};
    case 5:
      return Growing{.session = kHeld, .outputs = kBoth};
    default:
      return Delivering{.delivery = {.session = kHeld, .copy = Offering{}, .file = Encoding{.toFile = true}}};
    }
  }

  Event sample(std::type_identity<Print>) { return Print{.kind = PickMode::Area, .outputs = kBoth}; }
  Event sample(std::type_identity<ScreenRemoved>) { return ScreenRemoved{}; }
  Event sample(std::type_identity<ScreenLocked>) { return ScreenLocked{}; }
  Event sample(std::type_identity<Deliver>) { return Deliver{.outputs = kBoth}; }
  Event sample(std::type_identity<StillReady>) { return StillReady{kHeld}; }
  Event sample(std::type_identity<StillFailed>) { return StillFailed{kHeld, "no still"}; }
  Event sample(std::type_identity<SelectionMade>) { return SelectionMade{kHeld, AllScreensTarget{}}; }
  Event sample(std::type_identity<Cancelled>) { return Cancelled{kHeld}; }
  Event sample(std::type_identity<CountdownDone>) { return CountdownDone{kHeld}; }
  Event sample(std::type_identity<ReadBackDone>) { return ReadBackDone{kHeld}; }
  Event sample(std::type_identity<ReadBackFailed>) { return ReadBackFailed{kHeld, "no pixels"}; }
  Event sample(std::type_identity<PageDone>) { return PageDone{kHeld}; }
  Event sample(std::type_identity<PageFailed>) { return PageFailed{kHeld, "no page"}; }
  Event sample(std::type_identity<ClipboardOffered>) { return ClipboardOffered{kHeld}; }
  Event sample(std::type_identity<ClipboardFailed>) { return ClipboardFailed{kHeld, "no clipboard"}; }
  Event sample(std::type_identity<EncodeDone>) { return EncodeDone{kHeld}; }
  Event sample(std::type_identity<EncodeFailed>) { return EncodeFailed{kHeld, "no encode"}; }
  Event sample(std::type_identity<FileWritten>) { return FileWritten{kHeld}; }
  Event sample(std::type_identity<FileFailed>) { return FileFailed{kHeld, "disk full"}; }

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

  // Columns: Idle, Stilling, Selecting, Counting, Reading, Growing, Delivering.
  constexpr auto kTable = std::to_array<Row>({
      {"Print",
       {"Stilling|AskStill,PrepareOverlay", "-", "Selecting|FocusOverlay", "-", "-", "Growing|FinishPage",
        "Stilling|AskStill,PrepareOverlay"}},
      {"ScreenRemoved",
       {"-", "Idle|CloseOverlay,ReleaseStill,TellUser", "Idle|CloseOverlay,ReleaseStill,TellUser", "-", "-",
        "Idle|StopPage,TellUser", "-"}},
      {"ScreenLocked",
       {"-", "Idle|CloseOverlay,ReleaseStill", "Idle|CloseOverlay,ReleaseStill", "Idle|StopCountdown", "-",
        "Idle|StopPage", "-"}},
      {"Deliver",
       {"Delivering|OfferClipboard,StartEncode", "Stilling|OfferClipboard,StartEncode",
        "Selecting|OfferClipboard,StartEncode", "Counting|OfferClipboard,StartEncode",
        "Reading|OfferClipboard,StartEncode", "Growing|OfferClipboard,StartEncode",
        "Delivering|OfferClipboard,StartEncode"}},
      {"StillReady",
       {"Idle|ReleaseStill", "Selecting|ShowOverlay", "-", "Counting|ReleaseStill", "-", "Growing|ReleaseStill",
        "Delivering|ReleaseStill"}},
      {"StillFailed",
       {"-", "Idle|CloseOverlay,ReleaseStill,TellUser", "Idle|CloseOverlay,ReleaseStill,TellUser", "-", "-", "-", "-"}},
      {"SelectionMade", {"-", "-", "Reading|CloseOverlay,ReadBack", "-", "-", "-", "-"}},
      {"Cancelled",
       {"-", "Idle|CloseOverlay,ReleaseStill", "Idle|CloseOverlay,ReleaseStill", "Idle|StopCountdown", "-",
        "Idle|StopPage", "-"}},
      {"CountdownDone", {"-", "-", "-", "Stilling|AskStill", "-", "-", "-"}},
      {"ReadBackDone", {"-", "-", "-", "-", "Delivering|ReleaseStill,OfferClipboard,StartEncode", "-", "-"}},
      {"ReadBackFailed", {"-", "-", "-", "-", "Idle|ReleaseStill,TellUser", "-", "-"}},
      {"PageDone", {"-", "-", "-", "-", "-", "Delivering|StopPage,OfferClipboard,StartEncode", "-"}},
      {"PageFailed", {"-", "-", "-", "-", "-", "Idle|StopPage,TellUser", "-"}},
      {"ClipboardOffered", {"-", "-", "-", "-", "-", "-", "Delivering|"}},
      {"ClipboardFailed", {"-", "-", "-", "-", "-", "-", "Delivering|"}},
      {"EncodeDone", {"-", "-", "-", "-", "-", "-", "Delivering|Publish,WriteFile"}},
      {"EncodeFailed", {"-", "-", "-", "-", "-", "-", "Idle|EndOffer,TellUser"}},
      {"FileWritten", {"-", "-", "-", "-", "-", "-", "-"}},
      {"FileFailed", {"-", "-", "-", "-", "-", "-", "-"}},
  });
  static_assert(kTable.size() == std::variant_size_v<Event>, "a new event needs a row in the table");

  void testTable() {
    const std::vector<Event> events = sampleEvents();
    for (std::size_t e = 0; e < events.size(); ++e) {
      check(std::string(kTable[e].event) == name(events[e]), std::string("row order: ") + name(events[e]));
      for (std::size_t p = 0; p < kPhases; ++p) {
        const State before{.phase = samplePhase(p), .earlier = {}, .lastSession = kHeld};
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
      const State before{.phase = samplePhase(p), .earlier = {}, .lastSession = kHeld};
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
      check(
          write != nullptr && write->session == 2 && names(step.effects) == "Publish,WriteFile",
          "no write: " + names(step.effects)
      );
      check(step.state.phase == before.phase, "the phase changed");
      step = transition(step.state, FileWritten{2});
      check(step.state == before && names(step.effects) == "Saved", "the earlier delivery did not end with its file");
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
        .state = {.phase = Reading{.session = kHeld, .outputs = outputs}, .lastSession = kHeld}, .effects = {}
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
  }

  // A Print of `kind` up to the read back that it asks for.
  Transition upToReadBack(const PrintKind& kind, Outputs outputs) {
    Transition step = transition(State{}, Print{.kind = kind, .outputs = outputs});
    return transition(step.state, StillReady{step.state.lastSession});
  }

  void testReadBack() {
    g_where = "take without a pick";
    const Target area = AreaTarget{.rect = {.x = 1, .y = 2, .width = 30, .height = 40}};
    Transition step = upToReadBack(area, kBoth);
    const auto* read = only<ReadBack>(step.effects);
    check(
        std::holds_alternative<Reading>(step.state.phase)
            && step.effects.size() == 1
            && read != nullptr
            && read->target == area
            && read->outputs == kBoth,
        "a known target is not read back at once: " + names(step.effects)
    );

    g_where = "window by identifier";
    const Target window = WindowTarget{.identifier = "f00d"};
    step = upToReadBack(window, kBoth);
    read = only<ReadBack>(step.effects);
    check(read != nullptr && read->target == window, "the window is not the one that was named");

    g_where = "outputs of the pick";
    constexpr Outputs kFile{.clipboard = false, .file = true};
    for (const bool chosen : {false, true}) {
      step = upToReadBack(PickMode::Area, kBoth);
      const SessionId session = step.state.lastSession;
      step = transition(
          step.state,
          SelectionMade{
              .session = session, .target = area, .outputs = chosen ? std::optional(kFile) : std::optional<Outputs>{}
          }
      );
      read = only<ReadBack>(step.effects);
      check(read != nullptr && read->outputs == (chosen ? kFile : kBoth), "the pick's outputs do not decide");
    }

    g_where = "editor";
    step = upToReadBack(area, {.clipboard = true, .file = true, .editor = true});
    step = transition(step.state, ReadBackDone{step.state.lastSession});
    check(
        std::holds_alternative<Idle>(step.state.phase) && names(step.effects) == "ReleaseStill,OpenEditor",
        "the editor does not get the picture alone: " + names(step.effects)
    );
  }

  // A pick with a timer: the still goes, a new one is taken when the countdown ends, and that one is read.
  void testTimer() {
    g_where = "timer";
    const Target area = AreaTarget{.rect = {.x = 1, .y = 2, .width = 30, .height = 40}};
    constexpr Outputs kFile{.clipboard = false, .file = true};
    Transition step = upToReadBack(PickMode::Bar, kBoth);
    const SessionId session = step.state.lastSession;
    step = transition(
        step.state, SelectionMade{.session = session, .target = area, .outputs = kFile, .delay = 5}
    );
    const auto* start = only<StartCountdown>(step.effects);
    check(
        std::holds_alternative<Counting>(step.state.phase)
            && names(step.effects) == "CloseOverlay,ReleaseStill,StartCountdown"
            && start != nullptr
            && start->seconds == 5,
        "no countdown: " + names(step.effects)
    );
    step = transition(step.state, CountdownDone{session});
    const SessionId timed = step.state.lastSession;
    check(
        names(step.effects) == "AskStill" && timed != session, "no still after the countdown: " + names(step.effects)
    );
    check(
        only<ReadBack>(transition(step.state, StillReady{session}).effects) == nullptr,
        "an answer about the first still passed for the second"
    );
    step = transition(step.state, StillReady{timed});
    const auto* read = only<ReadBack>(step.effects);
    check(
        names(step.effects) == "ReadBack" && read != nullptr && read->target == area && read->outputs == kFile,
        "the choice is not read after the countdown: " + names(step.effects)
    );
  }

  // What the table's rows do not tell apart: a selection that is a page, and what a growing page is given.
  void testPage() {
    const PageTarget page{.output = "DP-1", .rect = {.x = 1, .y = 2, .width = 30, .height = 40}};
    constexpr Outputs kFile{.clipboard = false, .file = true};
    for (std::size_t p = 0; p < kPhases; ++p) {
      const State before{.phase = samplePhase(p), .earlier = {}, .lastSession = kHeld};
      g_where = std::string("page pick in ") + name(before.phase);
      const Transition after =
          transition(before, SelectionMade{.session = kHeld, .target = page, .outputs = kFile, .delay = 5});
      if (!std::holds_alternative<Selecting>(before.phase)) {
        check(after.state == before && after.effects.empty(), "must change nothing: " + names(after.effects));
        continue;
      }
      const auto* start = only<StartPage>(after.effects);
      check(
          std::holds_alternative<Growing>(after.state.phase)
              && names(after.effects) == "CloseOverlay,ReleaseStill,StartPage"
              && start != nullptr
              && start->session == kHeld
              && start->target == page
              && start->outputs == kFile,
          "the page does not start at once: " + names(after.effects)
      );
    }

    const State growing{.phase = Growing{.session = kHeld, .outputs = kBoth}, .earlier = {}, .lastSession = kHeld};
    g_where = "print with a target over a growing page";
    Transition step = transition(growing, Print{.kind = Target{AllScreensTarget{}}, .outputs = kBoth});
    check(step.state == growing && names(step.effects) == "FinishPage", "not Done: " + names(step.effects));

    g_where = "page for the editor";
    State editor = growing;
    editor.phase = Growing{.session = kHeld, .outputs = {.clipboard = true, .file = true, .editor = true}};
    step = transition(editor, PageDone{kHeld});
    check(
        std::holds_alternative<Idle>(step.state.phase) && names(step.effects) == "StopPage,OpenEditor",
        "the editor does not get the page alone: " + names(step.effects)
    );
  }

  // A Print and an editor's delivery, finishing in every order: the clipboard is offered to the newer picture only, or
  // to the older one first.
  void testClipboardOrder() {
    for (const bool deliverFirst : {false, true}) {
      Transition start = transition(State{}, Print{.kind = Target{AllScreensTarget{}}, .outputs = kBoth});
      const SessionId picture = start.state.lastSession;
      start = transition(start.state, StillReady{picture});
      const SessionId editor = picture + 1;
      std::vector<Event> events{
          ReadBackDone{picture}, Deliver{.outputs = kBoth}, ClipboardOffered{picture}, ClipboardOffered{editor},
          EncodeDone{picture},   EncodeDone{editor},        FileWritten{picture},      FileWritten{editor},
      };
      // Every order of these eight; replies that come before their request are dropped by the core.
      std::vector<std::size_t> order(events.size());
      for (std::size_t i = 0; i < order.size(); ++i) {
        order[i] = i;
      }
      do {
        if ((std::ranges::find(order, 1U) < std::ranges::find(order, 0U)) != deliverFirst) {
          continue;
        }
        g_where = "clipboard order";
        State state = start.state;
        SessionId offered = 0;
        for (const std::size_t index : order) {
          Transition step = transition(state, events[index]);
          state = std::move(step.state);
          if (const auto* offer = only<OfferClipboard>(step.effects)) {
            check(offer->session > offered, "an older picture took the clipboard back");
            offered = offer->session;
          }
        }
        if (deliverFirst) {
          check(offered == editor, "the newer picture does not have the clipboard");
        }
      } while (std::ranges::next_permutation(order).found);
    }
  }

  // ---- model -----------------------------------------------------------------------------------------------------

  // What both models draw their commands from.
  class Dice {
  public:
    explicit Dice(unsigned seed) : m_rng(seed) {}

    unsigned pick(unsigned n) { return m_rng() % n; }
    bool chance(unsigned percent) { return pick(100) < percent; }

    Target randomTarget() {
      switch (pick(5)) {
      case 0:
        return AreaTarget{.rect = {.x = 0, .y = 0, .width = 8, .height = 8}};
      case 1:
        return WindowTarget{.identifier = std::to_string(pick(4))};
      case 2:
        return ScreenTarget{.output = "DP-1"};
      case 3:
        return EachScreenTarget{};
      default:
        return AllScreensTarget{};
      }
    }

    // What the overlay can answer with: a page is only ever picked there.
    Target randomPick() {
      return chance(20) ? Target{PageTarget{.output = "DP-1", .rect = {.x = 0, .y = 0, .width = 8, .height = 8}}}
                        : randomTarget();
    }

    PrintKind randomKind() {
      return chance(60) ? PrintKind{static_cast<PickMode>(pick(4))} : PrintKind{randomTarget()};
    }

    Outputs randomOutputs() { return {.clipboard = chance(75), .file = chance(75), .editor = chance(12)}; }

  private:
    std::mt19937 m_rng;
  };

  enum class Request { Still, Overlay, Countdown, ReadBack, Page, Clipboard, Encode, File };

  struct Session {
    Outputs outputs{.clipboard = false, .file = false};
    bool cancelled = false;
    bool edited = false;
    bool offered = false;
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
    int deliveriesOverPick = 0;
    int earlierDeliveries = 0;
    int olderSkipped = 0;
    int cancelled = 0;
    int delivered = 0;
  };

  using Data = std::variant<Stilling, Selecting, Counting, Reading, Growing, Delivery>;
  using Sessions = std::map<SessionId, std::vector<Data>>;

  Sessions sessionsIn(const State& state) {
    Sessions out;
    std::visit(
        Overload{
            [](const Idle&) {},
            [&](const Stilling& s) { out[s.session].push_back(s); },
            [&](const Selecting& s) { out[s.session].push_back(s); },
            [&](const Counting& s) { out[s.session].push_back(s); },
            [&](const Reading& s) { out[s.session].push_back(s); },
            [&](const Growing& s) { out[s.session].push_back(s); },
            [&](const Delivering& s) { out[s.delivery.session].push_back(s.delivery); },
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
            [](const Counting&) -> std::optional<SessionId> { return std::nullopt; },
            [](const Growing&) -> std::optional<SessionId> { return std::nullopt; },
            [](const Delivering&) -> std::optional<SessionId> { return std::nullopt; },
        },
        phase
    );
  }

  // The session that a cancel or a lock ends.
  std::optional<SessionId> unpicked(const Phase& phase) {
    if (const auto* stilling = std::get_if<Stilling>(&phase)) {
      return stilling->session;
    }
    if (const auto* selecting = std::get_if<Selecting>(&phase)) {
      return selecting->session;
    }
    if (const auto* counting = std::get_if<Counting>(&phase)) {
      return counting->session;
    }
    if (const auto* growing = std::get_if<Growing>(&phase)) {
      return growing->session;
    }
    return std::nullopt;
  }

  class World {
  public:
    World(unsigned seed, Coverage& coverage) : m_dice(seed), m_coverage(coverage) {}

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
    void randomStep() {
      const unsigned roll = m_dice.pick(100);
      if (roll < 45 && !m_pending.empty()) {
        answerOne();
      } else if (roll < 62) {
        feed(Print{.kind = m_dice.randomKind(), .outputs = m_dice.randomOutputs()}, false);
      } else if (roll < 68) {
        Outputs outputs = m_dice.randomOutputs();
        outputs.editor = false;
        feed(Deliver{.outputs = outputs}, false);
      } else if (roll < 71) {
        feed(m_dice.chance(50) ? Event{ScreenRemoved{}} : Event{ScreenLocked{}}, false);
      } else if (roll < 75) {
        // Escape before the overlay has asked for anything.
        if (const auto holder = unpicked(m_state.phase)) {
          feed(Cancelled{*holder}, false);
        } else if (const auto reading = stillHolder(m_state.phase)) {
          feed(Cancelled{*reading}, false);
        }
      } else if (roll < 78) {
        if (!m_stills.empty()) {
          feed(StillFailed{*m_stills.begin(), "compositor"}, false);
        }
      } else if (roll < 89) {
        if (!m_answered.empty()) {
          feed(m_answered[m_dice.pick(static_cast<unsigned>(m_answered.size()))], true);
        }
      } else {
        unasked();
      }
    }

    // A reply that no request waits for: an id from another time, or a reply out of turn.
    void unasked() {
      const SessionId id = m_dice.pick(static_cast<unsigned>(m_state.lastSession) + 4);
      const auto waits = [&](Request request) {
        return std::ranges::find(m_pending, std::pair{request, id}) != m_pending.end();
      };
      switch (m_dice.pick(10)) {
      case 0:
        if (!waits(Request::Still)) {
          feed(StillReady{id}, true);
        }
        break;
      case 1:
        if (!waits(Request::Overlay)) {
          feed(SelectionMade{id, m_dice.randomPick()}, true);
        }
        break;
      case 2:
        if (!waits(Request::ReadBack)) {
          feed(m_dice.chance(50) ? Event{ReadBackDone{id}} : Event{ReadBackFailed{id, "x"}}, true);
        }
        break;
      case 3:
        if (!waits(Request::Clipboard)) {
          feed(m_dice.chance(50) ? Event{ClipboardOffered{id}} : Event{ClipboardFailed{id, "x"}}, true);
        }
        break;
      case 4:
        if (!waits(Request::Encode)) {
          feed(m_dice.chance(50) ? Event{EncodeDone{id}} : Event{EncodeFailed{id, "x"}}, true);
        }
        break;
      case 5:
        if (!waits(Request::File)) {
          feed(m_dice.chance(50) ? Event{FileWritten{id}} : Event{FileFailed{id, "x"}}, true);
        }
        break;
      case 6:
        if (!m_stills.contains(id)) {
          feed(StillFailed{id, "x"}, true);
        }
        break;
      case 7:
        if (!waits(Request::Countdown)) {
          feed(CountdownDone{id}, true);
        }
        break;
      case 8:
        if (!waits(Request::Page)) {
          feed(m_dice.chance(50) ? Event{PageDone{id}} : Event{PageFailed{id, "x"}}, true);
        }
        break;
      default:
        if (stillHolder(m_state.phase) != id && unpicked(m_state.phase) != id) {
          feed(Cancelled{id}, true);
        }
        break;
      }
    }

    void answerOne() {
      const auto at = m_dice.pick(static_cast<unsigned>(m_pending.size()));
      const auto [request, id] = m_pending[at];
      m_pending.erase(m_pending.begin() + static_cast<std::ptrdiff_t>(at));
      Session& session = m_sessions[id];
      const bool ok = m_dice.chance(75);
      Event reply = Cancelled{id};
      switch (request) {
      case Request::Still:
        reply = ok ? Event{StillReady{id}} : Event{StillFailed{id, "still"}};
        break;
      case Request::Overlay:
        if (ok) {
          reply = SelectionMade{
              .session = id,
              .target = m_dice.randomPick(),
              .outputs = m_dice.chance(30) ? std::optional(m_dice.randomOutputs()) : std::nullopt,
              .delay = static_cast<std::uint8_t>(m_dice.chance(30) ? 3 : 0),
          };
        }
        break;
      case Request::Countdown:
        if (ok) {
          reply = CountdownDone{id};
        }
        break;
      case Request::ReadBack:
        reply = ok ? Event{ReadBackDone{id}} : Event{ReadBackFailed{id, "read"}};
        break;
      case Request::Page:
        // The user's own Done ends a page too, with no FinishPage before it.
        reply = ok ? Event{PageDone{id}} : Event{PageFailed{id, "page"}};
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
      const bool picking = unpicked(before.phase).has_value();
      if (picking && (locked || (cancel != nullptr && unpicked(before.phase) == cancel->session))) {
        m_sessions[*unpicked(before.phase)].cancelled = true;
        ++m_coverage.cancelled;
      }
      // A reply that carries a still hands the world a live one, whoever asked.
      if (const auto* ready = std::get_if<StillReady>(&event)) {
        m_stills.insert(ready->session);
      }

      // A countdown that ran out is over without a word.
      const auto* counted = std::get_if<CountdownDone>(&event);
      const bool timed = counted != nullptr && !mustBeIgnored && unpicked(before.phase) == counted->session;
      if (timed) {
        m_countdowns.erase(counted->session);
      }

      Transition after = transition(m_state, event);
      m_state = std::move(after.state);
      // The picture goes on under the id of its new session.
      if (timed) {
        auto entry = m_sessions.extract(counted->session);
        if (!entry.empty()) {
          entry.key() = m_state.lastSession;
          m_sessions.insert(std::move(entry));
        }
      }
      if (const auto* delivery = std::get_if<Deliver>(&event)) {
        m_sessions[m_state.lastSession].outputs = delivery->outputs;
        m_coverage.deliveriesOverPick += picking ? 1 : 0;
      }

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
        // The end of a countdown starts the session of its picture.
        const SessionId acted = std::holds_alternative<CountdownDone>(event) ? m_state.lastSession : *reply;
        for (const Effect& effect : after.effects) {
          check(sessionOf(effect) == acted, "a reply acted on another session: " + what + " " + name(effect));
        }
      }
      if (reply || std::holds_alternative<Print>(event) || std::holds_alternative<Deliver>(event)) {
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
                if (const auto* print = std::get_if<Print>(&event)) {
                  once("AskStill", e.session, what);
                  m_sessions[e.session].outputs = print->outputs;
                } else {
                  once("AskStill after the timer", e.session, what);
                  check(std::holds_alternative<CountdownDone>(event), "a still nobody waits for: " + what);
                }
                m_stills.insert(e.session);
                m_pending.emplace_back(Request::Still, e.session);
              },
              [&](const StartCountdown& e) {
                once("StartCountdown", e.session, what);
                check(e.seconds > 0, "an empty countdown: " + what);
                m_countdowns.insert(e.session);
                m_pending.emplace_back(Request::Countdown, e.session);
              },
              [&](const StopCountdown& e) {
                check(m_countdowns.erase(e.session) == 1, "stopped a countdown that does not run: " + what);
                std::erase(m_pending, std::pair{Request::Countdown, e.session});
              },
              [&](const ReleaseStill& e) { m_stills.erase(e.session); },
              [&](const PrepareOverlay& e) {
                once("PrepareOverlay", e.session, what);
                m_overlays.insert(e.session);
              },
              [&](const ShowOverlay& e) {
                once("ShowOverlay", e.session, what);
                check(m_overlays.contains(e.session), "showed an overlay that is not ready: " + what);
                m_pending.emplace_back(Request::Overlay, e.session);
              },
              [&](const CloseOverlay& e) {
                check(m_overlays.erase(e.session) == 1, "closed an overlay that is not open: " + what);
                std::erase(m_pending, std::pair{Request::Overlay, e.session});
              },
              [&](const FocusOverlay& e) {
                check(m_overlays.contains(e.session), "focused an overlay that is not open: " + what);
              },
              [&](const ReadBack& e) {
                once("ReadBack", e.session, what);
                check(m_stills.contains(e.session), "read back of a released still: " + what);
                m_sessions[e.session].outputs = e.outputs;
                m_pending.emplace_back(Request::ReadBack, e.session);
              },
              [&](const StartPage& e) {
                once("StartPage", e.session, what);
                check(!m_stills.contains(e.session), "a page starts while its still is held: " + what);
                m_sessions[e.session].outputs = e.outputs;
                m_pages.insert(e.session);
                m_pending.emplace_back(Request::Page, e.session);
              },
              [&](const FinishPage& e) {
                check(m_pages.contains(e.session), "finished a page that does not grow: " + what);
              },
              [&](const StopPage& e) {
                check(m_pages.erase(e.session) == 1, "stopped a page that does not grow: " + what);
                std::erase(m_pending, std::pair{Request::Page, e.session});
              },
              [&](const OfferClipboard& e) {
                once("OfferClipboard", e.session, what);
                check(m_sessions[e.session].outputs.clipboard, "offered without being asked to: " + what);
                check(e.session > m_newestOffer, "an older picture took the clipboard back: " + what);
                m_newestOffer = e.session;
                m_sessions[e.session].offered = true;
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
              [&](const OpenEditor& e) {
                once("OpenEditor", e.session, what);
                check(m_sessions[e.session].outputs.editor, "an editor that was not asked for: " + what);
                m_sessions[e.session].edited = true;
              },
              [&](const Publish& e) {
                once("Publish", e.session, what);
                check(m_sessions[e.session].encoded, "published without a picture: " + what);
              },
              [&](const WriteFile& e) {
                once("WriteFile", e.session, what);
                const Session& session = m_sessions[e.session];
                check(session.encoded && session.outputs.file, "write without a picture or without a file: " + what);
                m_pending.emplace_back(Request::File, e.session);
              },
              [&](const Saved& e) {
                once("Saved", e.session, what);
                check(m_sessions[e.session].written, "saved without a file: " + what);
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
      if (const auto* stilling = std::get_if<Stilling>(&m_state.phase);
          stilling != nullptr && std::holds_alternative<PickMode>(stilling->kind)) {
        overlay.insert(stilling->session);
      }
      check(m_overlays == overlay, "the overlay does not follow the selection: " + what);

      std::set<SessionId> countdown;
      if (const auto* counting = std::get_if<Counting>(&m_state.phase)) {
        countdown.insert(counting->session);
      }
      check(m_countdowns == countdown, "the countdown does not follow the state: " + what);

      std::set<SessionId> page;
      if (const auto* growing = std::get_if<Growing>(&m_state.phase)) {
        page.insert(growing->session);
      }
      check(m_pages == page, "the page does not follow the state: " + what);

      std::set<SessionId> still;
      if (const auto holder = stillHolder(m_state.phase)) {
        still.insert(*holder);
      }
      check(m_stills == still, "live stills differ from the one that is needed: " + what);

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
      check(std::holds_alternative<Idle>(m_state.phase), "not at rest " + what);
      check(m_state.earlier.empty(), "deliveries left " + what);
      check(m_stills.empty() && m_overlays.empty() && m_pages.empty(), "a still, an overlay or a page left " + what);
      for (const auto& [id, s] : m_sessions) {
        const std::string which = " (session " + std::to_string(id) + ")";
        check(s.messages <= 1, "more than one message" + which);
        check(!(s.cancelled && s.messages > 0), "a message after a cancel" + which);
        if (s.cancelled) {
          check(!m_offers.contains(id), "cancelled but offered" + which);
        } else if (s.messages == 1) {
          checkMessage(id, s, which);
        } else if (!s.edited) {
          ++m_coverage.delivered;
          check(s.encoded, "ended without a picture" + which);
          const bool skipped = !s.offered && m_newestOffer > id;
          m_coverage.olderSkipped += s.outputs.clipboard && skipped ? 1 : 0;
          check(
              !s.outputs.clipboard || skipped || (s.copied && m_offers.contains(id)), "the clipboard lacks it" + which
          );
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
      }
    }

    Dice m_dice;
    Coverage& m_coverage;
    int m_step = 0;
    State m_state;
    std::vector<std::pair<Request, SessionId>> m_pending;
    std::vector<Event> m_answered;
    std::set<SessionId> m_stills;
    std::set<SessionId> m_overlays;
    std::set<SessionId> m_countdowns;
    std::set<SessionId> m_pages;
    std::set<SessionId> m_offers;
    SessionId m_newestOffer = 0;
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
    check(coverage.failures.size() == 6, "a failure message never happened");
    check(coverage.deliveriesOverPick > 0 && coverage.earlierDeliveries > 0, "a parallel session never happened");
    check(coverage.olderSkipped > 0, "a newer picture never kept the clipboard");
    check(coverage.cancelled > 0 && coverage.delivered > 0, "an outcome never happened");
  }

  // ---- owner -----------------------------------------------------------------------------------------------------

  // One job that the owner was given, and what the ports saw of it.
  struct Job {
    Outputs outputs{.clipboard = false, .file = false};
    int reports = 0;
    bool delivered = false;
    bool edited = false;
    bool told = false;
    bool written = false;
    bool filled = false;
    // It came while another picture was picked or read, and the screen locked before its turn.
    bool waited = false;
    bool locked = false;
    SessionId session = 0;
  };

  class OwnerWorld : private capture::StillPort,
                     private capture::PagePort,
                     private capture::OverlayPort,
                     private capture::ClipboardPort,
                     private capture::EncodePort,
                     private capture::FilePort,
                     private capture::CaptureShell {
  public:
    explicit OwnerWorld(unsigned seed) : m_dice(seed) {
      m_owner = std::make_unique<capture::CaptureSession>(capture::CapturePorts{
          .still = *this,
          .page = *this,
          .overlay = *this,
          .clipboard = *this,
          .encoder = *this,
          .files = *this,
          .shell = *this,
      });
    }

    ~OwnerWorld() override { m_owner.reset(); }
    OwnerWorld(const OwnerWorld&) = delete;
    OwnerWorld& operator=(const OwnerWorld&) = delete;

    void run(int steps) {
      for (int step = 0; step < steps && g_failures == 0; ++step) {
        randomStep();
        checkInvariants();
      }
      // Some runs end with the owner gone while replies are still on their way.
      if (m_dice.chance(20)) {
        abandon();
        return;
      }
      while (!m_pending.empty() && g_failures == 0) {
        answerOne();
        checkInvariants();
      }
      if (g_failures == 0) {
        checkEnd();
      }
    }

    [[nodiscard]] int dropped() const { return m_dropped; }
    [[nodiscard]] int waited() const { return m_waited; }
    [[nodiscard]] int abandoned() const { return m_abandoned; }

  private:
    using StillDone = std::function<void(std::optional<capture::StillFailure>)>;

    // `take` numbers the stills: a timer takes a second one for the same job.
    class FakeStill final : public capture::HeldStill {
    public:
      FakeStill(OwnerWorld& world, int take, int serial) : m_world(world), m_take(take), m_serial(serial) {}
      ~FakeStill() override { m_world.released(m_take); }
      void read(const Target& target, bool /*pointer*/, bool /*toggle*/, std::function<void(Pictures)> done) override {
        m_world.read(m_take, m_serial, std::holds_alternative<EachScreenTarget>(target), std::move(done));
      }
      void addOverlay(wl_surface* /*surface*/) override {}

    private:
      OwnerWorld& m_world;
      int m_take;
      int m_serial;
    };

    struct Pending {
      Request request;
      int serial;
      std::function<void()> answer;
      // The still or the page that the request belongs to, for those that end with it.
      int take = 0;
    };

    class FakePage final : public capture::GrowingPage {
    public:
      FakePage(OwnerWorld& world, int grown) : m_world(world), m_grown(grown) {}
      ~FakePage() override { m_world.stopped(m_grown); }
      void finish() override {}

    private:
      OwnerWorld& m_world;
      int m_grown;
    };

    static capture::Picture pictureOf(int serial, std::string output) {
      return {
          .output = std::move(output),
          .image = {.image = {.width = serial, .height = 1, .yInvert = false, .rgba = {}}, .alternative = {}},
      };
    }

    capture::CaptureJob newJob(Outputs outputs) {
      const int serial = ++m_serial;
      m_jobs[serial].outputs = outputs;
      return {
          .outputs = outputs,
          .pointer = m_dice.chance(50),
          .settings = std::make_shared<const capture::CaptureSettings>(capture::CaptureSettings{serial}),
          .path = std::nullopt,
          .done = [this, serial](bool delivered) {
            ++m_jobs[serial].reports;
            m_jobs[serial].delivered = delivered;
          },
      };
    }

    void randomStep() {
      const unsigned roll = m_dice.pick(100);
      if (roll < 50 && !m_pending.empty()) {
        answerOne();
      } else if (roll < 68) {
        const SessionId last = m_owner->state().lastSession;
        capture::CaptureJob job = newJob(m_dice.randomOutputs());
        const int serial = job.settings->serial;
        const PrintKind kind = m_dice.randomKind();
        m_owner->print(kind, std::move(job));
        if (m_owner->state().lastSession == last && m_jobs[serial].reports == 0) {
          ++m_waited;
          m_jobs[serial].waited = true;
          check(std::holds_alternative<Target>(kind), "a print that wants a pick waits");
        } else if (m_owner->state().lastSession == last) {
          ++m_dropped;
          check(!m_jobs[serial].delivered, "a print that started nothing is reported as delivered");
          m_jobs.erase(serial);
        }
      } else if (roll < 74) {
        Outputs outputs = m_dice.randomOutputs();
        outputs.editor = false;
        capture::CaptureJob job = newJob(outputs);
        const int serial = job.settings->serial;
        // The editor's picture comes with its file name.
        if (outputs.file) {
          job.path = std::filesystem::path("/shots") / std::to_string(serial);
        }
        m_owner->deliver(pictureOf(serial, {}).image.image, std::move(job));
      } else if (roll < 77) {
        lockWaiting();
        m_owner->screenLocked();
        check(std::ranges::none_of(m_jobs, [](const auto& job) { return waits(job.second); }), "a print waits over a lock");
      } else if (roll < 80) {
        if (const auto holder = unpicked(m_owner->state().phase)) {
          m_owner->cancelled(*holder);
        } else if (const auto reading = stillHolder(m_owner->state().phase)) {
          m_owner->cancelled(*reading);
        }
      } else if (roll < 84) {
        // The compositor gives up on a still, also one that it had already handed over.
        if (!m_stills.empty()) {
          const StillDone done = m_stills.begin()->second;
          const capture::StillFailure failure{
              .locked = m_dice.chance(20), .screenRemoved = m_dice.chance(20), .reason = "compositor"
          };
          if (failure.locked) {
            lockWaiting();
          }
          done(failure);
        }
      } else {
        repeat();
      }
    }

    static bool waits(const Job& job) { return job.waited && job.session == 0 && job.reports == 0; }

    void lockWaiting() {
      for (auto& [serial, job] : m_jobs) {
        job.locked = job.locked || waits(job);
      }
    }

    // An answer that was already given comes again.
    void repeat() {
      if (!m_answered.empty()) {
        m_answered[m_dice.pick(static_cast<unsigned>(m_answered.size()))]();
      }
      if (m_dice.chance(30)) {
        const SessionId id = m_dice.pick(static_cast<unsigned>(m_owner->state().lastSession) + 4);
        if (stillHolder(m_owner->state().phase) != id && unpicked(m_owner->state().phase) != id) {
          m_owner->cancelled(id);
          m_owner->selected(id, m_dice.randomTarget());
          m_owner->countedDown(id);
        }
      }
    }

    void answerOne() {
      const auto at = m_dice.pick(static_cast<unsigned>(m_pending.size()));
      const std::function<void()> answer = std::move(m_pending[at].answer);
      m_pending.erase(m_pending.begin() + static_cast<std::ptrdiff_t>(at));
      answer();
    }

    void abandon() {
      std::vector<std::function<void()>> late = m_answered;
      for (const Pending& pending : m_pending) {
        // A still's own callbacks end with it, and a page's with the page.
        if (pending.request != Request::Still
            && pending.request != Request::ReadBack
            && pending.request != Request::Page) {
          late.push_back(pending.answer);
        }
      }
      m_abandoned += late.empty() ? 0 : 1;
      m_owner.reset();
      check(
          m_stills.empty() && m_overlays.empty() && m_countdowns.empty() && m_pages.empty(),
          "a still, an overlay, a countdown or a page outlived the owner"
      );
      m_gone = true;
      for (const auto& answer : late) {
        answer();
      }
    }

    void alive(const char* port) { check(!m_gone, std::string("a port was called without an owner: ") + port); }

    // capture::StillPort
    std::unique_ptr<capture::HeldStill> take(bool /*pointer*/, bool /*toggle*/, StillDone done) override {
      alive("take");
      check(m_clearedForStill, "a still is taken before the screens are cleared for it");
      const SessionId session = std::get<Stilling>(m_owner->state().phase).session;
      const int serial = m_owner->job(session)->settings->serial;
      m_jobs[serial].session = session;
      const int take = ++m_takes;
      m_stills[take] = done;
      m_pending.push_back({Request::Still, serial,
                           [this, take, done] {
                             const bool ok = m_dice.chance(80);
                             const auto answer = [this, take, done, ok] {
                               if (m_stills.contains(take)) {
                                 done(ok ? std::nullopt : std::optional(capture::StillFailure{.reason = "still"}));
                               }
                             };
                             answer();
                             m_answered.push_back(answer);
                           },
                           take});
      return std::make_unique<FakeStill>(*this, take, serial);
    }

    void released(int take) {
      m_stills.erase(take);
      std::erase_if(m_pending, [take](const Pending& p) {
        return p.take == take && (p.request == Request::Still || p.request == Request::ReadBack);
      });
    }

    void read(int take, int serial, bool each, std::function<void(capture::HeldStill::Pictures)> done) {
      m_pending.push_back({Request::ReadBack, serial,
                           [this, serial, each, done] {
                             capture::HeldStill::Pictures pictures = std::unexpected(std::string("read"));
                             if (m_dice.chance(80)) {
                               pictures = std::vector{pictureOf(serial, each ? "DP-1" : "")};
                             }
                             done(std::move(pictures));
                           },
                           take});
    }

    // capture::PagePort
    std::unique_ptr<capture::GrowingPage>
    grow(const PageTarget& /*target*/, std::function<void(capture::PageResult)> done) override {
      alive("grow");
      check(m_clearedForStill, "a page grows before the screens are cleared for it");
      const SessionId session = std::get<Growing>(m_owner->state().phase).session;
      const int serial = m_owner->job(session)->settings->serial;
      m_jobs[serial].session = session;
      const int grown = ++m_takes;
      m_pages.insert(grown);
      m_pending.push_back(
          {Request::Page, serial,
           [this, serial, grown, done] {
             capture::PageResult page = std::unexpected(capture::PageFailure{.reason = "page"});
             if (m_dice.chance(75)) {
               page = pictureOf(serial, {});
             } else if (m_dice.chance(30)) {
               page = std::unexpected(capture::PageFailure{.screenRemoved = true});
             } else if (m_dice.chance(30)) {
               page = std::unexpected(capture::PageFailure{.cancelled = true});
             }
             const auto answer = [this, grown, done, page] {
               if (m_pages.contains(grown)) {
                 done(page);
               }
             };
             answer();
             m_answered.push_back(answer);
           },
           grown}
      );
      return std::make_unique<FakePage>(*this, grown);
    }

    void stopped(int grown) {
      m_pages.erase(grown);
      std::erase_if(m_pending, [grown](const Pending& p) { return p.take == grown && p.request == Request::Page; });
    }

    void countDown(SessionId session, std::uint8_t /*seconds*/) override {
      alive("countDown");
      m_countdowns.insert(session);
      m_pending.push_back({Request::Countdown, 0, [this, session] {
                             const bool done = m_dice.chance(80);
                             const auto answer = [this, session, done] {
                               if (m_gone) {
                                 return;
                               }
                               if (const auto* counting = std::get_if<Counting>(&m_owner->state().phase);
                                   counting != nullptr && counting->session == session) {
                                 // A countdown that is cancelled is stopped by the owner.
                                 if (done) {
                                   m_countdowns.erase(session);
                                   // The picture after the timer is a new session with the same job.
                                   for (auto& [serial, job] : m_jobs) {
                                     if (job.session == session) {
                                       job.session = m_owner->state().lastSession + 1;
                                     }
                                   }
                                   m_owner->countedDown(session);
                                 } else {
                                   m_owner->cancelled(session);
                                 }
                               }
                             };
                             answer();
                             m_answered.push_back(answer);
                           }});
    }

    void stopCountdown(SessionId session) override {
      check(m_countdowns.erase(session) == 1, "stopped a countdown that does not run");
    }

    // capture::OverlayPort
    void prepare(SessionId session, PickMode /*mode*/) override {
      alive("prepare");
      m_overlays.insert(session);
    }

    void show(SessionId session, capture::HeldStill& /*still*/) override {
      alive("show");
      check(m_overlays.contains(session), "showed an overlay that is not ready");
      m_pending.push_back({Request::Overlay, 0, [this, session] {
                             const bool picked = m_dice.chance(80);
                             const Target target = m_dice.randomTarget();
                             const std::optional<Outputs> outputs =
                                 m_dice.chance(30) ? std::optional(m_dice.randomOutputs()) : std::nullopt;
                             const auto delay = static_cast<std::uint8_t>(m_dice.chance(30) ? 3 : 0);
                             const auto answer = [this, session, picked, target, outputs, delay] {
                               if (m_gone) {
                                 return;
                               }
                               if (picked) {
                                 m_owner->selected(session, target, outputs, delay);
                               } else {
                                 m_owner->cancelled(session);
                               }
                             };
                             answer();
                             m_answered.push_back(answer);
                           }});
    }

    void close(SessionId session) override {
      check(m_overlays.erase(session) == 1, "closed an overlay that is not open");
    }

    void focus(SessionId session) override { check(m_overlays.contains(session), "focused a closed overlay"); }

    // capture::ClipboardPort
    std::expected<void, std::string> offer(SessionId session) override {
      alive("offer");
      check(session > m_newestOffer, "an older picture took the clipboard back");
      m_newestOffer = session;
      if (m_dice.chance(15)) {
        return std::unexpected("clipboard");
      }
      m_selection = session;
      m_content = 0;
      return {};
    }

    void fill(SessionId session, std::shared_ptr<const std::vector<std::uint8_t>> png) override {
      alive("fill");
      // The offer of an older picture is over once a newer one is made.
      if (m_selection != session) {
        return;
      }
      check(png != nullptr && png->size() == 1, "nothing to paste");
      m_content = png != nullptr && !png->empty() ? png->front() : 0;
      for (auto& [serial, job] : m_jobs) {
        if (job.session == session) {
          check(m_content == static_cast<std::uint8_t>(serial), "the clipboard has another picture's pixels");
          job.filled = true;
        }
      }
    }

    void end(SessionId session) override {
      alive("end");
      if (m_selection == session) {
        m_selection = 0;
      }
    }

    // capture::EncodePort
    void encode(
        std::shared_ptr<const ScreencopyImage> image, const capture::CaptureJob& job,
        std::function<void(capture::EncodedPicture)> done
    ) override {
      alive("encode");
      const int serial = job.settings->serial;
      check(image != nullptr && image->width == serial, "another job's picture is encoded");
      m_jobs[serial].session = m_jobs[serial].session != 0 ? m_jobs[serial].session : m_owner->state().lastSession;
      m_jobs[serial].outputs = job.outputs;
      const Outputs outputs = job.outputs;
      m_pending.push_back(
          {Request::Encode, serial, [this, serial, outputs, done] {
             capture::EncodedPicture encoded;
             if (m_dice.chance(85)) {
               if (outputs.clipboard) {
                 encoded.png = std::make_shared<const std::vector<std::uint8_t>>(1, static_cast<std::uint8_t>(serial));
               }
               encoded.file = outputs.file ? std::to_string(serial) : std::string();
             } else {
               encoded.error = "encode";
             }
             const auto answer = [done, encoded] { done(encoded); };
             answer();
             m_answered.push_back(answer);
           }}
      );
    }

    // capture::FilePort
    void write(const std::filesystem::path& path, std::string bytes, std::function<void(bool ok)> done) override {
      alive("write");
      const int serial = std::stoi(path.filename().string());
      check(bytes == std::to_string(serial), "another picture's bytes in the file");
      check(m_paths.insert(path).second, "a file is written twice");
      check(m_owner->reserves(path), "the file's name is free while it is written");
      m_pending.push_back({Request::File, serial, [this, serial, done] {
                             const bool ok = m_dice.chance(80);
                             m_jobs[serial].written = ok;
                             const auto answer = [done, ok] { done(ok); };
                             answer();
                             m_answered.push_back(answer);
                           }});
    }

    // capture::CaptureShell
    std::optional<std::filesystem::path> filePath(const capture::CaptureJob& job, const Target& /*target*/) override {
      alive("filePath");
      if (!job.outputs.file) {
        return std::nullopt;
      }
      return std::filesystem::path("/shots") / std::to_string(job.settings->serial);
    }
    void shutter(const Target& /*target*/) override { alive("shutter"); }
    void pipe(const capture::CaptureJob& /*job*/, std::shared_ptr<const std::vector<std::uint8_t>> /*png*/) override {
      alive("pipe");
    }
    void saved(SessionId /*session*/, const capture::CaptureJob& job, const std::filesystem::path& path) override {
      alive("saved");
      check(job.path == path, "saved with another job's path");
      check(m_jobs[std::stoi(path.filename().string())].written, "saved without a file");
    }
    void stillAhead() override {
      alive("stillAhead");
      m_clearedForStill = true;
    }
    void stillOver() override {
      alive("stillOver");
      check(m_stills.empty() && m_pages.empty(), "the screens are given back while a still or a page is held");
      m_clearedForStill = false;
    }
    void failed(SessionId session, Failure /*failure*/, const std::string& /*reason*/) override {
      alive("failed");
      for (auto& [serial, job] : m_jobs) {
        if (job.session == session) {
          check(!job.told, "two messages for one picture");
          job.told = true;
        }
      }
    }
    void edit(std::vector<capture::Picture> pictures, capture::CaptureJob job) override {
      alive("edit");
      const int serial = job.settings->serial;
      check(job.outputs.editor, "an editor that was not asked for");
      check(!pictures.empty() && pictures.front().image.image.width == serial, "the editor got another picture");
      m_jobs[serial].edited = true;
    }

    void checkInvariants() {
      const State& state = m_owner->state();
      std::set<SessionId> overlay;
      if (const auto* selecting = std::get_if<Selecting>(&state.phase)) {
        overlay.insert(selecting->session);
      }
      if (const auto* stilling = std::get_if<Stilling>(&state.phase);
          stilling != nullptr && std::holds_alternative<PickMode>(stilling->kind)) {
        overlay.insert(stilling->session);
      }
      check(m_overlays == overlay, "the overlay does not follow the selection");
      std::set<SessionId> countdown;
      if (const auto* counting = std::get_if<Counting>(&state.phase)) {
        countdown.insert(counting->session);
      }
      check(m_countdowns == countdown, "the countdown does not follow the state");
      check(m_stills.size() == (stillHolder(state.phase) ? 1U : 0U), "live stills differ from the one that is needed");
      check(
          m_pages.size() == (std::holds_alternative<Growing>(state.phase) ? 1U : 0U),
          "live pages differ from the one that grows"
      );
      check(
          m_clearedForStill == (!m_stills.empty() || !m_pages.empty()),
          "the screens stay cleared without a still or a page, or one has them uncleared"
      );
      for (const auto& [serial, job] : m_jobs) {
        check(job.reports <= 1, "a job is reported twice");
      }
    }

    void checkEnd() {
      const State& state = m_owner->state();
      // A selection or a still that nothing answers stays until the user ends it.
      while (const auto holder = stillHolder(state.phase)) {
        m_owner->cancelled(*holder);
        checkInvariants();
        // The next print that waited has its turn.
        while (!m_pending.empty() && g_failures == 0) {
          answerOne();
          checkInvariants();
        }
        if (g_failures != 0) {
          return;
        }
      }
      check(std::holds_alternative<Idle>(m_owner->state().phase), "not at rest at the end");
      check(m_stills.empty() && m_overlays.empty() && m_pages.empty(), "a still, an overlay or a page left");
      check(m_selection == 0 || m_content != 0, "the clipboard is offered and never filled");
      for (const auto& [serial, job] : m_jobs) {
        const std::string which = " (job " + std::to_string(serial) + ")";
        check(job.reports == (job.edited ? 0 : 1), "wrong number of reports" + which);
        check(!job.waited || job.session != 0 || job.locked, "a print that waited never had its turn" + which);
        check(!job.written || job.delivered, "a written file is not reported as delivered" + which);
        check(!job.filled || job.delivered, "a filled clipboard is not reported as delivered" + which);
        const bool superseded = job.outputs.clipboard && m_newestOffer > job.session;
        const bool nowhere = !job.outputs.clipboard && !job.outputs.file;
        check(
            !job.delivered || job.written || job.filled || superseded || nowhere,
            "delivered without a place that has the picture" + which
        );
      }
    }

    Dice m_dice;
    std::unique_ptr<capture::CaptureSession> m_owner;
    bool m_gone = false;
    int m_serial = 0;
    std::map<int, Job> m_jobs;
    std::map<int, StillDone> m_stills;
    int m_takes = 0;
    bool m_clearedForStill = false;
    std::set<SessionId> m_overlays;
    std::set<SessionId> m_countdowns;
    // The live pages, by the number of the call that made each.
    std::set<int> m_pages;
    std::set<std::filesystem::path> m_paths;
    std::vector<Pending> m_pending;
    std::vector<std::function<void()>> m_answered;
    SessionId m_newestOffer = 0;
    // The session whose offer the clipboard is, and what a paste gets from it.
    SessionId m_selection = 0;
    std::uint8_t m_content = 0;
    int m_dropped = 0;
    int m_waited = 0;
    int m_abandoned = 0;
  };

  void testOwner() {
    int dropped = 0;
    int waited = 0;
    int abandoned = 0;
    for (unsigned seed = 1; seed <= 3000 && g_failures == 0; ++seed) {
      g_where = "owner seed " + std::to_string(seed);
      OwnerWorld world(seed);
      world.run(120);
      dropped += world.dropped();
      waited += world.waited();
      abandoned += world.abandoned();
      if (g_failures != 0) {
        std::println(stderr, "owner failed with seed {}", seed);
      }
    }
    g_where = "owner coverage";
    check(g_failures != 0 || (dropped > 0 && waited > 0 && abandoned > 0), "a path never happened");
  }

} // namespace

int main() {
  // The model first: it stops at its first failing seed, whatever the fixed cases say.
  testModel();
  testTable();
  testOtherSessions();
  testDeliveryMessages();
  testReadBack();
  testTimer();
  testPage();
  testClipboardOrder();
  testOwner();
  if (g_failures != 0) {
    std::println(stderr, "{} failures", g_failures);
  }
  return g_failures == 0 ? 0 : 1;
}
