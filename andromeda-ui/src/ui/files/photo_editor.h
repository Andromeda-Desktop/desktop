#pragma once

#include "render/core/texture_handle.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/zoom_pan.h"
#include "ui/files/photo_dial.h"
#include "ui/files/photo_edit.h"
#include "ui/files/photo_fill.h"
#include "ui/files/photo_ink.h"
#include "ui/files/photo_parts.h"
#include "ui/files/photo_parts_bar.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class Box;
class Button;
class Flex;
class Image;
class Label;
class Renderer;
class TextureShaderNode;
struct KeyboardEvent;

// The Gallery's photo edits (rulebook 9.19): the photo keeps its place, the crop's handles and the straighten ruler stay
// with it, and the bar at the bottom holds the controls of one group. The host reads and writes the files.
class PhotoEditor final : public Node {
public:
  enum class Ask : std::uint8_t { Save, SaveCopy, Cancel };

  // Where a saved edit goes; the title says it.
  enum class Goes : std::uint8_t {
    Here,     // over the photo, with the original kept
    Beside,   // a new photo in the same folder
    Pictures, // a new photo in Pictures: the folder takes no files
  };

  enum class Shape : std::uint8_t { Free, Original, Square, R4x3, R3x2, R16x9, R5x4 };

  // What the bottom bar shows.
  enum class Group : std::uint8_t { Crop, Light, Color, Looks, Remove, Draw, Hide };
  static constexpr std::size_t kGroups = 7;

  struct Step {
    photo_edit::Recipe recipe;
    // The crop as people set it: straightening shrinks the shown one, and straightening back gives this one again.
    photo_edit::Recipe framed;
    Shape shape = Shape::Free;
    bool upright = false;
    bool operator==(const Step&) const = default;
  };

  static constexpr int kPreviewPx = 2048;
  static constexpr float kEraser = 24.0F;
  static constexpr float kEraserLeast = 4.0F;
  static constexpr float kEraserMost = 80.0F;

  // One photo being edited. It outlives the node, which the window builds again on every theme or scale change.
  struct Session {
    std::filesystem::path path;
    bool ready = false; // the pixels are here; until then the Gallery's own picture shows
    bool busy = false;  // being saved
    Goes goes = Goes::Here;
    bool raw = false; // a camera's raw file, never written to: a photo is made from it, changed or not
    photo_edit::Size size;       // of the whole upright photo
    photo_edit::Picture preview; // the same, untouched, at most kPreviewPx on its longer side
    photo_edit::Recipe opened;   // what the file on disk holds
    Step now;
    Group group = Group::Light;
    PhotoInk::Brush brush;
    std::vector<Step> undo;
    std::vector<Step> redo;
    photo_edit::Picture beyond;  // of a raw photo: what `photo_edit::Beyond` says of the preview; empty for any other
    float top = 1.0F;
    bool developing = false; // the camera's own picture stands in: a save waits for the photo itself
    // The whole photo's own pixels, for what a zoom shows; the host's `source` holds them.
    const std::uint8_t* pixels = nullptr;
    const std::uint8_t* pixelsBeyond = nullptr;
    std::shared_ptr<const void> source; // the host's own
    // What Light, Color and Looks act on: one of now.recipe.parts, -1 = the whole photo.
    int part = -1;
    PhotoPartsBar::Picking picking = PhotoPartsBar::Picking::None;
    std::shared_ptr<const photo_parts::Edges> edges; // made when a part is first wanted
    std::shared_ptr<photo_parts::Finder> finder;     // the host's; none = parts are brushed
    // What was taken out of the photo.
    float eraser = kEraser; // half the brush, on screen
    int patch = -1;         // the place that Try again and Bring back are for, -1 = the last one
    std::shared_ptr<const photo_edit::Picture> mended; // the preview with the patches below on it
    std::shared_ptr<const photo_edit::Picture> mendedBeyond;
    std::vector<photo_edit::PatchPtr> mendedWith;
    ZoomPan::Place zoom{.fits = true};

    [[nodiscard]] bool changed() const { return photo_edit::worn(now.recipe) != photo_edit::worn(opened); }
  };

  static constexpr float kBrush = 22.0F; // half the brush for a part, on screen: a zoom makes it finer

  struct Host {
    std::function<void()> invalidate;
    std::function<void(Ask)> ask;
    std::function<void(std::vector<ContextMenuControlEntry> entries, float sceneX, float sceneY,
                       std::function<void(std::int32_t)> activated)>
        menu;
    std::function<void(InputArea*)> focus;
  };

  PhotoEditor(float scale, Host host, std::shared_ptr<Session> session);
  ~PhotoEditor() override;
  PhotoEditor(const PhotoEditor&) = delete;
  PhotoEditor& operator=(const PhotoEditor&) = delete;

  // The session changed outside: its pixels arrived, or a save began or ended.
  void sync();
  // True when the editor used the key. Every key but Tab and a focused button's own stays here: the photo below is
  // selected, and Delete or Ctrl+X must not reach it.
  bool onKey(const KeyboardEvent& event);
  // What the photo has to itself in a view of this size.
  [[nodiscard]] static LayoutRect stage(float width, float height, float scale);
  // E2E geometry: "photo-edit <id> x y", centres in surface coordinates.
  void appendGeometry(std::string& out) const;
  [[nodiscard]] float barTop() const; // px from the bottom edge up to the top of the controls

protected:
  void doLayout(Renderer& renderer) override;
  void doArrange(Renderer& renderer, const LayoutRect& rect) override;
  void doInvalidateGpuResources(Renderer& renderer) override;
  void doRebindRenderer(Renderer& renderer) override { m_renderer = &renderer; }

private:
  void buildStage();
  void buildTitle();
  void buildTools();
  void buildSave();
  void buildPicker();
  void buildControls();
  void buildParts();
  PhotoDial* addDial(PhotoDial::Look look, std::function<Step(Step, float)> with);
  PhotoTile* addTile(PhotoTile::Look look, std::function<void()> onPress);

  // A change made of many small ones (a drag) is one step to undo.
  void begin();
  void end();
  void change(Step next);
  void once(const std::function<Step(Step)>& edit);
  void undo();
  void redo();
  void turn(int quarters);
  void mirror();
  void automatic();
  void noColor();
  void chooseLook(int look);
  void reset();
  void setShape(Shape shape, bool upright);
  void pressShape(Shape shape, bool upright);
  void show(Group group);
  void syncInk();

  // The parts.
  using Picking = PhotoPartsBar::Picking;
  using MaskPtr = photo_parts::MaskPtr;
  [[nodiscard]] bool grading() const { return !marking() && !removing() && m_session->group != Group::Crop; } // Light, Color or Looks
  [[nodiscard]] photo_edit::Grade& gradeOf(photo_edit::Recipe& recipe) const; // the light that the sliders act on
  [[nodiscard]] photo_edit::Grade gradeNow() const { return gradeOf(m_session->now.recipe); }
  [[nodiscard]] const photo_edit::Part* partNow() const;
  void choosePart(int part);
  void pick(Picking picking);
  void withEdges(std::function<void()> then);
  void everythingElse();
  void removePart();
  void hoverPart(float x, float y);
  void askThing(); // for what lies under the pointer
  void pressPart(float x, float y);
  void brush(float x, float y);
  void endBrush();
  // Takes what was pressed or brushed into the parts as the present picking says.
  void take(std::function<photo_edit::Mask()> found);
  void syncParts();
  void syncMarked();
  void paintParts(Renderer& renderer, bool fresh);
  void paintThumbs(Renderer& renderer);
  [[nodiscard]] std::shared_ptr<const photo_parts::Cover> coverOf(const MaskPtr& mask);
  [[nodiscard]] photo_edit::Point toUntouched(float x, float y) const; // 0 to 1 each way; from this node
  [[nodiscard]] bool onPhoto(float x, float y) const;

  // Taking things out (photo_editor_remove.cpp).
  using PatchPtr = photo_edit::PatchPtr;
  [[nodiscard]] bool removing() const { return m_session->group == Group::Remove; }
  [[nodiscard]] const photo_edit::Picture& picture(); // the preview as it is now, with what stands in place of what went
  const photo_edit::Picture& beyond(); // the same of the session's `beyond`
  [[nodiscard]] float brushNow() const { return removing() ? m_session->eraser : kBrush; }
  [[nodiscard]] int patchAt(photo_edit::Point at) const; // 0 to 1 each way; -1 = none there
  [[nodiscard]] int patchNow() const;                    // what Try again and Bring back are for; -1 = nothing went
  [[nodiscard]] bool goneAlready(const photo_edit::Mask& mask) const;
  void takeOut(photo_edit::Mask what);
  void tryAgain();
  void bringBack();
  void fillNext();
  void setFilled(const PatchPtr& patch, const PatchPtr& instead);
  void patchesChanged();
  void buildRemove();
  void syncRemove();
  [[nodiscard]] std::optional<photo_edit::Mask> goingMask() const;

  // The zoom.
  void wireZoom(InputArea& area);
  bool pan(const InputArea::PointerData& data);           // true when the press or the release moves the photo
  bool doubleClicked(const InputArea::PointerData& data); // which then went between the whole photo and its own size
  [[nodiscard]] bool handled() const; // the crop's handles show and can be taken
  [[nodiscard]] bool zoomed() const { return !m_zoom.fits() && m_zoom.target() > m_zoom.fitScale() * 1.001F; }
  [[nodiscard]] bool canZoom() const { return m_session->ready && m_session->group != Group::Crop && m_photoRect.width > 0.0F; }
  void zoomTo(float scale, float x, float y);
  void zoomBy(float steps); // about the middle
  void sharpen(Renderer& renderer);
  [[nodiscard]] bool marking() const { return m_session->group == Group::Draw || m_session->group == Group::Hide; }
  void saveMenu();
  void ask(Ask what);
  void before(bool held);
  void nudgeCrop(float dx, float dy, bool size);
  void refresh();
  void syncControls();
  void showValues();

  [[nodiscard]] bool live() const;
  [[nodiscard]] std::vector<TextureHandle*> ownTextures();
  [[nodiscard]] static bool changedIn(Group group, const photo_edit::Recipe& recipe);
  [[nodiscard]] photo_edit::Grade autoGrade();
  [[nodiscard]] float ratio(const Step& step) const;
  [[nodiscard]] photo_edit::Recipe framedAt(const Step& step, float degrees) const;
  [[nodiscard]] photo_edit::Grip gripAt(float x, float y, bool& on) const;
  void paint(Renderer& renderer);
  void layoutStage(Renderer& renderer);
  void layoutBars(Renderer& renderer);
  void layoutCells(Renderer& renderer, std::size_t group, float top);

  float m_scale;
  Host m_host;
  std::shared_ptr<Session> m_session;
  Renderer* m_renderer = nullptr;

  // The untouched photo in one texture under both pictures. Its light is worked out as it is drawn (photo_shader.h), so
  // a step of a control sends no pixels.
  photo_edit::Picture m_turned; // the preview after its turns and mirror
  photo_edit::Picture m_turnedBeyond;
  std::optional<std::pair<int, bool>> m_turnedFor;
  std::vector<PatchPtr> m_turnedWith;
  TextureHandle m_small{}; // the same photo for the strips and tiles
  TextureHandle m_hazy{};  // and blurred, for Blur
  TextureHandle m_ofPart{}; // the chosen part under the whole photo's light, for the strips and tiles
  std::array<TextureHandle, 2> m_covers{}; // of the parts, four in each
  TextureHandle m_marked{}; // what is being chosen
  std::array<TextureHandle, photo_edit::kMostParts> m_thumbs{};
  int m_turnedCount = 0; // its changes
  TextureHandle m_texture{};
  TextureHandle m_beyond{};      // a raw photo's values past the ones in m_texture
  TextureHandle m_smallBeyond{}; // and in m_small
  bool m_painted = false; // the texture holds m_turned
  std::optional<photo_edit::Grade> m_autoLight; // what Auto gives this photo, or its chosen part
  std::pair<MaskPtr, photo_edit::Grade> m_autoFor; // the part and the light under it

  ZoomPan m_zoom;
  bool m_panning = false;
  bool m_pinching = false;
  float m_panX = 0.0F;
  float m_panY = 0.0F;
  std::chrono::steady_clock::time_point m_clickedAt{};
  // The photo's own pixels over what a zoom shows; the texture under it is only kPreviewPx long.
  struct Sharp {
    photo_parts::Bounds region; // of the turned photo
    int turns = 0;
    bool mirror = false;
    float scale = 0.0F; // screen pixels per photo pixel it was made for
    std::vector<PatchPtr> patches;
    const std::uint8_t* pixels = nullptr; // it was made from
    photo_edit::Picture picture;
    photo_edit::Picture beyond;
  };
  std::shared_ptr<Sharp> m_sharp;
  bool m_sharpening = false;
  bool m_sharpPainted = false;
  TextureHandle m_sharpTexture{};
  TextureHandle m_sharpBeyond{};
  std::array<TextureHandle, 2> m_sharpCovers{};
  TextureShaderNode* m_sharpNode = nullptr;

  // Choosing a part.
  std::vector<std::pair<MaskPtr, std::shared_ptr<const photo_parts::Cover>>> m_known; // the covers of the masks in use
  std::vector<MaskPtr> m_coversFor;
  MaskPtr m_thing;      // under the pointer
  float m_thingX = 0.0F; // where it was asked for
  float m_thingY = 0.0F;
  bool m_asking = false;
  bool m_taking = false; // a press or a stroke is being worked out
  bool m_waiting = false; // a press for the finder
  bool m_missed = false;  // there was no thing under the last press
  float m_pointerX = 0.0F;
  float m_pointerY = 0.0F;
  bool m_pointerIn = false;
  std::shared_ptr<photo_edit::Mask> m_stroke; // under the brush now
  bool m_pressed = false;
  std::vector<photo_edit::Point> m_early; // of a stroke, before the photo's edges are worked out
  int m_pointed = -1; // the part whose picture the pointer is on
  std::vector<std::function<void()>> m_onEdges;

  // What is to go, in turn; the first is being filled.
  struct Going {
    std::uint64_t id = 0;
    MaskPtr mask;
    PatchPtr again; // another filling for this place
  };
  std::vector<Going> m_going;
  std::uint64_t m_goingId = 0;
  bool m_filling = false;
  bool m_unfilled = false; // the last place had too little around it
  std::vector<std::pair<PatchPtr, PatchPtr>> m_filled; // done while something else was being changed
  std::optional<Ask> m_askLater;                       // Save was pressed before the last place, or the raw file, was done
  std::vector<PatchPtr> m_patchesFor;
  bool m_makingEdges = false;
  bool m_markedDirty = true;
  std::vector<std::pair<MaskPtr, photo_edit::Grade>> m_thumbsFor; // the strips' part first, then every part
  std::pair<int, bool> m_thumbsTurn;
  Box* m_brushRing = nullptr;
  Box* m_brushDark = nullptr;
  PhotoPartsBar* m_partsBar = nullptr;
  float m_capsuleAlpha = 0.0F;
  Flex* m_zoomBar = nullptr;
  Button* m_zoomText = nullptr;
  bool m_before = false; // held: the photo without its light and its tilt

  Node* m_photoClip = nullptr; // the stage; a tilted photo is wider than it
  TextureShaderNode* m_outside = nullptr; // the whole photo, faint
  Node* m_cropClip = nullptr;
  TextureShaderNode* m_inside = nullptr; // the part that stays
  Box* m_frame = nullptr;
  std::array<Box*, 4> m_grid{};
  std::array<Box*, 24> m_marks{}; // 12 dark edges, then 12 white bars
  Flex* m_chip = nullptr;
  Label* m_chipText = nullptr;
  InputArea* m_area = nullptr;
  Box* m_cropRing = nullptr;
  LayoutRect m_photoRect; // the upright photo in this node's coordinates
  LayoutRect m_cropRect;
  float m_noteX = 0.0F; // of the words in Hide, unscaled px
  float m_perPixel = 1.0F; // logical px per photo pixel

  Flex* m_title = nullptr;
  Flex* m_titleText = nullptr;
  Label* m_name = nullptr;
  Label* m_note = nullptr;
  Button* m_cancel = nullptr;
  Flex* m_picker = nullptr; // the groups
  std::array<Button*, kGroups> m_groups{};
  std::array<Box*, kGroups> m_dots{}; // over a group that changed the photo
  Flex* m_tools = nullptr;
  Button* m_undo = nullptr;
  Button* m_redo = nullptr;
  Button* m_beforeButton = nullptr;
  Flex* m_saveBar = nullptr;
  Button* m_save = nullptr;
  Button* m_saveMore = nullptr;
  Node* m_saveLine = nullptr;
  Flex* m_bar = nullptr;
  std::array<Box*, 2> m_lines{}; // between two kinds of controls
  Flex* m_level = nullptr; // under the straighten ruler
  PhotoDial* m_straighten = nullptr;
  std::vector<PhotoDial*> m_dials; // the strips
  std::vector<PhotoTile*> m_tiles;
  PhotoTile* m_autoTile = nullptr;
  PhotoTile* m_noColor = nullptr;
  std::array<PhotoTile*, photo_edit::kLooks.size()> m_looks{};
  PhotoDial* m_strength = nullptr;
  struct ShapeTile {
    PhotoTile* tile;
    Shape shape;
    bool upright;
  };
  std::vector<ShapeTile> m_shapes;
  struct ToolTile {
    PhotoTile* tile;
    PhotoInk::Kind kind;
  };
  std::vector<ToolTile> m_drawTools; // of Draw and of Hide
  std::vector<PhotoTile*> m_inks;
  PhotoDial* m_size = nullptr;
  PhotoDial* m_eraser = nullptr;
  PhotoTile* m_tryAgain = nullptr;
  PhotoTile* m_bringBack = nullptr;
  Flex* m_removeWords = nullptr;
  Label* m_removeHow = nullptr;
  Label* m_hideNote = nullptr;
  Label* m_hideMore = nullptr;
  PhotoInk* m_ink = nullptr;
  std::array<std::vector<Node*>, kGroups> m_cells; // the bar's controls, in the order of kCells

  Step m_from; // where the running change began
  bool m_changing = false;
  bool m_dragging = false;
  std::string m_geometry; // as last logged, for the E2E tests
  photo_edit::Grip m_grip;
  float m_pressX = 0.0F;
  float m_pressY = 0.0F;
  const void* m_keyedOn = nullptr; // the control the last key step was on
  std::chrono::steady_clock::time_point m_keyedAt{};
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
