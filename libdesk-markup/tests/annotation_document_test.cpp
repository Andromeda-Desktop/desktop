#include "markup/annotation_document.h"

#include <cmath>
#include <cstdio>
#include <print>
#include <string>

namespace {

  bool expect(bool condition, const char* message) {
    if (!condition) {
      std::println(stderr, "annotation_document_test: {}", message);
      return false;
    }
    return true;
  }

  markup::Annotation brush(double x, double y) {
    return markup::Annotation{
        .tool = markup::AnnotationTool::Brush,
        .width = 6.0,
        .stroke = {.r = 1.0F, .g = 0.0F, .b = 0.0F, .a = 1.0F},
        .fill = {.r = 0.0F, .g = 0.0F, .b = 0.0F, .a = 0.0F},
        .points = {{.x = x, .y = y}},
        .text = {},
    };
  }

  markup::Annotation shape(markup::AnnotationTool tool, double x0, double y0, double x1, double y1) {
    return markup::Annotation{
        .tool = tool,
        .width = 6.0,
        .stroke = {.r = 1.0F, .g = 0.0F, .b = 0.0F, .a = 1.0F},
        .fill = {.r = 0.0F, .g = 0.0F, .b = 0.0F, .a = 0.0F},
        .points = {{.x = x0, .y = y0}, {.x = x1, .y = y1}},
        .text = {},
    };
  }

  markup::Annotation numbering(double x, double y, std::string label) {
    return markup::Annotation{
        .tool = markup::AnnotationTool::Numbering,
        .width = 32.0,
        .stroke = {.r = 1.0F, .g = 0.0F, .b = 0.0F, .a = 1.0F},
        .fill = {.r = 0.0F, .g = 0.0F, .b = 0.0F, .a = 0.0F},
        .points = {{.x = x, .y = y}},
        .text = std::move(label),
    };
  }

} // namespace

int main() {
  bool ok = true;

  {
    // One gesture is one undo step: undo restores the pre-gesture list, redo
    // re-applies it.
    markup::AnnotationDocument doc;
    doc.beginInteraction();
    doc.push(brush(10.0, 10.0));
    doc.endInteraction();
    doc.beginInteraction();
    doc.push(brush(20.0, 20.0));
    doc.endInteraction();

    ok = expect(doc.annotations().size() == 2, "two gestures leave two annotations") && ok;
    ok = expect(doc.undo(), "undo reports a step was applied") && ok;
    ok = expect(doc.annotations().size() == 1, "undo restores the pre-gesture list") && ok;
    ok = expect(doc.redo(), "redo reports a step was applied") && ok;
    ok = expect(doc.annotations().size() == 2, "redo re-applies the undone gesture") && ok;

    ok = expect(doc.undo(), "second undo applies") && ok;
    ok = expect(doc.canRedo(), "redo is available right after an undo") && ok;
    doc.beginInteraction();
    doc.push(brush(30.0, 30.0));
    doc.endInteraction();
    ok = expect(!doc.canRedo(), "a new gesture after undo drops the redo branch") && ok;
  }

  {
    // A cancelled gesture leaves no trace and no undo step.
    markup::AnnotationDocument doc;
    doc.beginInteraction();
    doc.push(brush(5.0, 5.0));
    doc.discardInteraction();
    ok = expect(doc.annotations().empty(), "discardInteraction removes the pushed annotation") && ok;
    ok = expect(!doc.canUndo(), "a discarded gesture leaves no undo step") && ok;
  }

  {
    // An arrow is taken where it is drawn, on its bow, and its bounds hold the bow and the head.
    const markup::Annotation arrow = shape(markup::AnnotationTool::Arrow, 0.0, 100.0, 400.0, 100.0);
    const markup::AnnotationPoint bend = markup::arrowBend(arrow.points.front(), arrow.points.back());
    const markup::AnnotationPoint top{.x = 200.0, .y = (100.0 + bend.y) / 2.0};
    ok = expect(bend.y < 100.0, "an arrow bows up") && ok;
    ok = expect(markup::annotationIntersectsSegment(arrow, top, top, 2.0), "the bow of an arrow can be taken") && ok;
    const markup::AnnotationPoint straight{.x = 200.0, .y = 100.0};
    ok = expect(!markup::annotationIntersectsSegment(arrow, straight, straight, 2.0), "nothing is under the bow") && ok;
    const markup::AnnotationRect bounds = markup::annotationBounds(arrow);
    ok = expect(
             bounds.y < top.y && bounds.x + bounds.width > 400.0 + markup::arrowHead(arrow) - 1.0,
             "the bounds of an arrow hold all of it"
         )
        && ok;
  }

  {
    // The eraser removes what its swept segment touches and nothing else.
    markup::AnnotationDocument doc;
    doc.push(shape(markup::AnnotationTool::Line, 0.0, 0.0, 100.0, 100.0));
    doc.push(shape(markup::AnnotationTool::Rectangle, 400.0, 400.0, 450.0, 450.0));

    const std::size_t removed = doc.eraseAlong(
        markup::AnnotationPoint{.x = 48.0, .y = 48.0}, markup::AnnotationPoint{.x = 52.0, .y = 52.0}, 4.0
    );
    ok = expect(removed == 1, "eraseAlong removes the annotation under the swept segment") && ok;
    ok = expect(
             doc.annotations().size() == 1 && doc.annotations().front().tool == markup::AnnotationTool::Rectangle,
             "the untouched rectangle survives the erase"
         )
        && ok;

    // A rectangle is an outline, so its edge erases and its interior does not.
    ok = expect(
             doc.eraseAlong(
                 markup::AnnotationPoint{.x = 425.0, .y = 425.0}, markup::AnnotationPoint{.x = 426.0, .y = 425.0}, 4.0
             ) == 0,
             "sweeping the rectangle's interior erases nothing"
         )
        && ok;
    ok = expect(
             doc.eraseAlong(
                 markup::AnnotationPoint{.x = 400.0, .y = 425.0}, markup::AnnotationPoint{.x = 401.0, .y = 425.0}, 4.0
             ) == 1,
             "sweeping the rectangle's edge erases it"
         )
        && ok;
    ok = expect(doc.annotations().empty(), "the document is empty once both are erased") && ok;
  }

  {
    // Numbering labels stay 1..n after one is erased.
    markup::AnnotationDocument doc;
    doc.push(numbering(10.0, 10.0, "1"));
    doc.push(numbering(200.0, 200.0, "2"));
    doc.push(numbering(400.0, 400.0, "3"));
    doc.erase(0);
    doc.renumber();
    ok = expect(
             doc.annotations().size() == 2 && doc.annotations()[0].text == "1" && doc.annotations()[1].text == "2",
             "renumber relabels the remaining markers 1..n"
         )
        && ok;
  }

  {
    // Hit testing picks the annotation drawn last where two overlap.
    markup::AnnotationDocument doc;
    doc.push(shape(markup::AnnotationTool::Rectangle, 0.0, 0.0, 100.0, 100.0));
    doc.push(shape(markup::AnnotationTool::Rectangle, 0.0, 0.0, 100.0, 100.0));
    const auto hit = doc.hitTest(markup::AnnotationPoint{.x = 0.0, .y = 50.0}, 4.0);
    ok = expect(hit.has_value() && *hit == 1, "hitTest returns the topmost of two overlapping rectangles") && ok;

    const auto miss = doc.hitTest(markup::AnnotationPoint{.x = 50.0, .y = 50.0}, 4.0);
    ok = expect(!miss.has_value(), "a rectangle's interior is not part of its outline hitbox") && ok;
  }

  {
    // Shift-snapping locks a line to a 45 degree axis without changing its
    // length.
    const markup::AnnotationPoint start{.x = 0.0, .y = 0.0};
    const markup::AnnotationPoint raw{.x = 10.0, .y = 9.0};
    const markup::AnnotationPoint snapped = markup::snapAngle45(start, raw);
    ok = expect(std::abs(snapped.x - snapped.y) < 1e-6, "snapAngle45 lands on the diagonal") && ok;
    ok = expect(
             std::abs(std::hypot(snapped.x, snapped.y) - std::hypot(raw.x, raw.y)) < 1e-6,
             "snapAngle45 preserves the drag length"
         )
        && ok;

    const markup::AnnotationPoint square = markup::snapSquare(start, markup::AnnotationPoint{.x = -20.0, .y = 5.0});
    ok = expect(
             std::abs(square.x + 20.0) < 1e-6 && std::abs(square.y - 20.0) < 1e-6,
             "snapSquare takes the longer side and keeps each sign"
         )
        && ok;
  }

  {
    // History is bounded, so the oldest steps fall off instead of growing
    // without limit.
    markup::AnnotationDocument doc;
    for (std::size_t i = 0; i < markup::AnnotationDocument::kHistoryLimit + 10; ++i) {
      doc.beginInteraction();
      doc.push(brush(static_cast<double>(i), 0.0));
      doc.endInteraction();
    }
    std::size_t steps = 0;
    while (doc.undo()) {
      ++steps;
    }
    ok = expect(steps == markup::AnnotationDocument::kHistoryLimit, "undo history trims to its limit") && ok;
    ok = expect(doc.annotations().size() == 10, "the trimmed-away gestures stay applied") && ok;
  }

  {
    // Move offsets only the addressed annotation.
    markup::AnnotationDocument doc;
    doc.push(brush(10.0, 10.0));
    doc.push(brush(50.0, 50.0));
    doc.offset(0, 5.0, -3.0);
    ok = expect(
             doc.annotations()[0].points.front().x == 15.0
                 && doc.annotations()[0].points.front().y == 7.0
                 && doc.annotations()[1].points.front().x == 50.0,
             "offset moves one annotation and leaves the other"
         )
        && ok;
  }

  {
    // The crop rect is an export parameter, so it never appears in undo
    // history.
    markup::AnnotationDocument doc;
    doc.setCrop(markup::AnnotationRect{.x = 1.0, .y = 2.0, .width = 3.0, .height = 4.0});
    ok = expect(doc.crop().has_value(), "setCrop stores the rect") && ok;
    ok = expect(!doc.canUndo(), "setCrop records no undo step") && ok;
  }

  {
    // A stroke keeps only the points where it bends; it can still be grabbed
    // anywhere along it.
    markup::AnnotationDocument doc;
    markup::Annotation stroke = brush(0.0, 0.0);
    stroke.points.push_back({.x = 400.0, .y = 0.0});
    doc.push(stroke);
    ok = expect(doc.hitTest({.x = 200.0, .y = 2.0}, 2.0) == 0U, "a long straight stroke is hit in its middle") && ok;
    ok = expect(!doc.hitTest({.x = 200.0, .y = 20.0}, 2.0).has_value(), "and not beside it") && ok;
  }

  {
    // Handles: a corner or an end follows the pointer and the opposite one
    // stays.
    markup::AnnotationDocument doc;
    doc.push(shape(markup::AnnotationTool::Rectangle, 10.0, 20.0, 110.0, 70.0));
    doc.push(shape(markup::AnnotationTool::Arrow, 0.0, 0.0, 50.0, 50.0));
    doc.push(brush(5.0, 5.0));
    const auto corners = markup::annotationHandles(doc.annotations()[0]);
    ok = expect(corners.size() == 4 && corners[1].x == 110.0 && corners[1].y == 20.0, "a rectangle has four corners")
        && ok;
    ok = expect(markup::annotationHandles(doc.annotations()[1]).size() == 2, "an arrow has two ends") && ok;
    ok = expect(markup::annotationHandles(doc.annotations()[2]).empty(), "a stroke only moves") && ok;
    for (std::size_t handle = 0; handle < 4; ++handle) {
      markup::AnnotationDocument one;
      one.push(shape(markup::AnnotationTool::Blur, 10.0, 20.0, 110.0, 70.0));
      const auto before = markup::annotationHandles(one.annotations()[0]);
      one.moveHandle(0, handle, {.x = 200.0, .y = 300.0});
      const auto after = markup::annotationHandles(one.annotations()[0]);
      const std::size_t opposite = (handle + 2) % 4;
      ok = expect(after[handle].x == 200.0 && after[handle].y == 300.0, "the corner follows the pointer") && ok;
      ok = expect(
               after[opposite].x == before[opposite].x && after[opposite].y == before[opposite].y,
               "the opposite corner stays"
           )
          && ok;
    }
    doc.moveHandle(1, 1, {.x = 90.0, .y = 10.0});
    ok = expect(
             doc.annotations()[1].points.front().x == 0.0 && doc.annotations()[1].points.back().x == 90.0,
             "the end of an arrow moves and its start stays"
         )
        && ok;
    const auto generation = doc.generation();
    doc.moveHandle(1, 2, {.x = 1.0, .y = 1.0});
    doc.moveHandle(9, 0, {.x = 1.0, .y = 1.0});
    ok = expect(doc.generation() == generation, "a handle that is not there changes nothing") && ok;
  }

  {
    // The crop is undone only by an interaction that says so.
    markup::AnnotationDocument doc;
    doc.beginInteraction();
    doc.push(brush(1.0, 1.0));
    doc.endInteraction();
    doc.setCrop(markup::AnnotationRect{.x = 0.0, .y = 0.0, .width = 9.0, .height = 9.0});
    ok = expect(doc.undo() && doc.crop().has_value() && doc.annotations().empty(), "undoing a mark keeps the crop")
        && ok;
    ok = expect(doc.redo() && doc.annotations().size() == 1, "redo brings the mark back") && ok;
    doc.beginInteraction(markup::AnnotationDocument::Undoes::MarksAndCrop);
    doc.setCrop(markup::AnnotationRect{.x = 2.0, .y = 2.0, .width = 5.0, .height = 5.0});
    doc.endInteraction();
    ok = expect(doc.undo() && doc.crop()->width == 9.0, "undo brings the crop before back") && ok;
    ok = expect(doc.annotations().size() == 1, "and leaves the marks alone") && ok;
    ok = expect(doc.redo() && doc.crop()->width == 5.0, "redo crops again") && ok;
    doc.beginInteraction(markup::AnnotationDocument::Undoes::MarksAndCrop);
    doc.setCrop(std::nullopt);
    doc.discardInteraction();
    ok = expect(doc.crop().has_value() && doc.crop()->width == 5.0, "a dropped interaction changes no crop") && ok;
  }

  {
    // A mark changes its color and size in place, as one undo step.
    markup::AnnotationDocument doc;
    doc.push(brush(1.0, 1.0));
    doc.beginInteraction();
    doc.at(0)->width = 12.0;
    doc.touch();
    doc.endInteraction();
    ok = expect(
             doc.annotations()[0].width == 12.0 && doc.undo() && doc.annotations()[0].width == 6.0, "a change is undone"
         )
        && ok;
    ok = expect(doc.at(1) == nullptr, "no mark there") && ok;
    doc.push(brush(2.0, 2.0));
    ok = expect(doc.annotations()[0].seed != doc.annotations()[1].seed, "each mark has its own seed") && ok;
  }

  return ok ? 0 : 1;
}
