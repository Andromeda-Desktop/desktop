#pragma once

#include "protocols/glass_role.h"
#include "render/animation/animation_manager.h"
#include "render/core/glass_shape.h"
#include "render/core/renderer.h"
#include "shell/auth/analog_clock.h"
#include "shell/auth/auth_layout.h"
#include "shell/auth/flip_clock.h"
#include "shell/auth/glass_clock.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class Label;
class Node;
class TextNode;

// What a clock shows: the time and date, and the look of the digits.
struct ClockState {
  std::string time;
  // Clock style (clock_style.h): one entry per line; empty = `time` on one line in the hero font.
  std::vector<std::string> clockLines;
  std::string clockFamily;
  int clockWeight = 300;
  // Letter spacing in em (the wide style).
  float clockTracking = 0.0F;
  // Outline width in em (the outline style); 0 = filled.
  float clockStroke = 0.0F;
  // Extra font axes ("wdth=75").
  std::string clockVariations;
  // Gradient ink, packed 0xRRGGBBAA; both 0 = solid label color.
  std::uint32_t clockGradientFrom = 0;
  std::uint32_t clockGradientTo = 0;
  // Analog style: draw the dial at this time instead of the text lines; hour < 0 = text clock.
  int analogHour = -1;
  int analogMinute = 0;
  // Flip style: the first line's "hh:mm" on two cards.
  bool flip = false;
  // Live style: small seconds after the first line (mockup: 20 px at a 64 px clock, label_2); empty = none.
  std::string liveSeconds;
  // Two-tone: the part after the first ':' in accent_text.
  bool clockTwoTone = false;
  // Clock ink (lockscreen.clock_color), packed 0xRRGGBBAA; 0 = label_1.
  std::uint32_t clockInk = 0;
  // Tint material: the ink at 55 %, so the wallpaper shows through the digits.
  bool clockTint = false;
  // Vertical scale of the lines; 1 = none.
  float clockStretch = 1.0F;
  // Morph: a new minute unfolds (scale + fade) instead of switching.
  bool clockMorph = false;
  // Typewriter: the caret shows this second.
  bool clockCaret = false;
  bool clockNeon = false;
  // Split: the minutes after the first ':' as outlines.
  bool clockSplit = false;
  // 7-segment: unlit segments under each line.
  bool clockGhost = false;
  // Word grid: the lit rows (clockWordGridLit); empty = no grid. Orbit: the dial draws the orbit style.
  std::vector<std::string> wordGridLit;
  bool orbit = false;
  // Glass material: the compositor draws the digits as glass (clockGlassMask); where it does not, they show as ink.
  bool clockGlass = false;
  // Its glass from 0, clear, to 1, frosted.
  float clockFrost = 0.0F;
  // Live and breathing styles: the weight or width follows the seconds.
  bool clockBreathes = false;
  // Digits each as wide as the font draws them, where the time may move as it changes.
  bool clockProportional = false;
  // The lines are the user's own words: they lie by their own ink, not by that of the digits.
  bool clockWords = false;
  std::string date;

  // The digits are one ink and nothing goes with them: what stands in front of them can be cut out of it.
  [[nodiscard]] bool inkIsDigits() const noexcept {
    return !clockNeon && !clockGhost && !clockTwoTone && !clockSplit && !clockCaret && liveSeconds.empty()
        && analogHour < 0 && !flip && wordGridLit.empty();
  }

  bool operator==(const ClockState&) const = default;
};

enum class ClockAlign : std::uint8_t { Start, Centre, End };

// Where ClockView lays the clock out.
struct ClockPlacement {
  // False: nothing of the clock shows.
  bool shown = true;
  // What `x` is of each line and of the date.
  ClockAlign align = ClockAlign::Centre;
  float x = 0.0F;
  // Top of the block of digits: `lines` lines, each `size` high.
  float y = 0.0F;
  float size = 80.0F;
  int lines = 1;
  // From one line's top to the next; 0 = `size`.
  float linePitch = 0.0F;
  // The text scale of what stands around the digits.
  float scale = 1.0F;
  // The date's line: what `x` is of the digits (none: the same), its top, height and font size.
  std::optional<float> dateX;
  float dateY = 0.0F;
  float dateLine = 0.0F;
  float dateSize = 0.0F;
  FontWeight dateWeight = FontWeight::SemiBold;
  // The ink the date's own backdrop asks for; none: the glass's.
  std::optional<glass::Ink> dateInk;
  // label_2 ink for the date.
  bool dateSecondary = false;
  // How far the digits' strokes are grown outward, for thin strokes at small sizes.
  float grow = 0.0F;
  // The glass box holds any line up to this wide, so it stays put while the time changes; 0: the line as it is.
  float steadyWidth = 0.0F;

  bool operator==(const ClockPlacement&) const = default;
};

// A text label in the lock screen's manner, with its soft shadow when `shadow`.
[[nodiscard]] Label* addLockLabel(Node& parent, FontWeight weight, bool shadow);

// The clock of the lock screen, its editor and the desktop card (rulebook 9.15): the digits or dial and the date, with
// the digits' coverage for the glass.
class ClockView {
public:
  // How opaque a tint's ink is.
  static constexpr float kTintShare = 0.55F;

  // Adds the date, then the digits, to `parent`.
  void build(Node& parent, AnimationManager& animations);
  void layout(Renderer& renderer, const ClockState& state, const ClockPlacement& place);

  // The visible lines of the layout() of `state`. Empty unless it asks for glass and a line shows, and empty where
  // their box reaches `covered`.
  [[nodiscard]] GlassCoverage mask(Renderer& renderer, const ClockState& state, const AuthRect* covered) const;
  // mask() with each digit place showing 0, then 1 to 9, in the same box; none for a time written in words, and mask()
  // alone for the user's own words.
  [[nodiscard]] std::vector<GlassCoverage>
  faces(Renderer& renderer, const ClockState& state, const AuthRect* covered) const;
  // The same two with the text shaped here and everything else done by the returned job, on any thread.
  [[nodiscard]] std::function<GlassCoverage()> maskJob(Renderer& renderer, const ClockState& state) const;
  [[nodiscard]] ClockFacesJob facesJob(Renderer& renderer, const ClockState& state) const;
  // Names the digits' look and place at `where`, whatever time they show.
  [[nodiscard]] std::string placeName(const ClockState& state, std::string_view where) const;
  // The visible lines as laid out: across their boxes, down the ink of the digits. Empty when none shows.
  [[nodiscard]] AuthRect digitsBounds(Renderer& renderer) const;
  // The date's box as laid out; empty when it does not show.
  [[nodiscard]] AuthRect dateBounds() const;

  void setGlassDrawn(bool drawn);
  void setGlassInk(glass::Ink ink, bool animate);
  // A soft dark halo round the letters of the digits and of the date, this opaque; 0: none.
  void setHalo(float digits, float date);
  [[nodiscard]] bool glassDrawn() const noexcept { return m_glassDrawn; }

private:
  // A visible line as laid out, as far as its coverage needs.
  struct Line {
    std::string text;
    float fontSize = 0.0F;
    TextFont font;
    // The label's box, and where its text starts in it.
    float x = 0.0F;
    float y = 0.0F;
    float width = 0.0F;
    float height = 0.0F;
    float textX = 0.0F;
    float baseline = 0.0F;
    // The ink of "0123456789" about the baseline.
    float inkTop = 0.0F;
    float inkBottom = 0.0F;
    // What the glass box holds along the line, whatever the time.
    float holdX = 0.0F;
    float holdWidth = 0.0F;
  };
  [[nodiscard]] std::vector<Line> shownLines(Renderer& renderer, const ClockState& state) const;
  [[nodiscard]] static GlassCoverage compose(
      const std::vector<Line>& lines, std::vector<TextAlphaRaster> rasters, float stretch, const AuthRect* covered,
      const GlassCoverage* box
  );
  [[nodiscard]] static std::string withDigit(std::string text, char digit);
  [[nodiscard]] bool counts() const;
  // The text whose ink a line of `label` lies by.
  [[nodiscard]] std::string_view inkText(const Label& label) const;
  void moveDateTone(bool animate);
  void applyDateInk();
  void applyHalo();

  // The halos of the date and of the three lines, under them: each a blurred outline round the letters.
  std::array<TextNode*, 4> m_halos{};
  float m_digitsHalo = 0.0F;
  float m_dateHalo = 0.0F;
  float m_scale = 1.0F;
  float m_grow = 0.0F;
  bool m_words = false;
  float m_steadyX = 0.0F;
  float m_steadyWidth = 0.0F;
  AnimationManager* m_animations = nullptr;
  Label* m_date = nullptr;
  bool m_dateSecondary = false;
  std::optional<glass::Ink> m_dateInk;
  bool m_glassDrawn = false;
  glass::Ink m_glassInk = glass::Ink::White;
  // 0 white to 1 dark ink.
  float m_dateTone = 0.0F;
  AnimationManager::Id m_dateAnim = 0;
  // Clock lines (stacked and word styles use up to three); the accent label holds the two-tone minutes.
  std::array<Label*, 3> m_lines{};
  // Neon: a wide faint outline under each line.
  std::array<Label*, 3> m_glow{};
  // Word grid: dim letters, then the lit letters on top (one label per row each).
  std::array<Label*, 10> m_gridDim{};
  std::array<Label*, 10> m_gridLit{};
  Label* m_caret = nullptr;
  // Morph: the line text last laid out; a change unfolds the new text.
  std::string m_morphText;
  AnimationManager::Id m_morphAnim = 0;
  Label* m_accent = nullptr;
  Label* m_seconds = nullptr;
  AnalogClock m_analog;
  FlipClock m_flip;
};
