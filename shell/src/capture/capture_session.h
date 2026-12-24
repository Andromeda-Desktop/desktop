#pragma once

#include "capture/screencopy_capture.h"

#include <cstdint>
#include <string>
#include <variant>
#include <vector>

// What a screenshot or a recording is doing. transition() is pure: the caller feeds it events and carries out the
// effects that it returns.
namespace capture_session {

  using SessionId = std::uint64_t;

  struct AreaTarget {
    LogicalRect rect;
    bool operator==(const AreaTarget& other) const {
      return rect.x == other.rect.x && rect.y == other.rect.y && rect.width == other.rect.width
          && rect.height == other.rect.height;
    }
  };
  // A window of the still.
  struct WindowTarget {
    std::uint32_t window;
    bool operator==(const WindowTarget&) const = default;
  };
  struct ScreenTarget {
    std::string output;
    bool operator==(const ScreenTarget&) const = default;
  };
  struct AllScreensTarget {
    bool operator==(const AllScreensTarget&) const = default;
  };
  using Target = std::variant<AreaTarget, WindowTarget, ScreenTarget, AllScreensTarget>;

  enum class PickMode : std::uint8_t { Area, Window, Screen };
  // A Print opens the overlay to pick, or takes a target that needs no pick.
  using PrintKind = std::variant<PickMode, Target>;

  // Where the picture goes; with neither, the session ends with the encode.
  struct Outputs {
    bool clipboard;
    bool file;
    bool operator==(const Outputs&) const = default;
  };

  // Events: what the user or the system does.
  struct Print {
    PrintKind kind;
    Outputs outputs;
  };
  struct RecordStart {
    Target target;
  };
  struct RecordStop {};
  struct ScreenRemoved {};
  struct ScreenLocked {};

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
  // The recording's file is complete.
  struct RecordFinished {
    SessionId session;
  };
  struct RecordFailed {
    SessionId session;
    std::string reason;
  };

  using Event = std::variant<
      Print, RecordStart, RecordStop, ScreenRemoved, ScreenLocked, StillReady, StillFailed, SelectionMade, Cancelled,
      ReadBackDone, ReadBackFailed, ClipboardOffered, ClipboardFailed, EncodeDone, EncodeFailed, FileWritten,
      FileFailed, RecordFinished, RecordFailed>;

  // Effects: what the caller does.
  struct AskStill {
    SessionId session;
  };
  // Releasing a still that is already gone does nothing.
  struct ReleaseStill {
    SessionId session;
  };
  struct ShowOverlay {
    SessionId session;
    PickMode mode;
  };
  struct CloseOverlay {
    SessionId session;
  };
  struct FocusOverlay {
    SessionId session;
  };
  struct ReadBack {
    SessionId session;
    Target target;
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
  struct WriteFile {
    SessionId session;
  };
  struct StartRecording {
    SessionId session;
    Target target;
  };
  struct StopRecording {
    SessionId session;
  };

  enum class Failure : std::uint8_t {
    Capture,
    ScreenRemoved,
    ScreenLocked,
    Encode,
    NotCopied,
    // The clipboard has the picture; no file has it.
    NotSaved,
    // Neither the clipboard nor a file has the picture.
    NotDelivered,
    Recording,
  };
  struct TellUser {
    SessionId session;
    Failure failure;
    std::string reason;
  };

  using Effect = std::variant<
      AskStill, ReleaseStill, ShowOverlay, CloseOverlay, FocusOverlay, ReadBack, OfferClipboard, EndOffer, StartEncode,
      WriteFile, StartRecording, StopRecording, TellUser>;

  // States.
  struct Idle {
    bool operator==(const Idle&) const = default;
  };
  enum class RecorderStage : std::uint8_t { Running, Stopping };
  struct Recording {
    SessionId session;
    RecorderStage stage;
    bool operator==(const Recording&) const = default;
  };
  // What a picture session returns to when it ends. A Print while recording keeps the recording here.
  using Rest = std::variant<Idle, Recording>;

  struct Stilling {
    SessionId session;
    PrintKind kind;
    Outputs outputs;
    Rest rest;
    bool operator==(const Stilling&) const = default;
  };
  struct Selecting {
    SessionId session;
    Outputs outputs;
    Rest rest;
    bool operator==(const Selecting&) const = default;
  };
  struct Reading {
    SessionId session;
    Outputs outputs;
    Rest rest;
    bool operator==(const Reading&) const = default;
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
    Rest rest;
    bool operator==(const Delivering&) const = default;
  };

  using Phase = std::variant<Idle, Stilling, Selecting, Reading, Delivering, Recording>;

  struct State {
    Phase phase;
    // Deliveries that go on after a newer session took the phase.
    std::vector<Delivery> earlier;
    SessionId lastSession = 0;
    bool operator==(const State&) const = default;
  };

  struct Transition {
    State state;
    std::vector<Effect> effects;
  };

  [[nodiscard]] Transition transition(State state, const Event& event);

} // namespace capture_session
