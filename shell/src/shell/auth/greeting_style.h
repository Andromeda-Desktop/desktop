#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

// The lock screen greeting: a short line of the user's own text between the clock and the account column, played
// once with an animation after startup, waking from sleep or (opt-in) every lock. Fonts are the bundled OFL files
// under assets/fonts/lock (Inter is the shell's own font).

// lockscreen.greeting_text: at most this many characters (grapheme clusters), one line.
inline constexpr int kGreetingMaxChars = 24;

// The face that draws the Devanagari (Nepali) part of a greeting: the Latin script fonts have no such letters.
struct GreetingDevanagari {
  std::string_view family;
  std::string_view file;
  int weight = 400;
  float size = 56.0F;
  // OpenType language of the run: "ne" picks Nepali letter forms where the font has them. Never left to the locale:
  // Amita builds no conjuncts under "ne".
  std::string_view language = "ne";
};

struct GreetingFont {
  std::string_view id;
  // Font family as fontconfig names it once the file is registered.
  std::string_view family;
  // File under assets/fonts/lock; empty = a font the shell already has (Inter).
  std::string_view file;
  int weight = 400;
  // Text size at scale 1; a line wider than the greeting box shrinks to fit.
  float size = 56.0F;
  GreetingDevanagari devanagari;
};

// lockscreen.greeting_font values, in picker order; the first is the default.
[[nodiscard]] std::span<const GreetingFont> greetingFonts() noexcept;
// Unknown ids = the first font.
[[nodiscard]] const GreetingFont& greetingFontById(std::string_view id) noexcept;

enum class GreetingAnimation { Write, Rise, Blur, Type, Shimmer };

// lockscreen.greeting_animation values, in picker order.
[[nodiscard]] std::span<const std::string_view> greetingAnimationNames() noexcept;
// Unknown names = Write.
[[nodiscard]] GreetingAnimation greetingAnimationFromName(std::string_view name) noexcept;

// The text as drawn: control characters and line breaks dropped, outer spaces trimmed, cut to kGreetingMaxChars.
[[nodiscard]] std::string greetingTextClean(std::string_view text);
// User-perceived characters: a combining mark, an Indic sign, a joiner or a variation selector stays with the
// character before it, and a virama joins the next consonant.
[[nodiscard]] std::vector<std::string> greetingClusters(std::string_view text);

// A stretch of clusters drawn in one face. Spaces, digits and punctuation go with the letters before them (with the
// letters after them at the start), so "नमस्ते!" stays one run and one ink.
struct GreetingRun {
  std::string text;
  bool devanagari = false;
  int clusters = 0;
  bool operator==(const GreetingRun&) const = default;
};
[[nodiscard]] std::vector<GreetingRun> greetingRuns(const std::vector<std::string>& clusters);
// Rise moves a letter at a time, but a Devanagari word is joined by its headline, so it moves as one piece: per
// cluster, how many clusters its piece holds; 0 = it moves with an earlier one.
[[nodiscard]] std::vector<int> greetingPieces(const std::vector<std::string>& clusters);
[[nodiscard]] bool greetingHasDevanagari(std::string_view text);
// Pango markup of Devanagari text in `language`. ra + virama + joiner becomes rra + virama: both ask for the eyelash ra
// of गर्‍यो, and some of the fonts only draw it for the second.
[[nodiscard]] std::string greetingDevanagariMarkup(std::string_view text, std::string_view language);

// Length of one play in ms, `clusters` = greetingClusters(text).size().
[[nodiscard]] float greetingDurationMs(GreetingAnimation animation, int clusters) noexcept;

// One moment of a play. The drawing applies it to the whole line; Rise moves each piece (greetingPieces) by
// greetingClusterAt of its first cluster.
struct GreetingFrame {
  // Write and Type: share of the line shown from the left (Type: whole clusters, `shown` of them).
  float reveal = 1.0F;
  int shown = -1;
  // Write: the outline is drawn first, then the ink fills it.
  float outline = 0.0F;
  float fill = 1.0F;
  // Blur in: soft copies `spread` em around the line at `ghost` alpha, the line scaled about its centre.
  float scale = 1.0F;
  float spread = 0.0F;
  float ghost = 0.0F;
  // Shimmer: a bright band centred at `band` (share of the line width, may run past 0..1) at `bandAlpha`.
  float band = 0.0F;
  float bandAlpha = 0.0F;
  // Type: the caret after the shown text.
  float caret = 0.0F;
  // Rise: clusters move on their own; `fill` is the whole line taking over at the end.
  bool perCluster = false;
};
[[nodiscard]] GreetingFrame greetingFrameAt(GreetingAnimation animation, float ms, int clusters) noexcept;
// The finished, still line.
[[nodiscard]] GreetingFrame greetingRestFrame() noexcept;

// Rise: cluster `index` at `ms`: alpha and how far below its place it still is, in em.
struct GreetingCluster {
  float alpha = 1.0F;
  float drop = 0.0F;
};
[[nodiscard]] GreetingCluster greetingClusterAt(float ms, int index) noexcept;

// lockscreen.greeting_after = "fade": the line holds this long after the play, then fades out over the second value.
inline constexpr float kGreetingHoldMs = 2000.0F;
inline constexpr float kGreetingFadeMs = 600.0F;
