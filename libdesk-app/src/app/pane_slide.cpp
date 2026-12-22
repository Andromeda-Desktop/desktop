#include "app/pane_slide.h"

#include "ui/controls/flex.h"
#include "ui/style.h"

namespace {
  // Moves the children of `row`; `trail` (may be null) trails with all after it even when no child before it grows.
  void slideRow(Flex& row, float leading, float trailing, const Node* trail) {
    bool atEnd = row.justify() == FlexJustify::End;
    for (const auto& child : row.children()) {
      // The row's own background is visible and outside the layout; it follows the frame.
      if (child->visible() && !child->participatesInLayout()) {
        continue;
      }
      auto* inner = !atEnd && child->visible() && child->flexGrow() > 0.0F ? dynamic_cast<Flex*>(child.get()) : nullptr;
      atEnd = atEnd || (child.get() == trail && inner == nullptr);
      child->setTranslation(atEnd ? trailing : leading, 0.0F);
      if (inner != nullptr) {
        slideRow(*inner, 0.0F, trailing - leading, nullptr);
        atEnd = true;
      }
    }
  }
} // namespace

void slideRow(Flex& row, float leading, float trailing) { slideRow(row, leading, trailing, nullptr); }

void showPaneWidth(const SlidingPane& pane, float laid, float shown, float headerLead, PaneContent content) {
  const bool rtl = Style::rtl();
  const float room = shown - laid;
  pane.pane->showFrameSize(shown, pane.pane->height());
  if (pane.header != nullptr) {
    pane.header->showFrameSize(shown, pane.header->height());
    slideRow(*pane.header, rtl ? room - headerLead : headerLead, rtl ? 0.0F : room, pane.trail);
  }
  pane.holder->showFrameSize(shown, pane.holder->height());
  const float shift = content == PaneContent::Centred ? room / 2.0F : content == PaneContent::Leading && rtl ? room : 0.0F;
  for (const auto& child : pane.holder->children()) {
    child->setTranslation(shift, 0.0F);
  }
}
