#pragma once

#include "shell/auth/clock_depth.h"
#include "shell/auth/clock_glass_sync.h"
#include "shell/auth/glass_group.h"
#include "shell/lockscreen/clock_shaper.h"

#include <functional>
#include <memory>
#include <vector>

class AuthColumn;
class DesktopGlassClock;
class DesktopWidget;
class Node;

// What of the lock screen stands behind things in its picture: the clock and the user's own texts, as glass that the
// compositor draws or as ink. For the lock screen and its editor.
class LockGlass {
public:
  // A text with what is cut out of it; `node` fades with the clock.
  struct Text {
    DesktopGlassClock* clock = nullptr;
    ClockDepth* depth = nullptr;
    Node* node = nullptr;
    bool operator==(const Text&) const = default;
  };

  // One of the user's widgets; `text` where it is a text.
  struct Placed {
    DesktopWidget* widget = nullptr;
    Node* node = nullptr;
    Text text;
    bool operator==(const Placed&) const = default;
  };

  LockGlass();

  // Runs when something new was cut or shaped.
  void setOnReady(std::function<void()> ready);
  // A mask that is not there yet is waited for on `files` (ClockDepth::setFileWatcher).
  void setFileWatcher(FileWatcher* files);
  // Why nothing stands in front of the clock, or that something does.
  [[nodiscard]] ClockDepth::Answer answer() const { return m_depth.answer(); }
  // For a text of this surface; it answers through setOnReady too.
  [[nodiscard]] std::unique_ptr<ClockDepth> makeDepth();
  // The masks may have changed.
  void forget();
  // A new surface may reuse the address of the last one.
  void reset() { m_glass = ClockGlassSync(&m_group); }

  // Before sync(), as they lie over each other and all over the clock. They outlive the next one, so one that goes is
  // taken out here first.
  void setPlaced(std::vector<Placed> placed);
  [[nodiscard]] std::size_t texts() const noexcept { return m_texts.size(); }
  // After the column's and the texts' layout. `clockWhole`: nothing stands in front of the clock, as while it is held.
  void sync(
      WaylandConnection& connection, WaylandSurface& surface, Renderer& renderer, AuthColumn& column,
      const ClockBackdrop& backdrop, bool clockWhole = false
  );
  // The front of the picture that is being drawn, over `mask`.
  void setLive(ClockGlassSync::LiveFront live);
  void follow(WaylandConnection& connection, WaylandSurface& surface) { m_glass.follow(connection, surface); }
  void fade(WaylandSurface& surface, const AuthColumn& column);
  // The picture is drawn blurred: nothing can be seen in front.
  void setWhole(WaylandConnection& connection, WaylandSurface& surface, AuthColumn& column, bool whole);
  // What stands in front is still being cut.
  [[nodiscard]] bool waiting() const noexcept { return m_glass.waiting() || m_inkWaits; }

private:
  void depthReady();

  std::function<void()> m_ready;
  FileWatcher* m_files = nullptr;
  ClockDepth m_depth;
  ClockShaper m_shaper;
  GlassGroup m_group;
  ClockGlassSync m_glass{&m_group};
  std::vector<Placed> m_placed;
  std::vector<Text> m_texts;
  bool m_clockWhole = false;
  bool m_blurred = false;
  bool m_inkWaits = false;
};
