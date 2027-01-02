#pragma once

#include "config/widget_setting_value.h"
#include "shell/lockscreen/lock_free_layout.h"
#include "shell/lockscreen/lock_glass.h"
#include "widgets/placed_widgets.h"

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

// The widgets of the lock screen editor: boxes of any size, anywhere (lock_free_layout.h). A later one lies over an
// earlier one. Draws each with its live widget (DesktopWidgetFactory, as the lock draws it) and the buttons on its
// corners, and owns the drag. The editor owns the item list and saves it.
class LockEditorFree {
public:
  struct Item {
    std::string id;
    std::string type;
    AuthRect box;
    std::unordered_map<std::string, WidgetSettingValue> settings;
    bool operator==(const Item&) const = default;

    // As it is saved for the screen `output` of this size.
    [[nodiscard]] GridWidgetState saved(const std::string& output, float width, float height, float scale) const;
  };

  enum class Target { None, Item, Resize, Remove };
  struct Hit {
    Target target = Target::None;
    int index = -1;
    bool operator==(const Hit&) const = default;
  };

  struct State {
    // Every box shows its buttons; else only the one picked or under the pointer.
    bool active = false;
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
  void layout(Renderer& renderer, const State& state, float scale);
  [[nodiscard]] Hit hitTest(float x, float y) const;

  // Pointer drag of item `index`: a move, or a resize from the bottom right corner.
  void begin(const State& state, int index, bool resize, float x, float y);
  [[nodiscard]] bool dragging() const noexcept { return m_drag.index >= 0; }
  [[nodiscard]] int dragIndex() const noexcept { return m_drag.index; }
  // The dragged item has this place in the list now.
  void setDragIndex(int index) noexcept { m_drag.index = index; }
  [[nodiscard]] bool resizing() const noexcept { return dragging() && m_drag.resize; }
  [[nodiscard]] const AuthRect& dragStart() const noexcept { return m_drag.start; }
  // True from when the pointer first went more than 2 px from the press; until then it is a click.
  [[nodiscard]] bool moved(float x, float y) noexcept;
  // What is cut out of the text, sticker or photo `id`; none before it was drawn.
  [[nodiscard]] ClockDepth::Answer answerOf(const std::string& id) const;
  void cancel() noexcept { m_drag = {}; }
  // The live box under the pointer while dragging.
  [[nodiscard]] lock_free::Placed drag(float x, float y, const lock_free::Field& field) const;

private:
  struct Corner {
    Node* node = nullptr;
    AuthRect rect;
    // What it was drawn for; scale 0 = nothing yet.
    float scale = 0.0F;
    bool hovered = false;
  };
  struct Box {
    RectNode* bg = nullptr;
    RectNode* ring = nullptr;
    Label* name = nullptr;
    // The buttons on its corners, by desktop_edit::CornerButton.
    std::array<Corner, 2> corners;
    AuthRect rect;
  };
  struct Live {
    // What a card was last laid out for; a card paints everything again on each layout. Its widget drops `current` when
    // it has something new.
    struct Laid {
      bool current = false;
      float width = 0.0F;
      float height = 0.0F;
      float scale = 0.0F;
      float radius = 0.0F;
      float textScale = 0.0F;
      bool operator==(const Laid&) const = default;
    };
    std::shared_ptr<Laid> laid = std::make_shared<Laid>();
    std::string id;
    std::string type;
    std::unordered_map<std::string, WidgetSettingValue> settings;
    desktop_widgets::WidgetSize shape = desktop_widgets::WidgetSize::Small;
    std::unique_ptr<DesktopWidget> widget;
    // One of the desktop's cards, which fills its box.
    bool card = false;
    Node* node = nullptr;
    // `widget`, where it is a text of the user's own, and what of the picture stands in front of it.
    DesktopGlassClock* glass = nullptr;
    std::unique_ptr<ClockDepth> depth;
    // Where something may stand in front of its pictures.
    std::unique_ptr<PictureDepth> pictureDepth;
  };
  void layoutCorners(Renderer& renderer);
  // No later box lies over the middle of `corner`, a button of box `index`.
  [[nodiscard]] bool cornerFree(std::size_t index, const AuthRect& corner) const;
  // Drawn as the clock is: straight on the picture, with no box.
  [[nodiscard]] static bool bare(const Item& item);
  // The live widget of `item`, built on first use and again for another design or other settings; nullptr when the
  // factory cannot build its type.
  Live* liveFor(const Item& item, const GridWidgetState& widget);
  void drop(Live& live);
  struct Drag {
    int index = -1;
    bool resize = false;
    bool moved = false;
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
  Node* m_marks = nullptr;
  std::vector<Box> m_boxes;
  Drag m_drag;
};
