#include "canvas.h"

#include "app/app_window.h"
#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "markup/annotation_raster.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/image.h"
#include "ui/controls/input.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace markup_app {

  using markup::Annotation;
  using markup::AnnotationColor;
  using markup::AnnotationPoint;
  using markup::AnnotationRect;
  using markup::AnnotationTool;

  namespace {

    constexpr AnnotationColor kRed{.r = 1.0F, .g = 0.353F, .b = 0.314F};
    constexpr AnnotationColor kYellow{.r = 1.0F, .g = 0.80F, .b = 0.22F};

    // Canvas pixels before the ui scale.
    constexpr double kGrab = 10.0;     // around a handle
    constexpr double kNear = 6.0;      // around a mark
    constexpr double kDragStart = 3.0; // a press that moves less is a click
    constexpr float kHandle = 12.0F;
    constexpr double kDoubleMs = 400.0;
    // Units.
    constexpr double kLeastCrop = 12.0;
    constexpr double kLeastShape = 4.0;

    double length(AnnotationPoint a, AnnotationPoint b) { return std::hypot(a.x - b.x, a.y - b.y); }

    void setRect(Node* node, const AnnotationRect& rect) {
      node->setPosition(static_cast<float>(rect.x), static_cast<float>(rect.y));
      node->setSize(std::max(0.0F, static_cast<float>(rect.width)), std::max(0.0F, static_cast<float>(rect.height)));
    }

    // One that covers what is under it while it is drawn, so it is not made where another mark lies.
    bool freehand(AnnotationTool tool) { return tool == AnnotationTool::Brush || tool == AnnotationTool::Highlighter; }

  } // namespace

  Canvas::Canvas(AppWindow& window, Painter& painter, Hooks hooks)
      : m_window(window), m_painter(painter), m_hooks(std::move(hooks)), m_ink(kRed), m_marker(kYellow) {}

  // ---- the scene ---------------------------------------------------------------------------------------------------

  std::unique_ptr<Node> Canvas::build(float width, float height, float toolsRoom) {
    m_width = width;
    m_height = height;
    m_toolsRoom = toolsRoom;
    const float s = m_window.uiScale();
    auto area = ui::inputArea({
        .out = &m_area,
        .cursorShape = CursorShape::Crosshair,
        .width = width,
        .height = height,
        .onMotion = [this](const InputArea::PointerData& data) { motion(data); },
        .onPress =
            [this](const InputArea::PointerData& data) {
              if (data.pressed) {
                press(data);
              } else {
                release();
              }
            },
    });
    area->setOnCancel([this] { cancel(); });
    area->addChild(ui::image({.out = &m_frame, .fit = ImageFit::Stretch, .visible = false}));
    area->addChild(ui::image({.out = &m_picture, .fit = ImageFit::Stretch, .visible = false}));
    for (Box*& dim : m_dim) {
      area->addChild(ui::box({.out = &dim, .fill = colorSpecFromRole(ColorRole::Scrim), .visible = false}));
    }
    area->addChild(
        ui::box({
            .out = &m_outline,
            .border = fixedColorSpec(rgba(1.0F, 1.0F, 1.0F, 0.9F)),
            .borderWidth = 1.5F * s,
            .visible = false,
        })
    );
    for (Box*& handle : m_handles) {
      area->addChild(
          ui::box({
              .out = &handle,
              .fill = fixedColorSpec(rgba(1.0F, 1.0F, 1.0F, 1.0F)),
              .border = colorSpecFromRole(ColorRole::Accent),
              .borderWidth = 2.0F * s,
              .radius = kHandle * 0.5F * s,
              .width = kHandle * s,
              .height = kHandle * s,
              .visible = false,
          })
      );
    }
    area->addChild(ui::box({.out = &m_caret, .fill = colorSpecFromRole(ColorRole::OnAccent), .visible = false}));
    // It takes the keys and the input method for a text that is typed; the mark shows the text.
    area->addChild(
        ui::input({
            .out = &m_input,
            .frameVisible = false,
            .opacity = 0.0F,
            .visible = false,
            .onChange =
                [this](const std::string& text) {
                  Annotation* mark = m_typing.has_value() && m_selected ? m_shot->document.at(*m_selected) : nullptr;
                  if (mark == nullptr || mark->text == text) {
                    return;
                  }
                  if (!m_typing->opened) {
                    m_shot->document.beginInteraction();
                    m_typing->opened = true;
                    mark = m_shot->document.at(*m_selected);
                  }
                  mark->text = text;
                  m_shot->document.touch();
                  changed();
                },
            .onSubmit = [this](const std::string&) { finishTyping(); },
            .onKeyEvent =
                [this](std::uint32_t sym, std::uint32_t) {
                  if (sym == XKB_KEY_Escape) {
                    finishTyping();
                    return true;
                  }
                  // The caret may move after this.
                  DeferredCall::callLaterIfAlive(m_alive, [this] { placeCaret(); });
                  return false;
                },
            .onFocusLoss = [this] { finishTyping(); },
        })
    );
    m_input->setHitTestVisible(false);
    m_framePicture.reset();
    if (auto was = std::exchange(m_painted, std::nullopt); was.has_value()) {
      painted(std::move(was->first), was->second);
    }
    refresh();
    return area;
  }

  void Canvas::setShot(Shot* shot) {
    settle();
    m_selected.reset();
    m_shot = shot;
    m_painted.reset();
    changed();
  }

  void Canvas::refresh() {
    if (m_shot == nullptr || m_area == nullptr) {
      return;
    }
    place();
    paint();
  }

  void Canvas::changed() {
    refresh();
    if (m_hooks.changed) {
      m_hooks.changed();
    }
  }

  markup::FrameLayout Canvas::resultSize() const {
    if (m_shot == nullptr) {
      return {};
    }
    const AnnotationRect part = m_shot->document.crop().value_or(m_shot->whole());
    return markup::layoutFrame(
        static_cast<int>(std::lround(part.width * m_shot->unit)),
        static_cast<int>(std::lround(part.height * m_shot->unit)), frameFor(m_shot->look, m_shot->unit)
    );
  }

  AnnotationRect Canvas::cropNow() const { return m_shot->document.crop().value_or(m_shot->whole()); }

  void Canvas::place() {
    const float s = m_window.uiScale();
    const Size room{.width = m_width, .height = std::max(1.0F, m_height - m_toolsRoom)};
    // A picture pixel is never larger than a pixel of the ui, so nothing looks blurred by us.
    m_view = placeResult(
        room, cropping() ? m_shot->whole() : cropNow(), m_shot->unit,
        cropping() ? markup::AnnotationFrame{} : frameFor(m_shot->look, m_shot->unit), s
    );
    // As the drawing, the handles wait for its new place.
    if (!m_painted.has_value() || m_painted->second.view.picture == m_view.picture) {
      placeHandles();
    }
  }

  // Of the crop, or of what is selected.
  void Canvas::placeHandles() {
    const float s = m_window.uiScale();
    const Annotation* mark = m_selected.has_value() ? m_shot->document.at(*m_selected) : nullptr;
    std::vector<AnnotationPoint> handles;
    std::optional<AnnotationRect> outline;
    if (cropping()) {
      const AnnotationRect crop = m_view.toCanvas(cropNow());
      outline = crop;
      handles.assign_range(cropHandles(crop));
      const AnnotationRect& all = m_view.picture;
      const double right = all.x + all.width;
      const double bottom = all.y + all.height;
      setRect(m_dim[0], {.x = all.x, .y = all.y, .width = all.width, .height = crop.y - all.y});
      setRect(
          m_dim[1], {.x = all.x, .y = crop.y + crop.height, .width = all.width, .height = bottom - crop.y - crop.height}
      );
      setRect(m_dim[2], {.x = all.x, .y = crop.y, .width = crop.x - all.x, .height = crop.height});
      setRect(
          m_dim[3], {.x = crop.x + crop.width, .y = crop.y, .width = right - crop.x - crop.width, .height = crop.height}
      );
    } else if (mark != nullptr && !std::holds_alternative<Draw>(m_gesture)) {
      for (const AnnotationPoint& handle : markup::annotationHandles(*mark)) {
        handles.push_back(m_view.toCanvas(handle));
      }
      if (handles.empty() && !m_typing) {
        AnnotationRect box = m_view.toCanvas(markup::annotationBounds(*mark));
        const double gap = 4.0 * s;
        outline = {
            .x = box.x - gap, .y = box.y - gap, .width = box.width + (2.0 * gap), .height = box.height + (2.0 * gap)
        };
      }
    }
    for (Box* dim : m_dim) {
      dim->setVisible(cropping());
    }
    m_outline->setVisible(outline.has_value());
    if (outline.has_value()) {
      setRect(m_outline, *outline);
      m_outline->setRadius(cropping() ? 0.0F : Style::scaledRadius(Tokens::radiusR8, s));
    }
    for (std::size_t i = 0; i < m_handles.size(); ++i) {
      m_handles[i]->setVisible(i < handles.size());
      if (i < handles.size()) {
        const double side = kHandle * s;
        setRect(
            m_handles[i],
            {.x = handles[i].x - (side / 2.0), .y = handles[i].y - (side / 2.0), .width = side, .height = side}
        );
      }
    }
    placeCaret();
    m_window.invalidate();
  }

  void Canvas::placeCaret() {
    const Annotation* mark = m_typing && m_selected.has_value() ? m_shot->document.at(*m_selected) : nullptr;
    m_caret->setVisible(mark != nullptr);
    if (mark == nullptr) {
      return;
    }
    const AnnotationRect label = m_view.toCanvas(markup::measureText(*mark));
    Annotation before = *mark;
    before.text = mark->text.substr(0, std::min(m_input->caret(), mark->text.size()));
    const AnnotationRect part = m_view.toCanvas(markup::measureText(before));
    Annotation none = *mark;
    none.text.clear();
    const double side = m_view.toCanvas(markup::measureText(none)).width / 2.0;
    const float s = m_window.uiScale();
    const double height = label.height * 0.62;
    setRect(
        m_caret,
        {.x = part.x + part.width - side,
         .y = label.y + ((label.height - height) / 2.0),
         .width = 2.0 * s,
         .height = height}
    );
    const AnnotationColor& ink = mark->stroke;
    const bool dark = (0.299F * ink.r) + (0.587F * ink.g) + (0.114F * ink.b) > 0.62F;
    // An empty text has no label yet to stand on.
    m_caret->setFill(
        mark->text.empty() ? rgba(ink.r, ink.g, ink.b, 1.0F) : (dark ? rgba(0, 0, 0, 1) : rgba(1, 1, 1, 1))
    );
    setRect(m_input, label);
    m_window.invalidate();
  }

  // Where the drawing goes. It moves together with its new pixels: a shadow drawn for another place would show.
  void Canvas::placeDrawing(const Place& place) {
    const CanvasView& view = place.view;
    setRect(m_frame, view.frame);
    setRect(m_picture, view.picture);
    m_frame->setRadius(
        place.cropping || place.bare ? 0.0F : Style::scaledRadius(Tokens::radiusR12, m_window.uiScale())
    );
    m_picture->setRadius(
        place.cropping ? 0.0F
                       : static_cast<float>(std::min(
                             place.corner * view.scale, std::min(view.picture.width, view.picture.height) / 2.0
                         ))
    );
    // A white picture ends somewhere on a white page.
    m_picture->setBorder(
        colorSpecFromRole(ColorRole::Separator), place.bare && !place.cropping ? m_window.uiScale() : 0.0F
    );
    m_frame->setVisible(m_framePicture != nullptr && !place.cropping);
  }

  void Canvas::paint() {
    const float density =
        m_window.surface() != nullptr ? m_window.surface()->renderTarget().renderer().renderScale() : 1.0F;
    Painter::View view{
        .picture = m_shot->picture,
        .marks = m_shot->document.annotations(),
        .part = m_view.part,
        .unit = m_shot->unit,
        .frame = cropping() ? markup::AnnotationFrame{} : frameFor(m_shot->look, m_shot->unit),
        .scale = std::min(1.0, m_view.scale * density),
    };
    const Place place{
        .view = m_view, .corner = view.frame.corner, .bare = m_shot->look.background == 0, .cropping = cropping()
    };
    m_painter.show(std::move(view), [this, place, alive = std::weak_ptr<int>(m_alive)](Painter::Painted result) {
      if (!alive.expired()) {
        painted(std::move(result), place);
      }
    });
  }

  void Canvas::painted(Painter::Painted result, const Place& place) {
    if (m_picture == nullptr || result.picture.width == 0) {
      return;
    }
    m_window.updateInPlace([&](Renderer& renderer) {
      const auto show = [&](Image* image, const markup::Picture& picture) {
        image->setSourceRaw(
            renderer, picture.rgba.data(), picture.rgba.size(), picture.width, picture.height, picture.width * 4,
            PixmapFormat::RGBA
        );
      };
      show(m_picture, result.picture);
      m_picture->setVisible(true);
      if (result.frame != m_framePicture) {
        m_framePicture = result.frame;
        if (m_framePicture != nullptr) {
          show(m_frame, *m_framePicture);
        }
      }
      placeDrawing(place);
    });
    m_painted.emplace(std::move(result), place);
    if (place.view.picture == m_view.picture) {
      placeHandles();
      m_window.invalidate();
    }
  }

  // ---- tools -------------------------------------------------------------------------------------------------------

  void Canvas::setTool(AnnotationTool tool) {
    settle();
    m_selected.reset();
    m_tool = tool;
    setCursor(tool == AnnotationTool::Text ? CursorShape::Text : CursorShape::Crosshair);
    changed();
  }

  double Canvas::width(AnnotationTool tool) const {
    switch (tool) {
    case AnnotationTool::Text:
      return 18.0 * m_size;
    case AnnotationTool::Numbering:
      return 30.0 * m_size;
    case AnnotationTool::Highlighter:
      return 24.0 * m_size;
    case AnnotationTool::Blur:
      return 32.0;
    default:
      return 5.0 * m_size;
    }
  }

  AnnotationColor Canvas::color() const {
    if (const Annotation* mark = m_selected && m_shot != nullptr ? m_shot->document.at(*m_selected) : nullptr) {
      return mark->stroke;
    }
    return m_tool == AnnotationTool::Highlighter ? m_marker : m_ink;
  }

  void Canvas::setColor(AnnotationColor color) {
    endGesture();
    Annotation* mark = m_selected ? m_shot->document.at(*m_selected) : nullptr;
    const AnnotationTool tool = mark != nullptr ? mark->tool : m_tool;
    (tool == AnnotationTool::Highlighter ? m_marker : m_ink) = color;
    if (mark != nullptr && mark->stroke != color) {
      const bool joined = m_typing.has_value() && m_typing->opened;
      if (!joined) {
        m_shot->document.beginInteraction();
        mark = m_shot->document.at(*m_selected);
      } else {
        m_typing->before.reset();
      }
      mark->stroke = color;
      m_shot->document.touch();
      if (!joined) {
        m_shot->document.endInteraction();
      }
    }
    changed();
  }

  double Canvas::size() const {
    if (const Annotation* mark = m_selected && m_shot != nullptr ? m_shot->document.at(*m_selected) : nullptr) {
      return mark->width / (width(mark->tool) / m_size);
    }
    return m_size;
  }

  void Canvas::setSize(double size, bool done) {
    endGesture();
    Annotation* mark = m_selected ? m_shot->document.at(*m_selected) : nullptr;
    if (mark != nullptr && mark->tool != AnnotationTool::Blur) {
      const double next = width(mark->tool) / m_size * size;
      if (mark->width != next) {
        if (!m_sizing && !m_shot->document.interactionOpen()) {
          m_shot->document.beginInteraction();
          m_sizing = true;
          mark = m_shot->document.at(*m_selected);
        } else if (m_typing.has_value() && m_typing->opened) {
          m_typing->before.reset();
        }
        mark->width = next;
        m_shot->document.touch();
      }
    }
    m_size = size;
    if (done && std::exchange(m_sizing, false)) {
      m_shot->document.endInteraction();
    }
    changed();
  }

  bool Canvas::canUndo() const { return m_shot != nullptr && m_shot->document.canUndo(); }
  bool Canvas::canRedo() const { return m_shot != nullptr && m_shot->document.canRedo(); }

  void Canvas::undo() {
    settle();
    m_selected.reset();
    if (m_shot->document.undo()) {
      changed();
    }
  }

  void Canvas::redo() {
    settle();
    m_selected.reset();
    if (m_shot->document.redo()) {
      changed();
    }
  }

  void Canvas::removeSelection() {
    endGesture();
    if (!m_selected.has_value() || m_typing) {
      return;
    }
    m_shot->document.beginInteraction();
    m_shot->document.erase(*m_selected);
    m_shot->document.renumber();
    m_shot->document.endInteraction();
    select(std::nullopt);
  }

  void Canvas::select(std::optional<std::size_t> mark) {
    m_selected = mark;
    changed();
  }

  // ---- text --------------------------------------------------------------------------------------------------------

  void Canvas::type(std::size_t mark, bool isNew) {
    const std::string text = m_shot->document.at(mark)->text;
    m_typing =
        Typing{.isNew = isNew, .before = isNew ? std::nullopt : std::optional<std::string>{text}, .opened = isNew};
    m_selected = mark;
    m_input->setVisible(true);
    m_input->setValue(text);
    if (!isNew) {
      m_input->selectAll();
    }
    changed();
    m_window.input().setFocus(m_input->inputArea());
  }

  void Canvas::settle() {
    endGesture();
    finishTyping();
  }

  void Canvas::finishTyping() {
    auto typing = std::exchange(m_typing, std::nullopt);
    if (!typing.has_value()) {
      return;
    }
    const Annotation* mark = m_selected ? m_shot->document.at(*m_selected) : nullptr;
    const bool empty = mark == nullptr || mark->text.empty();
    if (empty && typing->isNew) {
      m_shot->document.discardInteraction();
      m_selected.reset();
    } else if (typing->opened) {
      if (empty && mark != nullptr) {
        m_shot->document.erase(*m_selected);
        m_selected.reset();
        m_shot->document.endInteraction();
      } else if (!typing->isNew && typing->before.has_value() && mark->text == *typing->before) {
        m_shot->document.discardInteraction();
      } else {
        m_shot->document.endInteraction();
      }
    }
    if (m_input != nullptr) {
      m_input->setVisible(false);
      if (m_input->inputArea()->focused()) {
        m_window.input().setFocus(nullptr);
      }
    }
    changed();
  }

  // ---- the pointer -------------------------------------------------------------------------------------------------

  std::optional<std::size_t> Canvas::handleAt(double x, double y) const {
    std::vector<AnnotationPoint> handles;
    if (cropping()) {
      handles.assign_range(cropHandles(m_view.toCanvas(cropNow())));
    } else if (const Annotation* mark = m_selected ? m_shot->document.at(*m_selected) : nullptr) {
      for (const AnnotationPoint& handle : markup::annotationHandles(*mark)) {
        handles.push_back(m_view.toCanvas(handle));
      }
    }
    const double reach = kGrab * m_window.uiScale();
    for (std::size_t i = 0; i < handles.size(); ++i) {
      if (length(handles[i], {.x = x, .y = y}) <= reach) {
        return i;
      }
    }
    return std::nullopt;
  }

  std::optional<std::size_t> Canvas::markAt(double x, double y) const {
    const auto hit =
        m_shot->document.hitTest(m_view.toMarks(x, y), kNear * m_window.uiScale() / std::max(m_view.perUnit(), 0.001));
    if (!hit.has_value() || hit == m_selected) {
      return hit;
    }
    // Lines are drawn over other marks, and most marks are placed on what is blurred.
    const bool blur = m_shot->document.annotations()[*hit].tool == AnnotationTool::Blur;
    return freehand(m_tool) || (blur && m_tool != AnnotationTool::Blur) ? std::nullopt : hit;
  }

  void Canvas::setCursor(CursorShape shape) {
    if (m_area != nullptr && m_area->cursorShape() != shape) {
      m_area->setCursorShape(shape);
    }
  }

  void Canvas::hover(double x, double y) {
    const CursorShape draw = m_tool == AnnotationTool::Text ? CursorShape::Text : CursorShape::Crosshair;
    if (const auto handle = handleAt(x, y); handle.has_value()) {
      constexpr std::array kCrop{CursorShape::NwseResize, CursorShape::NsResize,   CursorShape::NeswResize,
                                 CursorShape::EwResize,   CursorShape::NwseResize, CursorShape::NsResize,
                                 CursorShape::NeswResize, CursorShape::EwResize};
      setCursor(cropping() ? kCrop[*handle] : CursorShape::Grab);
    } else if (cropping()) {
      const AnnotationRect crop = m_view.toCanvas(cropNow());
      const bool inside = m_shot->document.crop().has_value()
          && x > crop.x
          && x < crop.x + crop.width
          && y > crop.y
          && y < crop.y + crop.height;
      setCursor(inside ? CursorShape::Move : CursorShape::Crosshair);
    } else {
      setCursor(markAt(x, y).has_value() ? CursorShape::Move : draw);
    }
  }

  void Canvas::press(const InputArea::PointerData& data) {
    if (m_shot == nullptr) {
      return;
    }
    // The canvas has the keys whenever no control has them.
    if (!m_typing.has_value()) {
      m_window.input().setFocus(nullptr);
    }
    const double x = data.localX;
    const double y = data.localY;
    const AnnotationPoint at = m_view.toMarks(x, y);
    const bool again = data.time - m_lastPress <= kDoubleMs;
    m_lastPress = data.time;
    const auto handle = handleAt(x, y);
    if (cropping()) {
      const auto crop = m_shot->document.crop();
      if (handle.has_value()) {
        m_gesture = CropHandle{.handle = *handle, .before = crop};
        return;
      }
      if (crop.has_value()
          && at.x > crop->x
          && at.x < crop->x + crop->width
          && at.y > crop->y
          && at.y < crop->y + crop->height) {
        m_gesture = CropMove{.from = at, .start = *crop};
      } else {
        m_gesture = CropNew{.from = at, .before = crop};
      }
      return;
    }
    if (m_typing) {
      const AnnotationRect label = m_view.toCanvas(markup::measureText(*m_shot->document.at(*m_selected)));
      if (x >= label.x && x <= label.x + label.width && y >= label.y && y <= label.y + label.height) {
        return;
      }
      // A press elsewhere ends the text and starts nothing new.
      finishTyping();
      select(std::nullopt);
      return;
    }
    if (handle.has_value()) {
      m_gesture = DragHandle{.mark = *m_selected, .handle = *handle};
      return;
    }
    if (const auto mark = markAt(x, y); mark.has_value()) {
      const bool twice = again && m_lastMark == mark;
      m_lastMark = mark;
      if (twice && m_shot->document.annotations()[*mark].tool == AnnotationTool::Text) {
        type(*mark, false);
        return;
      }
      m_gesture = Move{.mark = *mark, .last = at, .startX = x, .startY = y};
      setCursor(CursorShape::Move);
      select(mark);
      return;
    }
    m_lastMark.reset();
    // A press beside a selected mark lets go of it; the same press may already draw.
    m_selected.reset();
    if (m_tool == AnnotationTool::Text) {
      m_shot->document.beginInteraction();
      const double font = width(m_tool);
      m_shot->document.push(
          {.tool = m_tool, .width = font, .stroke = m_ink, .points = {{.x = at.x, .y = at.y + (font * 0.36)}}}
      );
      type(m_shot->document.annotations().size() - 1, true);
      return;
    }
    if (m_tool == AnnotationTool::Numbering) {
      m_shot->document.beginInteraction();
      m_shot->document.push({.tool = m_tool, .width = width(m_tool), .stroke = m_ink, .points = {at}});
      m_shot->document.renumber();
      const std::size_t mark = m_shot->document.annotations().size() - 1;
      // It follows the pointer until the button is let go, and one undo takes it away.
      m_gesture = Move{.mark = mark, .last = at, .startX = x, .startY = y, .moved = true};
      select(mark);
      return;
    }
    m_gesture = Draw{.from = at};
    changed();
  }

  void Canvas::drawTo(AnnotationPoint point) {
    Draw& draw = std::get<Draw>(m_gesture);
    markup::AnnotationDocument& document = m_shot->document;
    if (!draw.opened) {
      draw.opened = true;
      document.beginInteraction();
      document.push({
          .tool = m_tool,
          .width = width(m_tool),
          .stroke = m_tool == AnnotationTool::Highlighter ? m_marker : m_ink,
          .points = {draw.from, draw.from},
      });
    }
    Annotation& mark = *document.active();
    if (m_tool == AnnotationTool::Highlighter
        && (mark.points.size() == 2 || m_shift)
        && (m_shift || std::abs(point.y - draw.from.y) < mark.width * 0.6)) {
      // Along a line of text the hand is never quite level.
      mark.points = {draw.from, {.x = point.x, .y = draw.from.y}};
    } else if (freehand(m_tool)) {
      const std::size_t count = mark.points.size();
      if (length(mark.points.back(), point) * m_view.perUnit() < 1.0) {
        return;
      }
      if (count >= 3
          && markup::canSimplifyPoint(
              mark.points[count - 2], mark.points[count - 1], point, 0.25 / std::max(m_view.perUnit(), 0.001)
          )) {
        mark.points.back() = point;
      } else {
        mark.points.push_back(point);
      }
    } else {
      const bool straight = m_tool == AnnotationTool::Arrow || m_tool == AnnotationTool::Line;
      mark.points.back() = !m_shift ? point
          : straight                ? markup::snapAngle45(draw.from, point)
                                    : markup::snapSquare(draw.from, point);
    }
    document.touch();
    refresh();
  }

  void Canvas::motion(const InputArea::PointerData& data) {
    if (m_shot == nullptr) {
      return;
    }
    const double x = data.localX;
    const double y = data.localY;
    const AnnotationPoint at = m_view.toMarks(x, y);
    markup::AnnotationDocument& document = m_shot->document;
    if (std::holds_alternative<std::monostate>(m_gesture)) {
      hover(x, y);
    } else if (const auto* draw = std::get_if<Draw>(&m_gesture)) {
      const double start = kDragStart * m_window.uiScale();
      if (draw->opened || length(m_view.toCanvas(draw->from), {.x = x, .y = y}) >= start) {
        drawTo(at);
      }
    } else if (auto* move = std::get_if<Move>(&m_gesture)) {
      if (!move->moved) {
        if (std::hypot(x - move->startX, y - move->startY) < kDragStart * m_window.uiScale()) {
          return;
        }
        document.beginInteraction();
        move->moved = true;
      }
      document.offset(move->mark, at.x - move->last.x, at.y - move->last.y);
      move->last = at;
      refresh();
    } else if (auto* drag = std::get_if<DragHandle>(&m_gesture)) {
      if (!std::exchange(drag->moved, true)) {
        document.beginInteraction();
      }
      document.moveHandle(drag->mark, drag->handle, at);
      refresh();
    } else if (auto* fresh = std::get_if<CropNew>(&m_gesture)) {
      if (const auto crop = cropBetween(fresh->from, at, m_shot->whole(), kLeastCrop);
          crop.has_value() && *crop != cropNow()) {
        if (!std::exchange(fresh->opened, true)) {
          document.beginInteraction(markup::AnnotationDocument::Undoes::MarksAndCrop);
        }
        document.setCrop(crop);
        changed();
      }
    } else if (auto* cropMove = std::get_if<CropMove>(&m_gesture)) {
      const AnnotationRect next =
          moveCrop(cropMove->start, at.x - cropMove->from.x, at.y - cropMove->from.y, m_shot->whole());
      if (next != cropNow()) {
        if (!std::exchange(cropMove->opened, true)) {
          document.beginInteraction(markup::AnnotationDocument::Undoes::MarksAndCrop);
        }
        document.setCrop(next);
        changed();
      }
    } else if (auto* cropHandle = std::get_if<CropHandle>(&m_gesture)) {
      const AnnotationRect next = moveCropHandle(cropNow(), cropHandle->handle, at, m_shot->whole(), kLeastCrop);
      if (next != cropNow()) {
        if (!std::exchange(cropHandle->opened, true)) {
          document.beginInteraction(markup::AnnotationDocument::Undoes::MarksAndCrop);
        }
        document.setCrop(next);
        changed();
      }
    }
  }

  void Canvas::release() {
    if (m_shot == nullptr) {
      return;
    }
    markup::AnnotationDocument& document = m_shot->document;
    const Gesture gesture = std::exchange(m_gesture, std::monostate{});
    if (const auto* draw = std::get_if<Draw>(&gesture); draw != nullptr && draw->opened) {
      const Annotation& mark = document.annotations().back();
      if (!freehand(m_tool) && length(mark.points.front(), mark.points.back()) < kLeastShape) {
        document.discardInteraction();
      } else {
        document.endInteraction();
        // It can be set right at once.
        if (!freehand(m_tool)) {
          m_selected = document.annotations().size() - 1;
        }
      }
      changed();
    } else if (const auto* move = std::get_if<Move>(&gesture)) {
      if (move->moved) {
        document.endInteraction();
        changed();
      }
    } else if (const auto* drag = std::get_if<DragHandle>(&gesture)) {
      if (drag->moved) {
        document.endInteraction();
        changed();
      }
    } else if (cropping() && !std::holds_alternative<std::monostate>(gesture)) {
      bool opened = false;
      std::optional<AnnotationRect> before;
      if (const auto* fresh = std::get_if<CropNew>(&gesture)) {
        opened = fresh->opened;
        before = fresh->before;
      } else if (const auto* cropMove = std::get_if<CropMove>(&gesture)) {
        opened = cropMove->opened;
        before = cropMove->start;
      } else if (const auto* cropHandle = std::get_if<CropHandle>(&gesture)) {
        opened = cropHandle->opened;
        before = cropHandle->before;
      }
      if (!opened) {
        return;
      }
      const auto crop = document.crop();
      const AnnotationRect whole = m_shot->whole();
      if (crop.has_value() && crop->width >= whole.width - 0.5 && crop->height >= whole.height - 0.5) {
        document.setCrop(std::nullopt);
      }
      if (document.crop() == before) {
        document.discardInteraction();
      } else {
        document.endInteraction();
      }
      changed();
    }
  }

  void Canvas::endGesture() {
    if (!std::holds_alternative<std::monostate>(m_gesture)) {
      release();
    }
  }

  // The button was taken away from us: what was being done does not count.
  void Canvas::cancel() {
    if (m_shot == nullptr || std::holds_alternative<std::monostate>(m_gesture)) {
      return;
    }
    if (m_shot->document.interactionOpen()) {
      m_shot->document.discardInteraction();
      m_selected.reset();
    }
    m_gesture = std::monostate{};
    changed();
  }

  bool Canvas::key(std::uint32_t sym, std::uint32_t modifiers) {
    if (m_shot == nullptr || m_typing.has_value() || m_window.input().focusedArea() != nullptr) {
      return false;
    }
    if (sym == XKB_KEY_Escape) {
      if (!std::holds_alternative<std::monostate>(m_gesture)) {
        cancel();
        return true;
      }
      if (cropping()) {
        setTool(AnnotationTool::Arrow);
        return true;
      }
      if (m_selected.has_value()) {
        select(std::nullopt);
        return true;
      }
      return false;
    }
    if (cropping() && (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter)) {
      setTool(AnnotationTool::Arrow);
      return true;
    }
    if (!m_selected.has_value()) {
      return false;
    }
    if (sym == XKB_KEY_Delete || sym == XKB_KEY_BackSpace) {
      removeSelection();
      return true;
    }
    const double step = (modifiers & KeyMod::Shift) != 0U ? 10.0 : 1.0;
    const AnnotationPoint by = sym == XKB_KEY_Left ? AnnotationPoint{.x = -step}
        : sym == XKB_KEY_Right                     ? AnnotationPoint{.x = step}
        : sym == XKB_KEY_Up                        ? AnnotationPoint{.y = -step}
        : sym == XKB_KEY_Down                      ? AnnotationPoint{.y = step}
                                                   : AnnotationPoint{};
    if (by.x == 0.0 && by.y == 0.0) {
      return false;
    }
    endGesture();
    m_shot->document.beginInteraction();
    m_shot->document.offset(*m_selected, by.x, by.y);
    m_shot->document.endInteraction();
    changed();
    return true;
  }

} // namespace markup_app
