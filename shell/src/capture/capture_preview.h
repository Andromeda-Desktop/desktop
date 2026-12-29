#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

// State of the screenshot preview stack and pinned pictures. transition() is pure: the caller feeds it events with a
// monotonic timestamp (ms) and carries out the effects that it returns.
namespace capture_preview {

  using CardId = std::uint64_t;
  using PinId = std::uint64_t;
  using TimeMs = std::uint64_t;

  inline constexpr std::size_t kMaxCards = 5;
  // The whole stack leaves together after this time without the pointer or the keyboard on it.
  inline constexpr TimeMs kRestMs = 6000;
  inline constexpr int kPinMinVisible = 48;

  struct Size {
    int width = 0;
    int height = 0;
    bool operator==(const Size&) const = default;
  };

  struct Point {
    int x = 0;
    int y = 0;
    bool operator==(const Point&) const = default;
  };

  enum class CopyState : std::uint8_t { Off, Pending, Done, Failed };
  struct CopyStatus {
    CopyState state = CopyState::Off;
    std::string reason;
    bool operator==(const CopyStatus&) const = default;
  };

  struct FileOff {
    bool operator==(const FileOff&) const = default;
  };
  struct FilePending {
    bool operator==(const FilePending&) const = default;
  };
  struct FileSaved {
    std::string path;
    bool operator==(const FileSaved&) const = default;
  };
  struct FileFailed {
    std::string reason;
    bool operator==(const FileFailed&) const = default;
  };
  struct FileGone {
    bool operator==(const FileGone&) const = default;
  };
  using FileStatus = std::variant<FileOff, FilePending, FileSaved, FileFailed, FileGone>;

  struct Card {
    CardId id = 0;
    Size size;
    CopyStatus copy;
    FileStatus file;
    bool operator==(const Card&) const = default;
  };

  struct Resting {
    std::optional<TimeMs> deadline;
    bool operator==(const Resting&) const = default;
  };
  struct Held {
    bool pointer = false;
    bool focus = false;
    bool menu = false;
    bool operator==(const Held&) const = default;
  };
  struct Dragging {
    CardId id = 0;
    bool focus = false;
    bool operator==(const Dragging&) const = default;
  };
  // Every card leaves in one fade; `id` is the front one.
  struct Closing {
    CardId id = 0;
    // The stack's time ran out; the user closed nothing. A failure that comes during this fade ends it.
    bool automatic = false;
    bool pointer = false;
    bool focus = false;
    bool operator==(const Closing&) const = default;
  };
  using Mode = std::variant<Resting, Held, Dragging, Closing>;

  enum class PinCorner : std::uint8_t { TopLeft, TopRight, BottomRight, BottomLeft };

  struct Pin {
    PinId id = 0;
    std::string screen;
    // Top-left relative to `screen`'s logical origin.
    Point place;
    Size size;
    // The picture's own logical size; a resize keeps its shape.
    Size aspect;
    bool locked = false;
    bool hovered = false;
    bool focused = false;
    bool operator==(const Pin&) const = default;
  };

  struct State {
    // Newest first; never longer than kMaxCards.
    std::vector<Card> cards;
    Mode mode = Resting{};
    std::string screen;
    std::vector<Pin> pins;
    bool operator==(const State&) const = default;
  };

  enum class FailLeg : std::uint8_t { Copy, File };

  struct Added {
    CardId id = 0;
    // The picture's logical size.
    Size size;
    bool copyWanted = false;
    bool fileWanted = false;
    std::string screen;
    TimeMs now = 0;
  };
  struct Copied {
    CardId id = 0;
  };
  struct Saved {
    CardId id = 0;
    std::string path;
  };
  struct Failed {
    CardId id = 0;
    FailLeg leg = FailLeg::File;
    std::string reason;
  };
  struct PointerIn {};
  struct PointerOut {
    TimeMs now = 0;
  };
  // The user moves among the card's buttons with the keyboard. A click that gives the surface the keyboard is not that:
  // nothing takes the keyboard away again until another window is clicked, and the card would stay until then.
  struct FocusIn {};
  struct FocusOut {
    TimeMs now = 0;
  };
  struct MenuOpen {};
  struct MenuClose {
    TimeMs now = 0;
  };
  struct DragStarted {
    CardId id = 0;
  };
  struct DragEnded {
    CardId id = 0;
    bool dropped = false;
    TimeMs now = 0;
  };
  struct Close {
    CardId id = 0;
    TimeMs now = 0;
  };
  struct CloseFinished {
    CardId id = 0;
    TimeMs now = 0;
  };
  struct CloseAll {};
  struct Deadline {
    TimeMs now = 0;
  };
  struct Locked {};
  struct ScreenGone {
    std::string output;
    std::string focusedScreen;
    Size focusedSize;
  };
  // A screen's logical size is `size` now: its pins stay within it, locked ones too.
  struct ScreenResized {
    std::string output;
    Size size;
  };
  struct FileGoneEvent {
    CardId id = 0;
  };

  struct PinAdded {
    PinId id = 0;
    std::string screen;
    Point place;
    Size size;
    Size aspect;
    Size screenSize;
  };
  struct PinMoved {
    PinId id = 0;
    std::string screen;
    Point place;
    Size screenSize;
  };
  struct PinResized {
    PinId id = 0;
    PinCorner corner = PinCorner::BottomRight;
    Size requested;
    Size screenSize;
  };
  struct PinLockToggled {
    PinId id = 0;
  };
  struct PinHover {
    PinId id = 0;
    bool inside = false;
  };
  struct PinFocus {
    PinId id = 0;
    bool focused = false;
  };
  struct PinClosed {
    PinId id = 0;
  };

  using Event = std::variant<
      Added, Copied, Saved, Failed, PointerIn, PointerOut, FocusIn, FocusOut, MenuOpen, MenuClose, DragStarted,
      DragEnded, Close, CloseFinished, CloseAll, Deadline, Locked, ScreenGone, ScreenResized, FileGoneEvent, PinAdded,
      PinMoved, PinResized, PinLockToggled, PinHover, PinFocus, PinClosed>;

  struct SetTimer {
    TimeMs deadline = 0;
    bool operator==(const SetTimer&) const = default;
  };
  struct CancelTimer {
    bool operator==(const CancelTimer&) const = default;
  };
  struct BeginClose {
    CardId id = 0;
    bool operator==(const BeginClose&) const = default;
  };
  // The fade ends early: what is left of the stack comes back.
  struct EndClose {
    bool operator==(const EndClose&) const = default;
  };
  struct ReleaseCard {
    CardId id = 0;
    bool operator==(const ReleaseCard&) const = default;
  };
  struct DropFullPicture {
    CardId id = 0;
    bool operator==(const DropFullPicture&) const = default;
  };
  struct MoveStack {
    std::string screen;
    bool operator==(const MoveStack&) const = default;
  };
  struct ShowPin {
    PinId id = 0;
    bool operator==(const ShowPin&) const = default;
  };
  struct UpdatePin {
    PinId id = 0;
    bool operator==(const UpdatePin&) const = default;
  };
  struct ReleasePin {
    PinId id = 0;
    bool operator==(const ReleasePin&) const = default;
  };

  using Effect = std::variant<
      SetTimer, CancelTimer, BeginClose, EndClose, ReleaseCard, DropFullPicture, MoveStack, ShowPin, UpdatePin,
      ReleasePin>;

  struct Transition {
    State state;
    std::vector<Effect> effects;
  };

  [[nodiscard]] Transition transition(State state, const Event& event);

  [[nodiscard]] bool staysUntilClosed(const Card& card) noexcept;
  [[nodiscard]] bool pinBarShown(const Pin& pin) noexcept;
  [[nodiscard]] bool pinAcceptsPointer(const Pin& pin) noexcept;
  // A new pin is `width` wide and never larger than the picture's own logical size `own`; it has that size when the
  // short side would be under kPinMinVisible. Never larger than the screen.
  [[nodiscard]] Size newPinSize(int width, Size own, Size screenSize) noexcept;
  [[nodiscard]] Size fitPinSize(Size requested, Size aspect, Size screenSize) noexcept;
  [[nodiscard]] Point clampPinPlace(Point place, Size size, Size screenSize) noexcept;

} // namespace capture_preview
