#pragma once

#include "ui/controls/flex.h"
#include "ui/controls/lens_track.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <utility>
#include <vector>

// A row of tabs, the current one under the lens (rulebook 6). The owner builds the row again on every change and names
// each tab by an id, so the tabs go on from where they stand (P13): a new one grows from no width, a closed one gives its
// width to the others, and the lens travels to the current one (P1).
//
// A tab is as wide as its content, up to its own maximum. Without room for all of them the widest give way first, until
// all are as wide.
//
// Order of one rebuild: begin() empties the strip, addTab() and addChild() fill it, built() ends it.
class TabStrip final : public Flex {
public:
  void begin(float scale);
  void addTab(std::uint64_t id, std::unique_ptr<Flex> tab, bool current);
  void built();
  // The next tabs appear in place: the strip was out of sight.
  void forget();

  // Left and right edge of a tab at rest; its node may still travel there.
  [[nodiscard]] std::pair<float, float> restOf(const Node* tab) const;

  void setAnimationManager(AnimationManager* animations) override;

protected:
  void doLayout(Renderer& renderer) override;
  void doArrange(Renderer& renderer, const LayoutRect& rect) override;

private:
  struct Place {
    Node* tab = nullptr;
    float left = 0.0F; // as shown
    float right = 0.0F;
    float restLeft = 0.0F;
    float restRight = 0.0F;
    std::uint32_t leftMotion = 0;
    std::uint32_t rightMotion = 0;
    float fadeWidth = 0.0F; // a tab that comes or goes fades with its width; this is the full one
    bool closing = false;
    bool placed = false;
  };

  void fit(Renderer& renderer, float stripWidth);
  void place(Renderer& renderer);
  void showPlaces(Renderer& renderer);
  void travel(std::uint64_t id, Place& place);
  void rest(Place& place);
  void drop(Place& place);
  // The edge a tab without width stands at, beside its neighbour in the row; `atRest` takes where the neighbour ends up.
  [[nodiscard]] float seam(std::size_t index, bool atRest) const;

  std::map<std::uint64_t, Place> m_places;
  std::vector<std::uint64_t> m_row; // in order, closing tabs included
  std::vector<std::uint64_t> m_next;
  std::vector<std::pair<std::uint64_t, std::unique_ptr<Node>>> m_old;
  std::uint64_t m_current = 0;
  LensTrack m_lens;
  float m_scale = 1.0F;
  float m_top = 0.0F;
  float m_tabHeight = 0.0F;
  float m_placedWidth = 0.0F; // of the strip, at the last layout
  bool m_changed = false; // the row changed since the last layout
  bool m_step = false;    // a motion moved an edge since the last layout
};
