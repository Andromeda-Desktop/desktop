#pragma once

#include "render/core/texture_handle.h"
#include "render/scene/node.h"
#include "ui/files/photo_edit.h"
#include "ui/files/photo_marks.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class Box;
class Button;
class Input;
class InputArea;
class Renderer;
class TextureShaderNode;
struct KeyboardEvent;

// What lies on the photo in the editor: the marks, each in a texture of its own, and the pointer that draws, takes, moves
// and shapes them (rulebook 9.17).
class PhotoInk final : public Node {
public:
  using Mark = photo_edit::Mark;
  using Kind = photo_edit::Mark::Kind;
  using Point = photo_edit::Point;

  // What the next mark is drawn with. The session keeps it.
  struct Brush {
    Kind draw = Kind::Pen;
    Kind hide = Kind::Blur;
    std::uint32_t ink = 0xFFFFFF;
    float line = 0.005F; // in lengths of the photo's longer side
    float text = 0.04F;
  };

  enum class Mode : std::uint8_t { Off, Draw, Hide };

  struct Host {
    std::function<void()> begin; // of one step to undo
    std::function<void(std::vector<Mark>)> change;
    std::function<void()> end;
    std::function<void()> picked; // another mark is chosen, or none
    std::function<void(InputArea*)> focus;
  };

  // Where the photo stands in this node: the visible part, the photo's middle, its longer side and its tilt.
  struct Place {
    LayoutRect crop;
    Point middle;
    float longer = 1.0F;
    float degrees = 0.0F;
  };

  PhotoInk(float scale, Host host, Brush& brush);
  ~PhotoInk() override;

  [[nodiscard]] InputArea& area() { return *m_area; }
  void setMode(Mode mode);
  void setTool(Kind kind);
  void setInk(std::uint32_t ink);
  void setThickness(float size); // of a line, or of a text's letters
  [[nodiscard]] float sizeNow() const; // of the chosen mark, or of the next one
  [[nodiscard]] Kind kindNow() const;
  [[nodiscard]] std::uint32_t inkNow() const;

  void setPlace(const Place& place);
  void setMarks(const std::vector<Mark>& marks);
  // The turned photo, for what a blur shows; `version` counts its changes.
  void setPhoto(const photo_edit::Picture* photo, int version);
  void setRecipe(const photo_edit::Recipe& recipe); // its light, and what of the photo it leaves to see
  void setShown(bool shown); // false: the photo as it was

  // Ends a text being typed and keeps it.
  void finishText();
  bool onKey(const KeyboardEvent& event);
  void appendGeometry(std::string& out) const;
  void dropTextures(Renderer& renderer);

protected:
  void doLayout(Renderer& renderer) override;

private:
  struct Shown {
    Mark mark;
    photo_marks::View view;
    int photo = 0;
    photo_edit::Recipe from; // of a blur
    photo_edit::Recipe light; // that is in a blur's pixels
    TextureHandle texture{};
    TextureShaderNode* node = nullptr;
    photo_marks::Area area;
  };
  struct Typing {
    int index = -1; // of the text being changed; -1 = a new one
    Mark mark;
    Point left; // where its line begins, halfway up: typing goes on from there
  };
  enum class Hold : std::uint8_t { None, Draw, Move, Corner };

  [[nodiscard]] Point toPhoto(float x, float y) const;
  [[nodiscard]] Point toNode(Point p) const;
  [[nodiscard]] bool hiding() const { return m_mode == Mode::Hide; }
  [[nodiscard]] Kind tool() const { return hiding() ? m_brush->hide : m_brush->draw; }
  [[nodiscard]] bool freehand() const { return m_mode == Mode::Draw && (m_brush->draw == Kind::Pen || m_brush->draw == Kind::Marker); }
  [[nodiscard]] std::vector<Point> handles() const; // of the chosen mark, in this node
  void press(float x, float y);
  void motion(float x, float y);
  void release();
  void hover(float x, float y);
  void shape(Mark& mark, Point p) const; // the chosen mark with its held handle at p
  void pick(int index);
  void remove();
  void type(int index, Mark mark);
  void placeText(Mark& mark) const;
  void commit(std::vector<Mark> marks);
  void layoutMarks(Renderer& renderer);
  void layoutHandles();
  void layoutText(Renderer& renderer);

  float m_scale;
  Host m_host;
  Brush* m_brush;
  Renderer* m_renderer = nullptr;
  Mode m_mode = Mode::Off;
  Place m_place;
  std::vector<Mark> m_marks;
  photo_edit::Recipe m_light; // the light of the whole photo and of its parts, and the turns the parts go by
  photo_edit::Recipe m_shows; // the crop, the tilt and the hidden parts: a blur is made from what these leave
  const photo_edit::Picture* m_photo = nullptr;
  int m_photoVersion = 0;

  Node* m_clip = nullptr;
  std::vector<Shown> m_shown;
  Node* m_frame = nullptr; // turned about its middle
  Box* m_frameDark = nullptr;
  Box* m_frameLine = nullptr;
  std::array<Box*, 4> m_dots{};
  Button* m_remove = nullptr;
  InputArea* m_area = nullptr;
  Input* m_input = nullptr;

  int m_chosen = -1;
  Hold m_hold = Hold::None;
  std::size_t m_handle = 0;
  Point m_pressed;     // on the photo
  Point m_pressedNode; // in this node
  bool m_moved = false;
  Mark m_from;
  std::optional<Typing> m_typing;
  int m_lastText = -1; // the text of the last press, for a double click
  std::int64_t m_lastPress = 0;
};
