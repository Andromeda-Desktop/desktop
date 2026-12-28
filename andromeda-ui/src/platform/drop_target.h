#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class Surface;

enum DropAction : std::uint32_t { DropNone = 0, DropCopy = 1, DropMove = 2, DropAsk = 4 };

// One offer lifecycle. The unowned watchdog may cancel only before the target starts irreversible work.
class DropReceiptState {
public:
  bool take() {
    if (m_phase != Phase::Waiting) return false;
    m_phase = Phase::Owned;
    return true;
  }
  [[nodiscard]] bool canExpire() const { return m_phase == Phase::Waiting; }
  bool finish(bool accepted) {
    if (m_phase == Phase::Settled || (accepted && m_phase != Phase::Owned)) return false;
    m_phase = Phase::Settled;
    return true;
  }

private:
  enum class Phase { Waiting, Owned, Settled };
  Phase m_phase = Phase::Waiting;
};

struct DropReceipt {
  std::function<bool()> acquire;
  std::function<void(bool)> finish;
  // Inspect/preflight as needed, then call take just before dispatching a mutation.
  // A failed take is a cancellation: the receiver must not act.
  [[nodiscard]] bool take() const { return !acquire || acquire(); }
  void operator()(bool accepted) const { if (finish) finish(accepted); }
};

// Where a drag is over a surface, and what it carries.
struct DragPoint {
  float x = 0.0F;
  float y = 0.0F;
  const std::vector<std::string>& mimes;
};

// A surface that takes drops from other apps.
struct DropTarget {
  using Done = DropReceipt;
  // Pointer entered with these types; return false to refuse every drop on this surface.
  std::function<bool(const std::vector<std::string>& mimes)> enter;
  // Surface-local position; returns the DropAction a drop here would take (DropNone = not here).
  std::function<std::uint32_t(float x, float y)> motion;
  std::function<void()> leave;
  // The bytes arrive on the main thread. Claim the offer before work, settle with its actual result.
  std::function<void(float x, float y, std::uint32_t action, const std::string& mime, std::string data, Done done)> drop;
  // Every drag above the surface, also one it cannot take; null when the drag left or dropped. Wayland only.
  std::function<void(const DragPoint* at)> over = {};
};

// A drag this app starts from a pointer press, offered to every drop target (its own surfaces too).
struct DragOffer {
  std::vector<std::string> mimeTypes;
  std::function<std::string(const std::string& mime)> data; // bytes for one offered type
  // Used instead of data when set: the bytes come later through reply; a reply never called gives the target none.
  std::function<void(const std::string& mime, std::function<void(const std::string&)> reply)> dataLater;
  // With dataLater and a file URI list: the file's name. macOS promises a named file before its bytes exist.
  std::string fileName;
  std::uint32_t actions = DropCopy | DropMove;
  Surface* icon = nullptr; // the drag image (Display::createDragIcon), its top left at the pointer; the caller owns it
  // The action the target took and whether it dropped; called once.
  std::function<void(std::uint32_t action, bool dropped)> finished;
};
