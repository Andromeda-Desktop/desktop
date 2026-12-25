#pragma once

#include "canvas_view.h"
#include "core/input/cursor_shape.h"
#include "markup/annotation_document.h"
#include "painter.h"
#include "render/scene/input_area.h"
#include "shot.h"

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <variant>

class AppWindow;
class Box;
class Image;
class Input;
class Node;

namespace markup_app {

  // The picture with its marks and its background, and everything done to it with the pointer and the keys. The marks
  // are the document's; this keeps only what is being done right now.
  class Canvas {
  public:
    struct Hooks {
      // After every change: undo, the tool, the selection, the size of the result.
      std::function<void()> changed;
    };

    Canvas(AppWindow& window, Painter& painter, Hooks hooks);
    Canvas(const Canvas&) = delete;
    Canvas& operator=(const Canvas&) = delete;

    // `width` x `height` with room for the tools at the bottom.
    [[nodiscard]] std::unique_ptr<Node> build(float width, float height, float toolsRoom);
    void setShot(Shot* shot);

    [[nodiscard]] markup::AnnotationTool tool() const noexcept { return m_tool; }
    // Finishes a text and a crop that are open.
    void setTool(markup::AnnotationTool tool);
    // Of the selected mark, else of what the tool draws next.
    [[nodiscard]] markup::AnnotationColor color() const;
    void setColor(markup::AnnotationColor color);
    // 1 is the usual size.
    [[nodiscard]] double size() const;
    // Without `done` more of the same change follows, and one undo takes all of it back.
    void setSize(double size, bool done);

    [[nodiscard]] bool canUndo() const;
    [[nodiscard]] bool canRedo() const;
    void undo();
    void redo();
    [[nodiscard]] bool hasSelection() const noexcept { return m_selected.has_value(); }
    void removeSelection();
    [[nodiscard]] bool typing() const noexcept { return m_typing.has_value(); }
    // Before the picture is handed over.
    void finishTyping();
    // Ends what the pointer or the keyboard is in the middle of, and keeps it.
    void settle();
    // The look changed.
    void refresh();
    // The size of the result in picture pixels.
    [[nodiscard]] markup::FrameLayout resultSize() const;
    // Keys that no command and no text field took.
    bool key(std::uint32_t sym, std::uint32_t modifiers);
    void setShift(bool held) noexcept { m_shift = held; }

  private:
    struct Draw {
      markup::AnnotationPoint from;
      bool opened = false;
    };
    struct Move {
      std::size_t mark = 0;
      markup::AnnotationPoint last;
      double startX = 0.0;
      double startY = 0.0;
      bool moved = false;
    };
    struct DragHandle {
      std::size_t mark = 0;
      std::size_t handle = 0;
      bool moved = false;
    };
    struct CropNew {
      markup::AnnotationPoint from;
      std::optional<markup::AnnotationRect> before;
      bool opened = false;
    };
    struct CropMove {
      markup::AnnotationPoint from;
      markup::AnnotationRect start;
      bool opened = false;
    };
    struct CropHandle {
      std::size_t handle = 0;
      std::optional<markup::AnnotationRect> before;
      bool opened = false;
    };
    struct Typing {
      bool isNew = false;
      std::optional<std::string> before;
      bool opened = false;
    };
    using Gesture = std::variant<std::monostate, Draw, Move, DragHandle, CropNew, CropMove, CropHandle>;

    void press(const InputArea::PointerData& data);
    void motion(const InputArea::PointerData& data);
    void release();
    // Whatever else happens to the marks while the button is down ends the drag first: it knows its mark by its place
    // in the list.
    void endGesture();
    void cancel();
    void drawTo(markup::AnnotationPoint point);
    void hover(double x, double y);
    void setCursor(CursorShape shape);

    [[nodiscard]] bool cropping() const noexcept { return m_tool == markup::AnnotationTool::Crop; }
    [[nodiscard]] markup::AnnotationRect cropNow() const;
    // The handle under a point of the canvas.
    [[nodiscard]] std::optional<std::size_t> handleAt(double x, double y) const;
    // A mark that this tool picks up at a point of the canvas, instead of drawing.
    [[nodiscard]] std::optional<std::size_t> markAt(double x, double y) const;
    void select(std::optional<std::size_t> mark);
    void type(std::size_t mark, bool isNew);
    void placeCaret();
    void place();
    // Where a drawing goes, as it was when the drawing began.
    struct Place {
      CanvasView view;
      double corner = 0.0; // picture pixels
      bool bare = false;
      bool cropping = false;
    };
    void paint();
    void painted(Painter::Painted painted, const Place& place);
    void placeDrawing(const Place& place);
    void placeHandles();
    void changed();
    [[nodiscard]] double width(markup::AnnotationTool tool) const;

    AppWindow& m_window;
    Painter& m_painter;
    Hooks m_hooks;
    Shot* m_shot = nullptr;
    CanvasView m_view;
    float m_width = 0.0F;
    float m_height = 0.0F;
    float m_toolsRoom = 0.0F;

    markup::AnnotationTool m_tool = markup::AnnotationTool::Arrow;
    markup::AnnotationColor m_ink;
    markup::AnnotationColor m_marker;
    double m_size = 1.0;
    std::optional<std::size_t> m_selected;
    Gesture m_gesture;
    std::optional<Typing> m_typing;
    bool m_sizing = false;
    bool m_shift = false;
    std::uint32_t m_lastPress = 0;
    std::optional<std::size_t> m_lastMark;

    // What is on the screen; it lags the view by a drawing.
    std::shared_ptr<const markup::Picture> m_framePicture;
    std::optional<std::pair<Painter::Painted, Place>> m_painted;

    // The scene's own; a rebuild makes them anew.
    InputArea* m_area = nullptr;
    Image* m_frame = nullptr;
    Image* m_picture = nullptr;
    std::array<Box*, 4> m_dim{};
    Box* m_outline = nullptr;
    std::array<Box*, kCropHandles> m_handles{};
    Box* m_caret = nullptr;
    Input* m_input = nullptr;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };

} // namespace markup_app
