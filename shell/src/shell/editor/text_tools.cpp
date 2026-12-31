#include "shell/editor/text_tools.h"

#include "design_tokens.h"
#include "i18n/i18n.h"
#include "shell/editor/clock_samples.h"
#include "tokens/desktop_clock.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <utility>

namespace editor {

  namespace {
    constexpr std::array<const char*, 3> kMaterials{"glass", "tint", "solid"};

    std::vector<const desktop_clock::Face*> textFonts(std::string_view text) {
      std::vector<const desktop_clock::Face*> fonts;
      for (const desktop_clock::Face& face : desktop_clock::wordFaces()) {
        if (desktop_clock::writes(face, text)) {
          fonts.push_back(&face);
        }
      }
      return fonts;
    }

    // Glass has the colours of the picture behind it; a colour of its own shows as a tint.
    void leaveGlass(WidgetSettings& settings) {
      if (desktop_clock::settingsFrom(settings).material == desktop_clock::Material::Glass) {
        settings.insert_or_assign("material", std::string("tint"));
      }
    }
  } // namespace

  Color accentInk() { return rgbaHex(Tokens::schemeDark.accentText); }

  ClockTools textTools(const desktop_clock::Settings& text, const PictureColours& inks, std::string note) {
    const desktop_clock::Face& face = desktop_clock::faceOf(text);
    ClockTools tools{.words = text.text, .note = std::move(note)};
    for (const desktop_clock::Face* each : textFonts(text.text)) {
      if (each == &face) {
        tools.font = static_cast<int>(tools.fonts.size());
      }
      tools.fonts.push_back({
          .name = i18n::tr("editor.text.fonts." + std::string(each->id)),
          .sample = sampleOf(*each, text.text),
      });
    }
    const auto set = [&tools](ClockSlider slider, float min, float max, float value) {
      tools.sliders[std::to_underlying(slider)] = {.min = min, .max = max, .value = std::clamp(value, min, max)};
    };
    if (face.weightMax > face.weightMin) {
      set(ClockSlider::Weight, static_cast<float>(face.weightMin), static_cast<float>(face.weightMax),
          static_cast<float>(text.weight > 0 ? text.weight : face.weight));
    }
    if (face.widthMax > face.widthMin) {
      set(ClockSlider::Width, static_cast<float>(face.widthMin), static_cast<float>(face.widthMax),
          static_cast<float>(text.width > 0 ? text.width : face.width));
    }
    set(ClockSlider::Size, Tokens::componentDesktopClockWordsMin, Tokens::componentDesktopClockSizeMax, text.size);
    // The line over Devanagari letters joins them; space between them would break it.
    if (!desktop_clock::hasDevanagari(text.text)) {
      set(ClockSlider::Spacing, static_cast<float>(desktop_clock::kSpacingMin),
          static_cast<float>(desktop_clock::kSpacingMax), static_cast<float>(text.spacing));
    }
    set(ClockSlider::Tilt, -static_cast<float>(desktop_clock::kTiltMax), static_cast<float>(desktop_clock::kTiltMax),
        static_cast<float>(text.tilt));
    tools.toggles.push_back({.name = i18n::tr("editor.clock.depth"), .on = text.behind});
    fillInk(tools, text, inks);
    return tools;
  }

  void fillInk(ClockTools& tools, const desktop_clock::Settings& widget, const PictureColours& inks) {
    if (widget.material == desktop_clock::Material::Glass) {
      tools.sliders[std::to_underlying(ClockSlider::Frost)] = {
          .min = 0.0F, .max = 100.0F, .value = static_cast<float>(widget.frost)
      };
    }
    for (const char* material : kMaterials) {
      tools.materials.push_back(i18n::tr(std::string("editor.clock.") + material));
    }
    tools.material = widget.material == desktop_clock::Material::Solid ? 2
        : widget.material == desktop_clock::Material::Tint             ? 1
                                                                       : 0;
    for (std::size_t i = 0; i < inks.size(); ++i) {
      tools.colours.push_back({
          .name = i == 0 ? i18n::tr("editor.clock.white")
                         : i18n::tr("editor.clock.picture-colour", "number", std::to_string(i)),
          .from = inks[i],
          .to = inks[i],
      });
      if (i == 0 ? widget.colour.empty() : colourText(inks[i]) == widget.colour) {
        tools.colour = static_cast<int>(i);
      }
    }
    if (tools.colour < 0) {
      const Color ink = inkOf(widget.colour, accentInk(), inks[1]);
      tools.colour = static_cast<int>(tools.colours.size());
      tools.colours.push_back({.name = i18n::tr("editor.clock.own-colour"), .from = ink, .to = ink});
    }
    tools.anyColour = true;
  }

  WidgetSettings newText() { return {{"face", std::string("brush")}}; }

  void pickTextFont(WidgetSettings& settings, std::size_t index) {
    const auto fonts = textFonts(desktop_clock::settingsFrom(desktop_clock::kWordsType, settings).text);
    if (index >= fonts.size()) {
      return;
    }
    // The faces differ by weight and width: a new one shows as it was drawn.
    settings.erase("weight");
    settings.erase("width");
    settings.insert_or_assign("face", std::string(fonts[index]->id));
  }

  void setShape(std::string_view type, WidgetSettings& settings, float weight, float width) {
    settings.insert_or_assign("weight", std::int64_t{std::lround(weight)});
    const desktop_clock::Face& face = desktop_clock::faceOf(desktop_clock::settingsFrom(type, settings));
    if (face.widthMax > face.widthMin) {
      settings.insert_or_assign("width", std::int64_t{std::lround(width)});
    }
  }

  void setSlider(WidgetSettings& settings, ClockSlider slider, float value) {
    const std::int64_t whole = std::lround(value);
    switch (slider) {
    case ClockSlider::Weight:
      settings.insert_or_assign("weight", whole);
      break;
    case ClockSlider::Width:
      settings.insert_or_assign("width", whole);
      break;
    case ClockSlider::Size:
      settings.insert_or_assign("size", static_cast<double>(std::round(value)));
      break;
    case ClockSlider::Frost:
      settings.insert_or_assign("frost", whole);
      break;
    case ClockSlider::Spacing:
      settings.insert_or_assign("spacing", whole);
      break;
    case ClockSlider::Tilt:
      settings.insert_or_assign("tilt", whole);
      break;
    case ClockSlider::Round:
    case ClockSlider::Slant:
      break;
    }
  }

  void pickMaterial(WidgetSettings& settings, std::size_t index) {
    if (index < kMaterials.size()) {
      settings.insert_or_assign("material", std::string(kMaterials[index]));
    }
  }

  void pickColour(WidgetSettings& settings, const PictureColours& inks, std::size_t index) {
    if (index == 0) {
      settings.erase("colour");
    } else if (index < inks.size()) {
      setColour(settings, inks[index]);
    }
  }

  void setColour(WidgetSettings& settings, const Color& colour) {
    settings.insert_or_assign("colour", colourText(colour));
    leaveGlass(settings);
  }

} // namespace editor
