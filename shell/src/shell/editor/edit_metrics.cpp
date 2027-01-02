#include "shell/editor/edit_metrics.h"

#include "design_tokens.h"
#include "tokens/desktop_edit.h"

#include <algorithm>

namespace desktop_edit {
  namespace {

    using desktop_widgets::WidgetBox;

    float within(float value, float low, float high) { return std::clamp(value, low, std::max(low, high)); }

  } // namespace

  EditMetrics EditMetrics::at(float scale) {
    return {
        .close = Tokens::componentDesktopEditClose * scale,
        .closeRoundInset = Tokens::componentDesktopEditCloseRoundInset * scale,
        .ringGap = Tokens::componentDesktopEditRingGap * scale,
        .panelGap = Tokens::componentDesktopEditPanelGap * scale,
        .panelHeight = Tokens::componentDesktopEditPanelHeight * scale,
        .buttonHeight = Tokens::componentDesktopEditButtonHeight * scale,
        .segment = Tokens::componentDesktopEditSegment * scale,
        .edge = Tokens::componentDesktopEditEdge * scale,
        .searchWidth = Tokens::componentDesktopEditSearchWidth * scale,
        .chipGap = Tokens::componentDesktopEditChipGap * scale,
        .previewHeight = Tokens::componentDesktopEditPreviewHeight * scale,
        .previewGap = Tokens::componentDesktopEditPreviewGap * scale,
        .captionGap = Tokens::componentDesktopEditCaptionGap * scale,
        .captionHeight = Tokens::spaceP16 * scale,
        .styleWidth = Tokens::componentDesktopEditStyleWidth * scale,
    };
  }

  CornerRects cornerRects(
      const WidgetBox& widget, float radius, float screenWidth, float screenHeight, bool rtl, const EditMetrics& m
  ) {
    const bool round = radius * 2.0F >= std::min(widget.width, widget.height) - 1.0F;
    const float inset = round ? m.closeRoundInset : 0.0F;
    const auto at = [&](float x, float y) {
      return WidgetBox{
          within(x - m.close * 0.5F, 0.0F, screenWidth - m.close),
          within(y - m.close * 0.5F, 0.0F, screenHeight - m.close), m.close, m.close
      };
    };
    const float right = widget.x + widget.width - inset;
    return {
        .remove = at(rtl ? right : widget.x + inset, widget.y + inset),
        .resize = at(right, widget.y + widget.height - inset),
    };
  }

} // namespace desktop_edit
