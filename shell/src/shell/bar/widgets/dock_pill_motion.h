#pragma once

#include "render/animation/animation_manager.h"
#include "ui/controls/lens_track.h"
#include "ui/palette.h"

#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

class Box;
class Node;

// What moves in the dock's pill (rulebook 9.4, In the panel): the lens that travels between apps, the icons that grow
// under the pointer and move their neighbours aside as in the dock, with the lens and the pill's ends going along, the
// marks that change shape, and the places that open, close up and glide while the pill grows or shrinks around them. It
// belongs to the pill and not to its icons, so an icon that is built anew goes on where the old one was.
class DockPillMotion {
public:
  struct Place {
    std::string name;
    Node* tile = nullptr;
    Node* icon = nullptr; // null: nothing in it grows ("+N")
    Box* mark = nullptr;
    float x = 0.0F; // in the pill, at rest
  };
  // Where the lens stands in a place, and how the marks and the icons are measured.
  struct Metrics {
    float place = 0.0F; // the side of a place
    float icon = 0.0F;  // the side of an icon, in its middle
    float lensInset = 0.0F;
    float lensY = 0.0F;
    float lensHeight = 0.0F;
    float lensRadius = 0.0F;
    float markCentre = 0.0F; // y of the marks' middle
    float zoom = 1.0F;       // the icon right under the pointer; 1: icons stay as they are
    float swellRoom = 0.0F;  // how far an end of the pill may move out for icons that grow
  };
  struct Mark {
    float width = 0.0F;
    float height = 0.0F;
    float opacity = 0.0F;
    bool operator==(const Mark&) const = default;
  };

  ~DockPillMotion();

  // How far the ends of the pill are out past its rest width while icons in it are grown. Nothing beside it moves.
  struct Swell {
    float start = 0.0F;
    float end = 0.0F;
    bool operator==(const Swell&) const = default;
  };

  // `pill` holds the lens and what is on its way out; `resized` gives the pill the width and swell of this frame.
  void attach(Node& pill, AnimationManager* animations, std::function<void()> resized, std::function<void()> redraw);

  // The places after a layout, and the pill's width at rest. `still`: they stand where they are now, as while one of
  // them is dragged.
  void setPlaces(std::vector<Place> places, float width, const Metrics& metrics, bool still);
  // A place that is gone: it fades where it stood.
  void takeLeaving(std::unique_ptr<Node> tile, float x, float y);
  [[nodiscard]] bool has(std::string_view name) const;

  // The place with the lens; empty: none.
  void setActive(std::string_view name);
  // The tile of a place is moved from outside, as while it is dragged: the lens goes with it.
  void moveTile(std::string_view name, float x);
  void setMark(const std::string& name, const Mark& mark);

  // The pointer is over the places, `x` in the pill.
  void pointAt(float x);
  void pointerLeft();
  [[nodiscard]] bool pointed() const noexcept { return m_pointed; }
  void press(const std::string& name, bool down);

  [[nodiscard]] float width() const noexcept { return m_width; }
  [[nodiscard]] bool resizing() const noexcept { return m_widthId != 0; }
  [[nodiscard]] Swell swell() const noexcept { return m_swell; }
  [[nodiscard]] float lensStart() const noexcept { return m_lens.start(); }
  [[nodiscard]] float lensEnd() const noexcept { return m_lens.end(); }
  [[nodiscard]] float iconScale(std::string_view name) const;
  [[nodiscard]] float offset(std::string_view name) const;

private:
  struct State {
    Place at;
    bool present = false;
    float glide = 0.0F;  // from the place at rest to where the tile is on its way there
    float spread = 0.0F; // on top of that, aside for icons that are grown
    float scale = 1.0F;  // of the icon
    float enter = 1.0F;
    float press = 1.0F;
    Mark mark;
    Mark markFrom;
    Mark markTo;
    bool marked = false;
    AnimationManager::Id glideId = 0;
    AnimationManager::Id enterId = 0;
    AnimationManager::Id pressId = 0;
    AnimationManager::Id markId = 0;
  };

  // Grows and spreads the icons for the pointer, by the dock's own rules, and takes tiles, lens and pill along.
  void drawIcons();
  [[nodiscard]] Swell spreadIcons();
  void drawTile(State& state) const;
  [[nodiscard]] static float arrived(const State& state);
  void drawMark(State& state) const;
  void placeLens(bool animate);
  void fadeLens(bool in);
  void drive(AnimationManager::Id& id, float from, float to, const Tokens::Spring& spring, Threshold unit, bool spatial,
             std::function<void(float)> set);
  void cancel(State& state);
  void zoomTo(float amount);

  Node* m_pill = nullptr;
  AnimationManager* m_animations = nullptr;
  std::function<void()> m_resized;
  std::function<void()> m_redraw;
  Metrics m_metrics;
  std::map<std::string, State, std::less<>> m_places;
  std::vector<State*> m_order; // of m_places, from the pill's start
  bool m_placed = false;
  bool m_placing = false; // the pill is being laid out: its size is read afterwards
  std::string m_active;
  bool m_spoke = false; // it has been told about the app in use

  Node* m_lensHost = nullptr; // fades the lens in and out as a whole
  LensTrack m_lens;
  bool m_lensFollows = true; // it goes where its app goes; false while it travels to another one
  AnimationManager::Id m_lensFadeId = 0;

  bool m_pointed = false;
  float m_pointer = 0.0F;
  float m_zoom = 0.0F; // how far the icons have grown, 0 to 1
  Swell m_swell;
  AnimationManager::Id m_zoomId = 0;

  float m_width = 0.0F;
  AnimationManager::Id m_widthId = 0;
};
