#pragma once

#include "core/signal.h"
#include "platform/surface.h"
#include "render/animation/animation_manager.h"
#include "render/core/color.h"
#include "render/core/texture_handle.h"
#include "shell/auth/auth_layout.h"
#include "shell/auth/clock_depth.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class Box;
class Button;
class Flex;
class Image;
class Input;
class InputDispatcher;
class Label;
class Node;
class Renderer;
class ScrollView;
class Segmented;
class Slider;

// The tools of the one editor (rulebook 9.15 "Editor"): the same capsule at the top, tray at the bottom and card at the
// right over the desktop and over the lock screen. What they show is an EditorTools value; what the user does goes to
// an EditorListener. Neither the config nor Wayland is known here.
namespace editor {

  enum class Side : std::uint8_t { Desktop, LockScreen };
  enum class Tab : std::uint8_t { Pictures, Looks, Clock, Text, Widgets };
  inline constexpr std::array kTabs{Tab::Pictures, Tab::Looks, Tab::Clock, Tab::Text, Tab::Widgets};
  // The tabs that open the card and not the tray.
  [[nodiscard]] constexpr bool opensCard(std::optional<Tab> tab) noexcept {
    return tab == Tab::Clock || tab == Tab::Text;
  }

  // A small picture to choose from the Pictures tab.
  struct PictureTile {
    enum class Kind : std::uint8_t { Picture, Live, Colour, OtherSide };
    Kind kind = Kind::Picture;
    // What identifies it: a file, or "color:#rrggbb".
    std::string value;
    std::string name;
    // The image to show; empty while a live wallpaper has none yet.
    std::string image;
    Color colour;
    bool operator==(const PictureTile&) const = default;
  };

  struct PictureTools {
    std::vector<PictureTile> tiles;
    int picked = -1;
    std::vector<std::string> filters;
    int filter = 0;
    // Which displays take the picture; empty with one display.
    std::string scope;
    // 0 to 1; none: this side does not have it.
    std::optional<float> blur;
    std::optional<float> dim;
    // A line under an empty row.
    std::string empty;
    bool operator==(const PictureTools&) const = default;
  };

  // The time in the letters of a clock, for a tile.
  struct ClockSample {
    // One entry per line; empty: the clock is no text, and `glyph` stands for it.
    std::vector<std::string> lines;
    std::string glyph;
    std::string family;
    int weight = 400;
    std::string variations;
    float tracking = 0.0F;
    float stroke = 0.0F;
    bool operator==(const ClockSample&) const = default;
  };

  struct Swatch {
    std::string name;
    Color from;
    // A gradient where it differs from `from`.
    Color to;
    bool operator==(const Swatch&) const = default;
  };

  // A still of a widget, as large as its tile. The glass under it: where in the tile and how round; no radius: none.
  struct TileStill {
    TextureId texture;
    // Another one: the same texture has other pixels.
    std::uint32_t revision = 0;
    float width = 0.0F;
    float height = 0.0F;
    AuthRect ground;
    float radius = 0.0F;
    bool operator==(const TileStill&) const = default;
  };

  // A widget of a look, its middle in shares of the tile.
  struct LookWidget {
    float x = 0.5F;
    float y = 0.5F;
    TileStill still;
    bool operator==(const LookWidget&) const = default;
  };

  struct LookTile {
    std::string name;
    // None of `lines` and `glyph`: the look has no clock.
    ClockSample clock;
    Swatch ink;
    // The height of the digits as a share of the tile's.
    float size = 0.3F;
    // How opaque the digits are: glass and tint let the picture through.
    float opacity = 1.0F;
    // The top of the digits as a share of the tile's height, and their middle as one of its width.
    float top = 0.25F;
    float middle = 0.5F;
    // Behind what stands in front in the picture.
    bool behind = false;
    std::vector<LookWidget> widgets;
    // Of its own, in place of LookTools::picture: a file or "color:#rrggbb".
    std::optional<std::string> picture;
    // One of the user's own, with a button that takes it away.
    bool removable = false;
    // A line before it: the first of its kind.
    bool apart = false;
    bool operator==(const LookTile&) const = default;
  };

  // A button on the row of the tabs.
  struct Chip {
    std::string glyph;
    std::string name;
    bool on = false;
    bool enabled = true;
    bool operator==(const Chip&) const = default;
  };

  struct LookTools {
    // The picture under every look; empty: `plain`.
    std::string picture;
    Color plain;
    // As that picture is on the screen, for what of it stands in front of a clock; no wallpaper: nothing does.
    ClockBackdrop backdrop;
    // The width of the screen over its height: a tile is a small screen. 0: a tile of the usual width.
    float aspect = 0.0F;
    // A tile before the others that keeps the screen as it is: whether it is there, and can be pressed.
    bool keeps = false;
    bool canKeep = false;
    std::vector<LookTile> tiles;
    int picked = -1;
    std::vector<Chip> chips;
    bool operator==(const LookTools&) const = default;
  };

  struct Range {
    float min = 0.0F;
    float max = 0.0F;
    float value = 0.0F;
    [[nodiscard]] bool usable() const noexcept { return max > min; }
    bool operator==(const Range&) const = default;
  };

  struct ClockFont {
    std::string name;
    ClockSample sample;
    bool operator==(const ClockFont&) const = default;
  };

  enum class ClockSlider : std::uint8_t { Weight, Width, Round, Size, Slant, Frost, Spacing, Tilt };
  inline constexpr std::size_t kClockSliders = 8;

  // The card of a clock, or of a text of the user's own.
  struct ClockTools {
    // The words, for a text.
    std::optional<std::string> words;
    // The fonts of the card; `more`: there are others, and `all` holds every one while EditorTools::allFonts.
    std::vector<ClockFont> fonts;
    int font = -1;
    bool more = false;
    std::vector<ClockFont> all;
    int allPicked = -1;
    // Unusable: the font has no such axis, or the material no such glass.
    std::array<Range, kClockSliders> sliders;
    std::vector<Chip> toggles;
    // A line under them: why nothing stands in front of the clock.
    std::string note;
    std::vector<std::string> materials;
    int material = 0;
    std::vector<Swatch> colours;
    int colour = -1;
    bool anyColour = false;
    bool operator==(const ClockTools&) const = default;
  };

  // A widget to add, or one that is there: its still, else what it says now, else its symbol.
  struct WidgetTile {
    std::string value;
    std::string glyph;
    std::string name;
    bool on = false;
    // Pressed again, it goes.
    bool choice = false;
    std::optional<TileStill> still;
    bool operator==(const WidgetTile&) const = default;
  };

  struct WidgetTools {
    std::vector<WidgetTile> tiles;
    std::vector<Chip> chips;
    std::vector<std::string> filters;
    int filter = 0;
    std::string query;
    // A line under an empty row.
    std::string empty;
    bool operator==(const WidgetTools&) const = default;
  };

  struct EditorTools {
    Side side = Side::Desktop;
    bool canUndo = false;
    bool canRedo = false;
    // None: the tray is folded to its tabs.
    std::optional<Tab> tab;
    // Every font of the clock, in the tray.
    bool allFonts = false;
    // Whether this side has texts of the user's own.
    bool text = true;
    // A line under the top bar, for a host that covers the notifications. Empty: none.
    std::string message;
    PictureTools pictures;
    LookTools looks;
    ClockTools clock;
    // None: the host draws the tab itself in EditorChrome::body() and row().
    std::optional<WidgetTools> widgets;
    bool operator==(const EditorTools&) const = default;
  };

  class EditorListener {
  public:
    virtual ~EditorListener() = default;
    virtual void showSide(Side side) = 0;
    virtual void undoStep() = 0;
    virtual void redoStep() = 0;
    virtual void finishEditing() = 0;
    // None: the tray folds.
    virtual void showTab(std::optional<Tab> tab) = 0;
    virtual void pickPicture(std::size_t index) = 0;
    virtual void addPicture() = 0;
    virtual void choosePictureFolder() = 0;
    virtual void filterPictures(std::size_t filter) = 0;
    virtual void switchPictureScope() = 0;
    virtual void setBlur(float value) = 0;
    virtual void setDim(float value) = 0;
    virtual void pickLook(std::size_t index) = 0;
    virtual void keepLook() = 0;
    virtual void removeLook(std::size_t index) = 0;
    virtual void pressLookChip(std::size_t index) = 0;
    // Index into ClockTools::fonts, or `all`.
    virtual void pickFont(std::size_t index, bool all) = 0;
    virtual void showAllFonts(bool shown) = 0;
    virtual void setClockSlider(ClockSlider slider, float value) = 0;
    virtual void setClockShape(float weight, float width) = 0;
    virtual void pressClockToggle(std::size_t index) = 0;
    virtual void pickMaterial(std::size_t index) = 0;
    virtual void pickColour(std::size_t index) = 0;
    virtual void chooseColour() = 0;
    virtual void setWords(const std::string& words) = 0;
    // Another text beside the ones that are there.
    virtual void addText() = 0;
    virtual void pickWidget(std::size_t index) = 0;
    virtual void pressWidgetChip(std::size_t index) = 0;
    virtual void filterWidgets(std::size_t filter) = 0;
    virtual void searchWidgets(const std::string& text) = 0;
    // A slider or the pad was let go: the changes since its press are one step.
    virtual void settled() = 0;
  };

  class ShapePad;

  // The larger part of `area` above or below the on-screen keyboard.
  [[nodiscard]] AuthRect roomBeside(const AuthRect& area, const std::optional<InputRect>& keyboard) noexcept;

  class EditorChrome {
  public:
    // `redraw`: a frame is needed; `relayout`: with a layout.
    struct Host {
      InputDispatcher& dispatcher;
      AnimationManager& animations;
      EditorListener& listener;
      std::function<void()> redraw;
      std::function<void()> relayout;
    };

    explicit EditorChrome(Host host);
    ~EditorChrome();
    EditorChrome(const EditorChrome&) = delete;
    EditorChrome& operator=(const EditorChrome&) = delete;

    // Adds its nodes to `parent`; they go with clear() or with this.
    void build(Node& parent);
    void clear();
    void setTools(EditorTools tools);
    // The tools of the other side stood here a moment ago: they do not come in again.
    void setInPlace(bool inPlace) { m_shown = inPlace ? 1.0F : 0.0F; }
    // While a widget is dragged the tools leave the screen.
    void setAway(bool away);
    // Where the clock stands: its card opens on the side that hides less of it, and stays there while it is open.
    void setClockAt(const AuthRect& clock) { m_clockAt = clock; }
    // Lays the tools out within `area` of the surface, above or below the on-screen keyboard. They move there as it
    // comes, goes or rests elsewhere.
    void layout(Renderer& renderer, const AuthRect& area, const std::optional<InputRect>& keyboard, float scale);
    // The part of `area` the tools have.
    [[nodiscard]] AuthRect room() const noexcept { return m_room; }

    // The tool under a point; the picture and the clock are under every other one.
    [[nodiscard]] bool covers(float x, float y) const;
    // Where the tray's own content goes while a tab with content is open (its final place), and the room beside the
    // tabs on their row.
    [[nodiscard]] AuthRect body() const noexcept { return m_body; }
    [[nodiscard]] AuthRect row() const noexcept { return m_row; }
    [[nodiscard]] AuthRect tray() const noexcept { return m_trayOpen; }
    // The tools at rest: where the tray goes for the open tab, and the clock's card.
    [[nodiscard]] AuthRect trayTarget() const noexcept { return open() ? m_trayOpen : m_trayClosed; }
    // For what the host draws in the tray itself: it takes the ink and the clip of the tray.
    [[nodiscard]] Node* trayNode() const noexcept { return m_tray; }
    // As drawn now: the tray grows and shrinks, and what it holds fades with it.
    [[nodiscard]] AuthRect trayNow() const noexcept;
    [[nodiscard]] float contentOpacity() const noexcept;
    // Of the tray and of the card, as they come and go.
    void addGlass(std::vector<GlassCard>& cards) const;
    [[nodiscard]] AuthRect top() const noexcept { return m_topRect; }
    [[nodiscard]] AuthRect card() const noexcept { return m_cardRect; }
    // Where a card may go, at the left or the right, as high as it may be.
    [[nodiscard]] AuthRect cardRoom(bool left) const noexcept;
    [[nodiscard]] bool cardShown() const noexcept { return m_cardOpen > 0.0F; }
    // Tab and Shift+Tab walk the tools; false past their end.
    bool moveFocus(bool backwards);
    [[nodiscard]] bool focused() const;
    // Whether the keys go to the words of a text.
    [[nodiscard]] bool typing() const;
    // The keys go there with the next layout, and what is typed replaces the words that are there.
    void typeWords() { m_typeWanted = true; }
    [[nodiscard]] Node* root() const noexcept { return m_root; }

  private:
    struct PictureNode;
    struct SliderNode {
      Flex* box = nullptr;
      Slider* slider = nullptr;
    };

    void buildTop();
    void buildTray();
    void rebuildPictures(Renderer& renderer);
    void rebuildLooks(Renderer& renderer);
    std::unique_ptr<Node> lookTile(Renderer& renderer, std::size_t index, float w, float h);
    // What stands in front of the clocks of the looks, over the picture in use.
    void syncLookFronts(Renderer& renderer);
    [[nodiscard]] float lookWidth() const noexcept;
    void rebuildFonts(Renderer& renderer);
    void rebuildWidgets(Renderer& renderer);
    // The tiles alone: the search field keeps its focus while its text changes them.
    void rebuildWidgetTiles(Renderer& renderer);
    void rebuildCard(Renderer& renderer);
    void syncCard();
    void layoutTop(Renderer& renderer, const AuthRect& area);
    void layoutTray(Renderer& renderer, const AuthRect& area);
    void layoutCard(Renderer& renderer);
    void loadPictures(Renderer& renderer);
    void place();
    void moveTo(const AuthRect& whole, const AuthRect& area);
    void drive(AnimationManager::Id& id, float& value, float to);
    [[nodiscard]] std::unique_ptr<Node> clockSample(
        Renderer& renderer, const ClockSample& sample, float width, float height, float size, const Swatch* ink
    ) const;
    [[nodiscard]] std::unique_ptr<Button> chip(const Chip& chip, std::function<void()> press) const;
    [[nodiscard]] std::unique_ptr<Flex> labelledSlider(
        const std::string& name, const Range& range, std::function<void(float)> changed, Slider*& out, float width
    );
    [[nodiscard]] float contentHeight() const noexcept;
    [[nodiscard]] bool open() const noexcept;
    void dropContent(Node*& content);

    Host m_host;
    EditorTools m_tools;
    float m_scale = 1.0F;
    bool m_syncing = false;
    bool m_away = false;

    Node* m_parent = nullptr;
    Node* m_root = nullptr;
    Flex* m_top = nullptr;
    Flex* m_message = nullptr;
    Label* m_messageText = nullptr;
    AuthRect m_messageRect;
    Segmented* m_sides = nullptr;
    Button* m_undo = nullptr;
    Button* m_redo = nullptr;
    Node* m_tray = nullptr;
    std::array<Button*, kTabs.size()> m_tabs{};
    Flex* m_tabRow = nullptr;
    // The fonts that it was laid out with (Renderer::textMetricsGeneration()).
    std::uint64_t m_tabMetrics = 0;
    // One of them at a time: what the open tab shows.
    Node* m_content = nullptr;
    std::optional<Tab> m_contentTab;
    bool m_contentFonts = false;
    // What the content was built from, where it differs in more than values.
    PictureTools m_builtPictures;
    LookTools m_builtLooks;
    WidgetTools m_builtWidgets;
    std::vector<ClockFont> m_builtFonts;
    float m_builtScale = 0.0F;
    float m_builtWidth = 0.0F;
    std::vector<std::unique_ptr<PictureNode>> m_pictures;
    ScrollView* m_scroll = nullptr;
    std::vector<Button*> m_choices;
    std::vector<Label*> m_choiceNames;
    std::vector<Button*> m_rowChips;
    // The one of m_choices last shown as in use.
    int m_choiceShown = -1;
    std::vector<Image*> m_lookFronts;
    std::unique_ptr<ClockDepth> m_lookDepth;
    std::shared_ptr<const TextureHandle> m_lookFront;
    Node* m_widgetStrip = nullptr;
    // The tiles with glass under them.
    std::vector<std::pair<Node*, TileStill>> m_stills;
    Input* m_search = nullptr;
    Slider* m_blur = nullptr;
    Slider* m_dim = nullptr;

    Node* m_card = nullptr;
    Input* m_words = nullptr;
    float m_wordsScale = 0.0F;
    bool m_typeWanted = false;
    std::string m_wordsShown;
    ScrollView* m_cardScroll = nullptr;
    ClockTools m_builtClock;
    std::vector<Button*> m_fonts;
    std::vector<Button*> m_toggles;
    Label* m_note = nullptr;
    std::vector<Button*> m_colours;
    Segmented* m_materials = nullptr;
    ShapePad* m_pad = nullptr;
    std::array<Slider*, kClockSliders> m_sliders{};
    float m_cardHeight = 0.0F;

    // The tools leave to the edges of m_whole. m_room is the part beside the on-screen keyboard; they are laid out in
    // m_area, which starts higher than a low room so that only the top bar is outside of it.
    AuthRect m_whole;
    AuthRect m_room;
    AuthRect m_area;
    // How far the edges of m_area were from where they are, and 0 to 1: the way from there.
    float m_topFrom = 0.0F;
    float m_bottomFrom = 0.0F;
    float m_arrived = 1.0F;
    AnimationManager::Id m_arrivedAnim = 0;
    float m_cardMost = 0.0F;
    AuthRect m_topRect;
    AuthRect m_trayClosed;
    AuthRect m_trayOpen;
    AuthRect m_body;
    AuthRect m_row;
    AuthRect m_cardRect;
    AuthRect m_clockAt;
    // On the left side of the screen.
    bool m_cardLeft = false;
    // 0 to 1: the tray open, the card shown, the tools on screen.
    float m_trayOpenness = 0.0F;
    float m_cardOpen = 0.0F;
    float m_shown = 0.0F;
    AnimationManager::Id m_trayAnim = 0;
    AnimationManager::Id m_cardAnim = 0;
    AnimationManager::Id m_shownAnim = 0;
  };

} // namespace editor
