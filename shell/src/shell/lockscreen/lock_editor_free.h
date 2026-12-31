#pragma once

#include "config/widget_setting_value.h"
#include "shell/lockscreen/lock_free_layout.h"
#include "shell/lockscreen/lock_glass.h"

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

class AnimationManager;
class DesktopGlassClock;
class DesktopWidget;
class DesktopWidgetFactory;
class Label;
class Node;
class RectNode;
class Renderer;

// Free mode of the lock screen editor (mock section 2): lock widgets as boxes placed anywhere on the 32 grid, or inside
// the Top / Middle bands with "Snap to zones" (a chip of the Widgets tab); the auth area rejects drops. Draws each box
// with its live widget (DesktopWidgetFactory, as the lock draws it) and, while the tab is open, the zone bands; owns the
// drag. The editor owns the item list and saves it.
class LockEditorFree {
public:
  // Widget types the lock may show (desktop_widget_factory ids), in add-chip order.
  static constexpr std::array<const char*, 6> kTypes{"clock", "calendar", "weather", "media_player", "sticker", "label"};

  struct Item {
    std::string id;
    std::string type;
    AuthRect box;
    std::unordered_map<std::string, WidgetSettingValue> settings;
    bool operator==(const Item&) const = default;
  };

  enum class Target { None, Item, Resize };
  struct Hit {
    Target target = Target::None;
    int index = -1;
    bool operator==(const Hit&) const = default;
  };

  struct State {
    // The boxes can be moved; else they only show, as on the lock.
    bool active = false;
    bool snapZones = true;
    std::vector<Item> items;
    int selected = -1;
    Hit hover;
    // The picture as it is shown, for the letters' halo, over the whole screen.
    LumaGrid luma;
    float width = 0.0F;
    float height = 0.0F;
  };

  LockEditorFree();
  ~LockEditorFree();
  LockEditorFree(const LockEditorFree&) = delete;
  LockEditorFree& operator=(const LockEditorFree&) = delete;

  // Live widgets: built by `factory`; `refresh` asks the editor for a new frame when a widget changes.
  // `glass`: the editor's; it is told which of them it draws.
  void setFactory(
      const DesktopWidgetFactory* factory, AnimationManager* animations, LockGlass* glass, std::function<void()> refresh
  );
  // Destroys the live widgets; call while the scene that holds their nodes is still alive.
  void clear();
  void build(Node& root);
  void layout(Renderer& renderer, const State& state, const lock_free::Zones& zones, float scale);
  [[nodiscard]] Hit hitTest(float x, float y) const;

  // Pointer drag of item `index` (move, or resize from the bottom right corner); end() returns the placed box, or
  // nullopt when the drop was refused (the item keeps its box).
  void begin(const State& state, int index, bool resize, float x, float y);
  [[nodiscard]] bool dragging() const noexcept { return m_drag.index >= 0; }
  [[nodiscard]] int dragIndex() const noexcept { return m_drag.index; }
  [[nodiscard]] bool resizing() const noexcept { return dragging() && m_drag.resize; }
  [[nodiscard]] const AuthRect& dragStart() const noexcept { return m_drag.start; }
  // False while the pointer is still within 2 px of the press: a click, not a drag.
  [[nodiscard]] bool moved(float x, float y) const noexcept;
  // What is cut out of the text `id`; none before it was drawn.
  [[nodiscard]] ClockDepth::Answer answerOf(const std::string& id) const;
  void cancel() noexcept { m_drag = {}; }
  // The live box under the pointer while dragging.
  [[nodiscard]] AuthRect drag(float x, float y, float scale) const;
  [[nodiscard]] std::optional<AuthRect> end(
      float x, float y, const State& state, const lock_free::Zones& zones, float sw, float sh, float scale
  );

private:
  struct Box {
    RectNode* bg = nullptr;
    RectNode* ring = nullptr;
    Label* name = nullptr;
    RectNode* handle = nullptr;
    AuthRect rect;
  };
  struct Live {
    std::string id;
    std::string type;
    std::unique_ptr<DesktopWidget> widget;
    Node* node = nullptr;
    // `widget`, where it is a text of the user's own, and what of the picture stands in front of it.
    DesktopGlassClock* glass = nullptr;
    std::unique_ptr<ClockDepth> depth;
  };
  // Drawn as the clock is: straight on the picture, with no box.
  [[nodiscard]] static bool bare(const Item& item);
  // The live widget of `item`, built on first use; nullptr when the factory cannot build its type.
  Live* liveFor(const Item& item, float scale);
  struct Drag {
    int index = -1;
    bool resize = false;
    float startX = 0.0F;
    float startY = 0.0F;
    AuthRect start;
  };

  State m_state;
  float m_scale = 1.0F;
  const DesktopWidgetFactory* m_factory = nullptr;
  AnimationManager* m_animations = nullptr;
  LockGlass* m_glass = nullptr;
  std::function<void()> m_refresh;
  std::vector<Live> m_live;
  Node* m_group = nullptr;
  std::vector<Box> m_boxes;
  std::array<RectNode*, 3> m_zones{};
  std::array<Label*, 3> m_zoneLabels{};
  Drag m_drag;
};
