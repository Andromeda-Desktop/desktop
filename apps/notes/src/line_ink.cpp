#include "line_ink.h"

#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "tokens/check.h"
#include "tokens/note.h"
#include "ui/controls/box.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <cmath>

namespace notes {

  std::string chipText(const desk::notes::When& when, std::chrono::year_month_day today, const when::Clock& clock) {
    return when::words(when, today, clock, i18n::tr("notes.page.today"));
  }

  float chipWidth(Renderer& renderer, const std::string& text, float scale) {
    TextFont font;
    font.weight = FontWeight::SemiBold;
    font.features = "tnum";
    return std::ceil(renderer.measureText(text, Tokens::typeFootnote.size * scale, font).width)
        + 2.0F * Tokens::componentNoteChipPadding * scale;
  }

  void paintChip(Renderer& renderer, Box& back, Label& label, const std::string& text, bool due, float width,
                 float scale) {
    const float height = Tokens::componentNoteChipHeight * scale;
    back.setFill(due ? colorSpecFromRole(ColorRole::Warning,
                                         isResolvedLightTheme() ? Tokens::componentNoteDueTintLight
                                                                : Tokens::componentNoteDueTintDark)
                     : colorSpecFromRole(ColorRole::Fill2));
    back.setFrameSize(width, height);
    back.setRadius(Style::pillRadius(width, height));
    label.setFontSize(Tokens::typeFootnote.size * scale);
    label.setFontWeight(FontWeight::SemiBold);
    label.setFontFeatures("tnum");
    label.setColor(colorSpecFromRole(due ? ColorRole::WarningText : ColorRole::Label2));
    (void)label.setText(text);
    label.measure(renderer);
  }

  void paintCheck(Renderer& renderer, Box& ring, Glyph& tick, bool done, float scale) {
    const float size = Tokens::componentCheckSize * scale;
    ring.setFrameSize(size, size);
    ring.setRadius(Style::pillRadius(size, size));
    ring.setFill(done ? colorSpecFromRole(ColorRole::Accent) : clearColorSpec());
    if (done) {
      ring.setBorder(clearColorSpec(), 0.0F);
    } else {
      ring.setBorder(colorSpecFromRole(ColorRole::Label3), Tokens::componentNoteCheckStroke * scale);
    }
    tick.setGlyph("check");
    tick.setVisible(done);
    tick.setGlyphSize(Tokens::spaceP12 * scale);
    tick.setColor(colorSpecFromRole(ColorRole::OnAccent));
    tick.measure(renderer);
    tick.setPosition(std::round((size - tick.width()) * 0.5F), std::round((size - tick.height()) * 0.5F));
  }

  ColorSpec highlightFill() { return colorSpecFromRole(ColorRole::Accent, Tokens::componentNoteHighlight); }

  float lineAtTextSize(float line, float textScale) { return std::ceil(line * textScale / 4.0F - 0.001F) * 4.0F; }

  float noteRow(float textScale) {
    return lineAtTextSize(Tokens::typeReading.line, textScale) + Tokens::componentNoteRow - Tokens::typeReading.line;
  }

} // namespace notes
