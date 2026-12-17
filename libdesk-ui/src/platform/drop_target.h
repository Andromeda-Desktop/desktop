#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class Surface;

enum DropAction : std::uint32_t { DropNone = 0, DropCopy = 1, DropMove = 2, DropAsk = 4 };

// A surface that takes drops from other apps.
struct DropTarget {
  using Done = std::function<void(bool accepted)>;
  // Pointer entered with these types; return false to refuse every drop on this surface.
  std::function<bool(const std::vector<std::string>& mimes)> enter;
  // Surface-local position; returns the DropAction a drop here would take (DropNone = not here).
  std::function<std::uint32_t(float x, float y)> motion;
  std::function<void()> leave;
  // The bytes arrive on the main thread. Acknowledge only after the receiver accepts the drop.
  std::function<void(float x, float y, std::uint32_t action, const std::string& mime, std::string data, Done done)> drop;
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
