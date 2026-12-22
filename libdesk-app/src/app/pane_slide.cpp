#include "app/pane_slide.h"

#include "ui/controls/flex.h"
#include "ui/style.h"

void showPaneWidth(const SlidingPane& pane, float laid, float shown, float headerLead, bool contentMoves) {
  const bool rtl = Style::rtl();
  const float room = shown - laid;
  pane.pane->showFrameSize(shown, pane.pane->height());
  if (pane.header != nullptr) {
    pane.header->showFrameSize(shown, pane.header->height());
    const float leading = rtl ? room - headerLead : headerLead;
    const float trailing = rtl ? 0.0F : room;
    bool atEnd = false;
    for (const auto& child : pane.header->children()) {
      // The row's own background is visible and outside the layout; it follows the frame.
      if (child->visible() && !child->participatesInLayout()) {
        continue;
      }
      atEnd = atEnd || child.get() == pane.trail;
      child->setTranslation(atEnd ? trailing : leading, 0.0F);
    }
  }
  pane.holder->showFrameSize(shown, pane.holder->height());
  for (const auto& child : pane.holder->children()) {
    child->setTranslation(contentMoves && rtl ? room : 0.0F, 0.0F);
  }
}
