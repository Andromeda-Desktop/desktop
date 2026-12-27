#pragma once

#include "app/pane_slide.h"
#include "ui/palette.h"
#include "ui/split_layout.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

class AnimationManager;
class AppWindow;
class Box;
class Flex;
class InputArea;
class Label;
class Node;
class Renderer;

// The content slot of a window that shows one item alone or a split of 2..4 items as cards (design-split): each card
// has a 40 caption (lead, name, state, the focused card's header accessory, trail; window buttons on the top-right
// card, or the top-left one when the desktop puts them on the left) over the item's content. Dividers resize panes; a drop preview shows where a dragged item joins; cards travel
// from their old rects on the move spring, a new card fades in, a closed card's plate fades out. The app owns which
// items show and which one has focus.
class SplitView {
public:
  using PaneRect = ui::PaneRect;
  struct Caption {
    std::unique_ptr<Node> lead;  // before the name (a symbol); may be null
    std::unique_ptr<Node> trail; // after the accessory (a menu button); may be null
  };
  struct Callbacks {
    ui::SplitTrees::SplitOf splitOf;
    // An item's content at this size (px); the slot's whole size while it shows alone.
    std::function<std::unique_ptr<Node>(Renderer&, std::uint64_t id, float width, float height)> content;
    std::function<Caption(std::uint64_t id)> caption;
    // The card fill of an item; the caption's ink follows it.
    std::function<ColorSpec(std::uint64_t id)> surface;
    // A caption click: the app focuses the item.
    std::function<void(std::uint64_t id)> focus;
    // The smallest pane (px), caption included.
    std::function<std::pair<float, float>()> minimum;
    // A pane's content took its settled size after a divider drag (the drag itself resizes only the cards) or a window
    // resize; the slot's whole size while it shows alone.
    std::function<void(std::uint64_t id, float width, float height)> settle;
    // False: the focused card shows no ring (its shadow still lifts it).
    std::function<bool()> ring;
    // A split's tree changed (a pane joined, left or swapped, a divider settled): a saved layout is stale.
    std::function<void()> treeChanged;
    // A press on a caption's lead or name that moves past a few px drags the pane: Move per motion, then Drop on
    // release or Cancel (cancelPaneDrag). The rest of the caption moves the window.
    enum class DragPhase : std::uint8_t { Move, Drop, Cancel };
    std::function<void(std::uint64_t id, DragPhase phase, float sceneX, float sceneY)> drag;
    // Optional: fold the focused item's controls before the title gives way.
    std::function<void(Renderer&, std::uint64_t id, Node&, float available)> fitAccessory;
    // Optional: while the sidebar slides, lays the lone item out for a slot `shown` px wide. False: it moves as a whole.
    std::function<bool(float shown)> placeAlone;
    // The contents sit in the middle of their pane and stay there while it changes width.
    bool centred = false;
  };

  SplitView(AppWindow& window, Callbacks callbacks);
  ~SplitView();
  SplitView(const SplitView&) = delete;
  SplitView& operator=(const SplitView&) = delete;

  // Fills the empty `slot` (width x height px) with `panes` in layout order: cards when `cards` (the window has no
  // header), else the focused item's content alone. The old cards, or the old single item, are where the new ones
  // travel from.
  void fill(Renderer& renderer, Node* slot, float width, float height, const std::vector<std::uint64_t>& panes,
            std::uint64_t focused, bool cards);
  // The slot left the scene; the next fill starts without motion.
  void reset();
  // The slot is now width x height px (the window resized): the cards and drop halves, or the content that shows
  // alone, follow in place without motion, and the contents settle at their new sizes unless a divider drag holds them.
  void resize(float width, float height);

  [[nodiscard]] bool split() const { return !m_cards.empty(); }
  [[nodiscard]] bool dragging() const { return std::holds_alternative<DividerDrag>(m_drag); }
  // Ends a pane drag in progress with Cancel; its release then does nothing.
  void cancelPaneDrag();
  // The card that has focus; 0 while one item shows.
  [[nodiscard]] std::uint64_t focusedPane() const { return m_ringPane; }
  // The rect of a card in the slot (px).
  [[nodiscard]] std::optional<PaneRect> rect(std::uint64_t id) const;
  // Each card's item with its content size (caption excluded).
  [[nodiscard]] std::vector<std::pair<std::uint64_t, PaneRect>> contentRects() const;

  // Ring, shadow, caption weight and the header accessory move to `id`'s card in place; animate: they fade.
  void setFocused(std::uint64_t id, bool animate);
  // The focus look again (the ring setting or a fill changed).
  void repaintFocus();
  // A card's caption text; true when it changed (call fitCaptions).
  bool setCaption(std::uint64_t id, const std::string& name, const std::string& state, ColorSpec stateInk);
  // The name ellipsizes in the room the state, accessory, lead and trail leave. An accessory with a line width
  // (HeaderAccessoryWidths) that the caption cannot hold beside the whole name takes a line under it.
  void fitCaptions(Renderer& renderer);
  // The card nearest in direction (dx, dy) from the focused one.
  [[nodiscard]] std::optional<std::uint64_t> paneInDirection(float dx, float dy) const;
  // `id`'s card, or the slot while `id` shows alone, builds its content again in place and lays it out; false when `id`
  // shows in neither.
  bool rebuildContent(std::uint64_t id);
  // The next fill fades a plate out where `id`'s card was.
  void noteClosing(std::uint64_t id);
  // `id`'s content leaves the slot now (its item moved to another owner, which may free it before the next fill).
  void dropContent(std::uint64_t id);

  // Where `dragged` would join at the scene point: a half of a card, or of the single item `shown`.
  [[nodiscard]] std::optional<ui::SplitDrop> dropAt(std::uint64_t shown, float sceneX, float sceneY) const;
  // What a dragged item would do here: nothing, take `PaneRect` in the slot, or nothing because the split refuses it
  // (the text says why, over the whole split).
  struct DropRefusal {
    std::string reason;
  };
  using DropHint = std::variant<std::monostate, PaneRect, DropRefusal>;
  void showDropPreview(const DropHint& hint);
  // The next fill puts `join.joining` on `join.edge` of `join.target`; from: its card starts at this rect.
  void pendJoin(const ui::SplitTrees::Join& join, std::optional<PaneRect> from = std::nullopt);
  // Two panes of one split trade tiles; the caller applies the same swap to its pane order.
  void swapPanes(std::uint64_t a, std::uint64_t b);
  // The split holding the focused pane turns between side by side and stacked; false without a split. The caller
  // rebuilds (fill): the cards travel to their new rects, and the window buttons move to the new top right card.
  bool rotateSplit();
  void adoptTree(andromeda::tiling::DwindleTree tree) { m_trees.adopt(std::move(tree)); }
  // m_trees.sync, and treeChanged when it changed a tree.
  andromeda::tiling::DwindleTree* syncTrees(const std::vector<std::uint64_t>& panes);
  [[nodiscard]] const andromeda::tiling::DwindleTree* treeOf(std::uint64_t id) const { return m_trees.treeOf(id); }
  // The nearest divider beside the focused card on the axis of (dx, dy) moves one step that way; false: none there.
  bool nudgeDivider(float dx, float dy);

private:
  struct Card {
    std::uint64_t id = 0;
    PaneRect rect;
    ColorSpec fill;
    PaneRect placed; // where applyCellRects put it: rect, or a step of the travel to it
    Flex* cell = nullptr;
    Flex* plane = nullptr; // the card's fill and clip inside the cell
    InputArea* captionArea = nullptr;
    Flex* caption = nullptr; // the caption row inside captionArea
    Flex* holder = nullptr;  // holds the content under the caption
    Box* stroke = nullptr; // the card's edge, over its content
    Box* ring = nullptr;   // the focus ring over the stroke
    std::uint32_t focusAnim = 0;
    Box* shadow = nullptr;
    Node* lead = nullptr;
    Node* trail = nullptr;
    Node* buttons = nullptr;
    Label* name = nullptr;
    Label* state = nullptr;
    Flex* accessory = nullptr; // the window's header accessory while the card has focus
    Flex* line = nullptr;      // holds it instead, under the caption, where the caption has no room for it
    float lineHeight = 0.0F;   // 0: no line
  };
  struct Divider {
    bool vertical = true; // between columns
    andromeda::tiling::DwindleTree::Node* split = nullptr;
    InputArea* area = nullptr;
    Box* grip = nullptr;
  };
  struct ClosedCard {
    PaneRect rect;
    ColorSpec fill;
  };

  void buildCards(Renderer& renderer, const std::vector<std::uint64_t>& panes,
                  const std::vector<std::pair<std::uint64_t, PaneRect>>& from);
  [[nodiscard]] ui::SplitTrees::Room room() const;
  [[nodiscard]] std::vector<PaneRect> paneRects(const std::vector<std::uint64_t>& panes, float width);
  void placeDividers();
  void dragDivider(std::size_t index, float sceneX, float sceneY);
  // Cells, rings and caption areas at these rects; card.rect stays.
  void applyCellRects(const std::vector<PaneRect>& rects);
  // Draws the cards for a slot `shown` px wide over their layout at m_width; `far`: the slot's width at the other end
  // of the sidebar's slide. Says how the slot's content moves with its pane.
  PaneContent showWidth(float shown, float far);
  // Cards follow the tree in place; settle: the contents take their new sizes.
  void relayout(bool settle);
  void paintFocus(bool animate);
  // Moves the header accessory into the card's line or back into its caption; the content takes the height left.
  void placeAccessory(Renderer& renderer, Card& card, bool lined);
  static void setLine(Card& card, float height);
  // Runs `start` with the slot's animation manager: now, or once this fill is in the scene.
  // Leaving the cards: `content` grows from `start` (its old card) to the whole slot; the other cards fade out.
  void revealFrom(Renderer& renderer, std::unique_ptr<Node> content, const PaneRect& start,
                  const std::vector<std::pair<std::uint64_t, PaneRect>>& from);
  void whenAnimating(std::function<void(AnimationManager&)> start);

  AppWindow& m_window;
  Callbacks m_callbacks;
  Node* m_slot = nullptr;
  float m_width = 0.0F;
  float m_height = 0.0F;
  std::vector<std::uint64_t> m_built; // the items in the slot, in layout order
  std::vector<Card> m_cards;          // empty while one item shows
  Node* m_single = nullptr;           // the content of the item that shows alone
  ui::SplitTrees m_trees;
  std::vector<Divider> m_dividers;
  struct DividerDrag {
    std::size_t index; // the divider under a held button
  };
  struct PaneDrag {
    std::uint64_t id; // the pane whose caption handle drags
  };
  std::variant<std::monostate, DividerDrag, PaneDrag> m_drag;
  [[nodiscard]] bool isPaneDrag(std::uint64_t id) const;
  [[nodiscard]] bool isDividerDrag(std::size_t index) const;
  Flex* m_dropPreview = nullptr;
  Flex* m_dropReasonChip = nullptr;
  Label* m_dropReason = nullptr;
  std::optional<ClosedCard> m_closedCard;
  std::optional<std::pair<std::uint64_t, PaneRect>> m_dropFrom;
  std::uint64_t m_ringPane = 0;
  std::uint64_t m_linedPane = 0; // the item whose card has a line, and the line's height; 0: none
  float m_linedHeight = 0.0F;
  std::uint32_t m_layoutAnim = 0;
  std::uint64_t m_fills = 0;
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
