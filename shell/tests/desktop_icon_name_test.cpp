// The name under a desktop icon stays inside the room its cell keeps for it, so it never runs into the icon below:
// long names, names without a break, Nepali, and every text size and interface scale Settings offers.
#include "render/render_context.h"
#include "render/render_target.h"
#include "shell/desktop_layer/desktop_icon_name.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/builders.h"

#include <array>
#include <cmath>
#include <print>
#include <string>

TEST_MAIN(desktop_icon_name) {
  RenderContext context;
  context.initializeText();
  context.setTextFontFamily("Inter");

  constexpr std::array kNames = {
      "notes.txt",
      "Next Spotlight",
      "audience-report-2026-11-25-to-2026-12-24.pdf",
      "audiencereport20261125to20261224finalversionforprint.xlsx",
      "Quarterly report for the board, final version with comments 2026.pdf",
      "अन्तिम वर्षको परियोजना प्रस्ताव प्रतिवेदन २०८३ पुस.pdf",
      "काठमाडौंमहानगरपालिकाकार्यालयकोप्रतिवेदन.pdf",
      "รายงานการประชุมคณะกรรมการบริหารประจำปี.pdf",
  };
  for (const float textScale : {0.85F, 1.0F, 1.05F, 1.25F, 1.5F}) {
    context.setTextScale(textScale);
    for (const float uiScale : {0.8F, 1.0F, 1.25F, 1.5F, 2.0F}) {
      for (const float outputScale : {1.0F, 1.25F, 1.5F, 2.0F}) {
        ScaledRenderer grid(context, 1.0F); // the desktop measures its grid before a surface exists
        ScaledRenderer renderer(context, outputScale);
        const float room = std::ceil(desktop_icon_name::twoLineHeight(grid, uiScale));
        const float width = 84.0F * uiScale;
        for (const char* text : kNames) {
          auto name = ui::label(
              {.text = text,
               .fontSize = Style::fontSizeCaption * uiScale,
               .fontWeight = FontWeight::Medium,
               .maxWidth = width,
               .maxLines = 2,
               .textAlign = TextAlign::Center,
               .ellipsize = TextEllipsize::Middle}
          );
          desktop_icon_name::fit(*name, renderer, room);
          if (name->height() > room || name->width() > std::ceil(width)) {
            std::println(
                "text {} ui {} output {}: {}x{} in {}x{}: {}", textScale, uiScale, outputScale, name->width(),
                name->height(), width, room, text
            );
          }
          TEST_CHECK(name->height() <= room);
          TEST_CHECK(name->width() <= std::ceil(width));
        }
        // A short name shows whole; a long one says that it was cut, which is what gives its icon a tooltip.
        auto name = ui::label(
            {.text = kNames[0],
             .fontSize = Style::fontSizeCaption * uiScale,
             .fontWeight = FontWeight::Medium,
             .maxWidth = width,
             .maxLines = 2,
             .ellipsize = TextEllipsize::Middle}
        );
        desktop_icon_name::fit(*name, renderer, room);
        TEST_CHECK(!name->ellipsized());
        name->setText(kNames[2]);
        desktop_icon_name::fit(*name, renderer, room);
        TEST_CHECK(name->ellipsized());
      }
    }
  }
  return 0;
}
