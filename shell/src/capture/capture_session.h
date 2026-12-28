#pragma once

#include "compositors/screencopy_capture.h"

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

// What a screenshot is doing. transition() is pure: the caller feeds it events and carries out the effects that it
// returns.
namespace capture_session {

  using SessionId = std::uint64_t;

  struct AreaTarget {
    LogicalRect rect;
    bool operator==(const AreaTarget& other) const {
      return rect.x == other.rect.x && rect.y == other.rect.y && rect.width == other.rect.width
          && rect.height == other.rect.height;
    }
  };
  // A window of the still, by its ext_foreign_toplevel_handle_v1 identifier: known before the still is.
  struct WindowTarget {
    std::string identifier;
    bool operator==(const WindowTarget&) const = default;
  };
  struct ScreenTarget {
    std::string output;
    bool operator==(const ScreenTarget&) const = default;
  };
  // Every screen, joined into one picture.
  struct AllScreensTarget {
    bool operator==(const AllScreensTarget&) const = default;
  };
  // Every screen as a picture of its own, for the mark-up editor over the screens.
  struct EachScreenTarget {
    bool operator==(const EachScreenTarget&) const = default;
  };
  // The area of one screen whose page grows into one picture while it is scrolled; in global logical coordinates.
  struct PageTarget {
    std::string output;
    LogicalRect rect;
    bool operator==(const PageTarget& other) const {
      return output == other.output && AreaTarget{rect} == AreaTarget{other.rect};
    }
  };
  using Target = std::variant<AreaTarget, WindowTarget, ScreenTarget, AllScreensTarget, EachScreenTarget, PageTarget>;

  // The overlay's capture bar, or one kind of pick without it.
  enum class PickMode : std::uint8_t { Bar, Area, Screen, Text };
  // A Print opens the overlay to pick, or takes a target that needs no pick.
  using PrintKind = std::variant<PickMode, Target>;

  // Where the picture goes; with neither, the session ends with the encode. With `editor` the picture goes to the
  // mark-up editor instead, which delivers its own result.
  struct Outputs {
    bool clipboard;
    bool file;
    bool editor = false;
    bool operator==(const Outputs&) const = default;
  };

  // Events: what the user or the system does.
  struct Print {
    PrintKind kind;
    Outputs outputs;
  };
  struct ScreenRemoved {};
  struct ScreenLocked {};
  // A picture that is already in memory, the editor's: a delivery of its own, whatever else runs.
  struct Deliver {
    Outputs outputs;
  };

  // Events: replies, each with the session that it belongs to.
  struct StillReady {
    SessionId session;
  };
  struct StillFailed {
    SessionId session;
    std::string reason;
  };
  struct SelectionMade {
    SessionId session;
    Target target;
    // Set when the choice also says where the picture goes; else the Print's outputs stay.
    std::optional<Outputs> outputs = std::nullopt;
    // Seconds that the screens move on before the picture is taken.
    std::uint8_t delay = 0;
  };
  struct CountdownDone {
    SessionId session;
  };
  struct Cancelled {
    SessionId session;
  };
  struct ReadBackDone {
    SessionId session;
  };
  struct ReadBackFailed {
    SessionId session;
    std::string reason;
  };
  struct PageDone {
    SessionId session;
  };
  struct PageFailed {
    SessionId session;
    std::string reason;
  };
  struct ClipboardOffered {
    SessionId session;
  };
  struct ClipboardFailed {
    SessionId session;
    std::string reason;
  };
  struct EncodeDone {
    SessionId session;
  };
  struct EncodeFailed {
    SessionId session;
    std::string reason;
  };
  struct FileWritten {
    SessionId session;
  };
  // The folder or the file.
  struct FileFailed {
    SessionId session;
    std::string reason;
  };

  using Event = std::variant<
      Print, ScreenRemoved, ScreenLocked, Deliver, StillReady, StillFailed, SelectionMade, Cancelled, CountdownDone,
      ReadBackDone, ReadBackFailed, PageDone, PageFailed, ClipboardOffered, ClipboardFailed, EncodeDone, EncodeFailed,
      FileWritten, FileFailed>;

  // Effects: what the caller does.
  struct AskStill {
    SessionId session;
  };
  // Releasing a still that is already gone does nothing.
  struct ReleaseStill {
    SessionId session;
  };
  // Gets the overlay ready, unseen, while the still is on its way.
  struct PrepareOverlay {
    SessionId session;
    PickMode mode;
  };
  struct ShowOverlay {
    SessionId session;
  };
  struct CloseOverlay {
    SessionId session;
  };
  struct FocusOverlay {
    SessionId session;
  };
  struct StartCountdown {
    SessionId session;
    std::uint8_t seconds;
  };
  struct StopCountdown {
    SessionId session;
  };
  struct ReadBack {
    SessionId session;
    Target target;
    // Where this picture goes, as the choice left it.
    Outputs outputs;
  };
  struct StartPage {
    SessionId session;
    PageTarget target;
    Outputs outputs;
  };
  // The page takes what is on the screen now and answers with PageDone.
  struct FinishPage {
    SessionId session;
  };
  // Releasing a page that is already gone does nothing.
  struct StopPage {
    SessionId session;
  };
  struct OfferClipboard {
    SessionId session;
  };
  struct EndOffer {
    SessionId session;
  };
  struct StartEncode {
    SessionId session;
  };
  struct OpenEditor {
    SessionId session;
  };
  // The encoded picture goes to its offer and to the user's command.
  struct Publish {
    SessionId session;
  };
  struct Saved {
    SessionId session;
  };
  struct WriteFile {
    SessionId session;
  };

  enum class Failure : std::uint8_t {
    Capture,
    ScreenRemoved,
    Encode,
    NotCopied,
    // The clipboard has the picture; no file has it.
    NotSaved,
    // Neither the clipboard nor a file has the picture.
    NotDelivered,
  };
  struct TellUser {
    SessionId session;
    Failure failure;
    std::string reason;
  };

  using Effect = std::variant<
      AskStill, ReleaseStill, PrepareOverlay, ShowOverlay, CloseOverlay, FocusOverlay, StartCountdown, StopCountdown,
      ReadBack, StartPage, FinishPage, StopPage, OfferClipboard, EndOffer, StartEncode, OpenEditor, Publish, WriteFile,
      Saved, TellUser>;

  // States.
  struct Idle {
    bool operator==(const Idle&) const = default;
  };
  struct Stilling {
    SessionId session;
    PrintKind kind;
    Outputs outputs;
    bool operator==(const Stilling&) const = default;
  };
  struct Selecting {
    SessionId session;
    Outputs outputs;
    bool operator==(const Selecting&) const = default;
  };
  // Picked, waiting for the timer; no still is held.
  struct Counting {
    SessionId session;
    Target target;
    Outputs outputs;
    bool operator==(const Counting&) const = default;
  };
  struct Reading {
    SessionId session;
    Outputs outputs;
    bool operator==(const Reading&) const = default;
  };
  // The user scrolls the chosen area and its page grows; no still is held.
  struct Growing {
    SessionId session;
    Outputs outputs;
    bool operator==(const Growing&) const = default;
  };

  struct CopyNotWanted {
    bool operator==(const CopyNotWanted&) const = default;
  };
  struct Offering {
    bool operator==(const Offering&) const = default;
  };
  struct Offered {
    bool operator==(const Offered&) const = default;
  };
  struct CopyFailed {
    std::string reason;
    bool operator==(const CopyFailed&) const = default;
  };
  using CopyLeg = std::variant<CopyNotWanted, Offering, Offered, CopyFailed>;

  struct Encoding {
    bool toFile;
    bool operator==(const Encoding&) const = default;
  };
  struct Writing {
    bool operator==(const Writing&) const = default;
  };
  // Encoded, and written when a file is wanted.
  struct FileDone {
    bool operator==(const FileDone&) const = default;
  };
  struct WriteFailed {
    std::string reason;
    bool operator==(const WriteFailed&) const = default;
  };
  using FileLeg = std::variant<Encoding, Writing, FileDone, WriteFailed>;

  struct Delivery {
    SessionId session;
    CopyLeg copy;
    FileLeg file;
    bool operator==(const Delivery&) const = default;
  };
  struct Delivering {
    Delivery delivery;
    bool operator==(const Delivering&) const = default;
  };

  using Phase = std::variant<Idle, Stilling, Selecting, Counting, Reading, Growing, Delivering>;

  struct State {
    Phase phase;
    // Deliveries that go on after a newer session took the phase.
    std::vector<Delivery> earlier;
    SessionId lastSession = 0;
    // The newest session that offered its picture: an older one leaves the clipboard alone.
    SessionId clipboardSession = 0;
    bool operator==(const State&) const = default;
  };

  struct Transition {
    State state;
    std::vector<Effect> effects;
  };

  [[nodiscard]] Transition transition(State state, const Event& event);

} // namespace capture_session
