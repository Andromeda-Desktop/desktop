#pragma once

#include "render/core/texture_handle.h"
#include "render/scene/node.h"
#include "ui/controls/context_menu.h"
#include "ui/files/photo_dial.h"
#include "ui/files/photo_edit.h"
#include "ui/files/photo_ink.h"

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
class InputArea;
class Label;
class Renderer;
class TextureShaderNode;
struct KeyboardEvent;

// The Gallery's photo edits (rulebook 9.17): the photo keeps its place, the crop's handles and the straighten ruler stay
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
  enum class Group : std::uint8_t { Crop, Light, Color, Looks, Draw, Hide };
  static constexpr std::size_t kGroups = 6;

  struct Step {
    photo_edit::Recipe recipe;
    // The crop as people set it: straightening shrinks the shown one, and straightening back gives this one again.
    photo_edit::Recipe framed;
    Shape shape = Shape::Free;
    bool upright = false;
    bool operator==(const Step&) const = default;
  };

  // One photo being edited. It outlives the node, which the window builds again on every theme or scale change.
  struct Session {
    std::filesystem::path path;
    bool ready = false; // the pixels are here; until then the Gallery's own picture shows
    bool busy = false;  // being saved
    Goes goes = Goes::Here;
    photo_edit::Size size;       // of the whole upright photo
    photo_edit::Picture preview; // the same, untouched, at most kPreviewPx on its longer side
    photo_edit::Recipe opened;   // what the file on disk holds
    Step now;
    Group group = Group::Light;
    PhotoInk::Brush brush;
    std::vector<Step> undo;
    std::vector<Step> redo;
    std::shared_ptr<const void> source; // the host's own

    [[nodiscard]] bool changed() const { return now.recipe != opened; }
  };

  static constexpr int kPreviewPx = 2048;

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
  [[nodiscard]] bool marking() const { return m_session->group == Group::Draw || m_session->group == Group::Hide; }
  void saveMenu();
  void ask(Ask what);
  void before(bool held);
  void nudgeCrop(float dx, float dy, bool size);
  void refresh();
  void syncControls();
  void showValues();

  [[nodiscard]] bool live() const;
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
  std::optional<std::pair<int, bool>> m_turnedFor;
  TextureHandle m_small{}; // the same photo for the strips and tiles
  TextureHandle m_hazy{};  // and blurred, for Blur
  int m_turnedCount = 0; // its changes
  TextureHandle m_texture{};
  bool m_painted = false; // the texture holds m_turned
  std::optional<photo_edit::Grade> m_autoLight; // what Auto gives this photo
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
