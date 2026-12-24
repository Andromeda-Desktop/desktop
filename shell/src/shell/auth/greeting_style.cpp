#include "shell/auth/greeting_style.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>

namespace {

  constexpr std::array<GreetingFont, 7> kFonts{{
      {.id = "flowing",
       .family = "Sacramento",
       .file = "Sacramento-Regular.ttf",
       .weight = 400,
       .size = 96.0F,
       .devanagari = {.family = "Kalam", .file = "Kalam-Light.ttf", .weight = 300, .size = 82.0F}},
      {.id = "handwritten",
       .family = "Dancing Script",
       .file = "DancingScript-Variable.ttf",
       .weight = 700,
       .size = 68.0F,
       .devanagari = {.family = "Tillana", .file = "Tillana-Medium.ttf", .weight = 500, .size = 72.0F}},
      {.id = "elegant",
       .family = "Great Vibes",
       .file = "GreatVibes-Regular.ttf",
       .weight = 400,
       .size = 80.0F,
       .devanagari = {.family = "Amita", .file = "Amita-Regular.ttf", .weight = 400, .size = 68.0F, .language = "hi"}},
      {.id = "brush",
       .family = "Kaushan Script",
       .file = "KaushanScript-Regular.ttf",
       .weight = 400,
       .size = 60.0F,
       .devanagari = {.family = "Ranga", .file = "Ranga-Bold.ttf", .weight = 700, .size = 78.0F}},
      {.id = "serif",
       .family = "Instrument Serif",
       .file = "InstrumentSerif-Italic.ttf",
       .weight = 400,
       .size = 68.0F,
       .devanagari =
           {.family = "Tiro Devanagari Hindi", .file = "TiroDevanagariHindi-Italic.ttf", .weight = 400, .size = 68.0F}},
      {.id = "rounded",
       .family = "Nunito",
       .file = "Nunito-Variable.ttf",
       .weight = 600,
       .size = 52.0F,
       .devanagari = {.family = "Baloo 2", .file = "Baloo2-Variable.ttf", .weight = 500, .size = 62.0F}},
      {.id = "clock",
       .family = "Inter",
       .file = "",
       .weight = 300,
       .size = 52.0F,
       .devanagari = {.family = "Mukta", .file = "Mukta-Light.ttf", .weight = 300, .size = 62.0F}},
  }};

  constexpr std::array<std::string_view, 5> kAnimations{"write", "rise", "blur", "type", "shimmer"};

  // Write: the pen crosses the line, then the ink fills the outline.
  constexpr float kWriteMs = 2800.0F;
  constexpr float kWriteFillFrom = 2300.0F;
  constexpr float kWriteTotal = 3100.0F;
  // Rise: each cluster floats up on its own, 90 ms after the one before; then the whole line takes over.
  constexpr float kRiseMs = 1100.0F;
  constexpr float kRiseStep = 90.0F;
  constexpr float kRiseHandover = 250.0F;
  constexpr float kRiseDrop = 0.33F;
  // Blur in.
  constexpr float kBlurMs = 1800.0F;
  // Type: a cluster every 130 ms after a short pause; the caret stays, then fades.
  constexpr float kTypeStart = 250.0F;
  constexpr float kTypeStep = 130.0F;
  constexpr float kTypeCaretHold = 600.0F;
  constexpr float kTypeCaretFade = 300.0F;
  // Shimmer: the line fades in, then one band of light crosses it.
  constexpr float kShimmerFade = 1000.0F;
  constexpr float kShimmerBandFrom = 600.0F;
  constexpr float kShimmerTotal = 3200.0F;

  float clamp01(float v) { return std::clamp(v, 0.0F, 1.0F); }
  float easeOutCubic(float t) {
    const float u = 1.0F - clamp01(t);
    return 1.0F - u * u * u;
  }
  float easeInOutSine(float t) { return 0.5F - 0.5F * std::cos(std::numbers::pi_v<float> * clamp01(t)); }

  // UTF-8 decode of one code point at `i`; an invalid byte = U+FFFD over one byte.
  std::uint32_t decode(std::string_view s, std::size_t i, std::size_t& length) {
    const auto b0 = static_cast<unsigned char>(s[i]);
    auto cont = [&](std::size_t k) {
      return i + k < s.size() && (static_cast<unsigned char>(s[i + k]) & 0xC0U) == 0x80U;
    };
    auto byte = [&](std::size_t k) { return static_cast<std::uint32_t>(static_cast<unsigned char>(s[i + k]) & 0x3FU); };
    if (b0 < 0x80U) {
      length = 1;
      return b0;
    }
    if ((b0 & 0xE0U) == 0xC0U && b0 >= 0xC2U && cont(1)) {
      length = 2;
      return ((b0 & 0x1FU) << 6U) | byte(1);
    }
    if ((b0 & 0xF0U) == 0xE0U && cont(1) && cont(2)) {
      const std::uint32_t cp = ((b0 & 0x0FU) << 12U) | (byte(1) << 6U) | byte(2);
      if (cp >= 0x800U && (cp < 0xD800U || cp > 0xDFFFU)) {
        length = 3;
        return cp;
      }
    }
    if ((b0 & 0xF8U) == 0xF0U && cont(1) && cont(2) && cont(3)) {
      const std::uint32_t cp = ((b0 & 0x07U) << 18U) | (byte(1) << 12U) | (byte(2) << 6U) | byte(3);
      if (cp >= 0x10000U && cp <= 0x10FFFFU) {
        length = 4;
        return cp;
      }
    }
    length = 1;
    return 0xFFFDU;
  }

  // Indic blocks (Devanagari to Sinhala) share one layout of dependent signs inside each 128 code point block.
  bool indicSign(std::uint32_t cp) {
    if (cp < 0x0900U || cp > 0x0DFFU) {
      return false;
    }
    const std::uint32_t o = cp & 0x7FU;
    return o <= 0x03U
        || (o >= 0x3AU && o <= 0x4FU && o != 0x3DU)
        || (o >= 0x51U && o <= 0x57U)
        || o == 0x62U
        || o == 0x63U;
  }
  bool virama(std::uint32_t cp) { return cp >= 0x0900U && cp <= 0x0DFFU && (cp & 0x7FU) == 0x4DU; }

  bool devanagari(std::uint32_t cp) {
    return (cp >= 0x0900U && cp <= 0x097FU) || (cp >= 0xA8E0U && cp <= 0xA8FFU) || (cp >= 0x1CD0U && cp <= 0x1CFFU);
  }
  // Consonants and vowels: what a virama can join.
  bool indicLetter(std::uint32_t cp) {
    if (cp < 0x0900U || cp > 0x0DFFU) {
      return false;
    }
    const std::uint32_t o = cp & 0x7FU;
    return (o >= 0x04U && o <= 0x39U) || (o >= 0x58U && o <= 0x61U) || o >= 0x70U;
  }
  // No script of its own (spaces, digits, punctuation, symbols, emoji): it takes the face and size of the letters
  // beside it.
  bool neutral(std::uint32_t cp) {
    return (cp < 0x80U && !((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z')))
        || (cp >= 0xA0U && cp <= 0xBFU)
        || (cp >= 0x2000U && cp <= 0x206FU)
        || (cp >= 0x2190U && cp <= 0x2BFFU)
        || (cp >= 0x1F000U && cp <= 0x1FAFFU);
  }

  bool attaches(std::uint32_t cp) {
    return (cp >= 0x0300U && cp <= 0x036FU)
        || (cp >= 0x1AB0U && cp <= 0x1AFFU)
        || (cp >= 0x1DC0U && cp <= 0x1DFFU)
        || (cp >= 0x20D0U && cp <= 0x20FFU)
        || (cp >= 0xFE20U && cp <= 0xFE2FU)
        || (cp >= 0xFE00U && cp <= 0xFE0FU)
        || (cp >= 0xE0100U && cp <= 0xE01EFU)
        || (cp >= 0x1F3FBU && cp <= 0x1F3FFU)
        || cp == 0x200CU
        || cp == 0x200DU
        || indicSign(cp);
  }

  bool dropped(std::uint32_t cp) {
    return cp < 0x20U || (cp >= 0x7FU && cp < 0xA0U) || cp == 0x2028U || cp == 0x2029U || cp == 0xFFFDU;
  }

} // namespace

std::span<const GreetingFont> greetingFonts() noexcept { return kFonts; }

const GreetingFont& greetingFontById(std::string_view id) noexcept {
  for (const GreetingFont& font : kFonts) {
    if (font.id == id) {
      return font;
    }
  }
  return kFonts.front();
}

std::span<const std::string_view> greetingAnimationNames() noexcept { return kAnimations; }

GreetingAnimation greetingAnimationFromName(std::string_view name) noexcept {
  if (name == "rise") {
    return GreetingAnimation::Rise;
  }
  if (name == "blur") {
    return GreetingAnimation::Blur;
  }
  if (name == "type") {
    return GreetingAnimation::Type;
  }
  if (name == "shimmer") {
    return GreetingAnimation::Shimmer;
  }
  return GreetingAnimation::Write;
}

std::vector<std::string> greetingClusters(std::string_view text) {
  std::vector<std::string> clusters;
  bool afterVirama = false;
  bool afterJoiner = false;
  for (std::size_t i = 0; i < text.size();) {
    std::size_t length = 1;
    const std::uint32_t cp = decode(text, i, length);
    const std::string_view bytes = text.substr(i, length);
    // A final virama (श्रीमान्) leaves the space or full stop after it alone.
    const bool joined = afterJoiner || (afterVirama && indicLetter(cp));
    if (!clusters.empty() && (joined || attaches(cp))) {
      clusters.back() += bytes;
    } else {
      clusters.emplace_back(bytes);
    }
    afterVirama = virama(cp);
    afterJoiner = cp == 0x200DU;
    i += length;
  }
  return clusters;
}

std::vector<GreetingRun> greetingRuns(const std::vector<std::string>& clusters) {
  std::vector<GreetingRun> runs;
  // Neutral clusters before the first letter wait for its script.
  bool pending = false;
  for (const std::string& cluster : clusters) {
    std::size_t length = 1;
    const std::uint32_t cp = cluster.empty() ? U' ' : decode(cluster, 0, length);
    const bool plain = neutral(cp);
    const bool nepali = devanagari(cp);
    if (runs.empty()) {
      runs.push_back({.text = {}, .devanagari = nepali, .clusters = 0});
      pending = plain;
    } else if (pending && !plain) {
      runs.back().devanagari = nepali;
      pending = false;
    } else if (!plain && runs.back().devanagari != nepali) {
      runs.push_back({.text = {}, .devanagari = nepali, .clusters = 0});
    }
    runs.back().text += cluster;
    ++runs.back().clusters;
  }
  return runs;
}

std::vector<int> greetingPieces(const std::vector<std::string>& clusters) {
  std::vector<int> pieces;
  pieces.reserve(clusters.size());
  std::size_t word = 0;
  bool inWord = false;
  for (const GreetingRun& run : greetingRuns(clusters)) {
    for (int k = 0; k < run.clusters; ++k) {
      const std::size_t at = pieces.size();
      const bool joins = run.devanagari && k > 0 && inWord && clusters[at] != " ";
      if (joins) {
        ++pieces[word];
      } else {
        word = at;
      }
      pieces.push_back(joins ? 0 : 1);
      inWord = clusters[at] != " ";
    }
  }
  return pieces;
}

bool greetingHasDevanagari(std::string_view text) {
  for (std::size_t i = 0; i < text.size();) {
    std::size_t length = 1;
    if (devanagari(decode(text, i, length))) {
      return true;
    }
    i += length;
  }
  return false;
}

std::string greetingDevanagariMarkup(std::string_view text, std::string_view language) {
  constexpr std::string_view kRaViramaJoiner = "\u0930\u094D\u200D";
  std::string out = "<span lang=\"";
  out += language;
  out += "\">";
  for (std::size_t i = 0; i < text.size();) {
    if (text.substr(i).starts_with(kRaViramaJoiner)) {
      out += "\u0931\u094D";
      i += kRaViramaJoiner.size();
      continue;
    }
    switch (text[i]) {
    case '&':
      out += "&amp;";
      break;
    case '<':
      out += "&lt;";
      break;
    case '>':
      out += "&gt;";
      break;
    default:
      out += text[i];
      break;
    }
    ++i;
  }
  out += "</span>";
  return out;
}

std::string greetingTextClean(std::string_view text) {
  std::string kept;
  kept.reserve(text.size());
  for (std::size_t i = 0; i < text.size();) {
    std::size_t length = 1;
    const std::uint32_t cp = decode(text, i, length);
    if (!dropped(cp)) {
      kept += text.substr(i, length);
    }
    i += length;
  }
  const auto first = kept.find_first_not_of(' ');
  if (first == std::string::npos) {
    return {};
  }
  kept = kept.substr(first, kept.find_last_not_of(' ') - first + 1);
  std::vector<std::string> clusters = greetingClusters(kept);
  if (clusters.size() <= static_cast<std::size_t>(kGreetingMaxChars)) {
    return kept;
  }
  std::string cut;
  for (int i = 0; i < kGreetingMaxChars; ++i) {
    cut += clusters[static_cast<std::size_t>(i)];
  }
  const auto last = cut.find_last_not_of(' ');
  return last == std::string::npos ? std::string{} : cut.substr(0, last + 1);
}

float greetingDurationMs(GreetingAnimation animation, int clusters) noexcept {
  const float n = static_cast<float>(std::max(clusters, 1));
  switch (animation) {
  case GreetingAnimation::Write:
    return kWriteTotal;
  case GreetingAnimation::Rise:
    return kRiseMs + kRiseStep * (n - 1.0F) + kRiseHandover;
  case GreetingAnimation::Blur:
    return kBlurMs;
  case GreetingAnimation::Type:
    return kTypeStart + kTypeStep * n + kTypeCaretHold + kTypeCaretFade;
  case GreetingAnimation::Shimmer:
    return kShimmerTotal;
  }
  return kWriteTotal;
}

GreetingFrame greetingRestFrame() noexcept { return {}; }

GreetingCluster greetingClusterAt(float ms, int index) noexcept {
  const float e = easeOutCubic((ms - kRiseStep * static_cast<float>(std::max(index, 0))) / kRiseMs);
  return {.alpha = e, .drop = kRiseDrop * (1.0F - e)};
}

GreetingFrame greetingFrameAt(GreetingAnimation animation, float ms, int clusters) noexcept {
  const int n = std::max(clusters, 1);
  if (ms >= greetingDurationMs(animation, n)) {
    return greetingRestFrame();
  }
  GreetingFrame f;
  const float t = std::max(ms, 0.0F);
  switch (animation) {
  case GreetingAnimation::Write: {
    f.reveal = easeInOutSine(t / kWriteMs);
    const float ink = easeOutCubic((t - kWriteFillFrom) / (kWriteTotal - kWriteFillFrom));
    f.fill = t < kWriteFillFrom ? 0.0F : ink;
    f.outline = 1.0F - f.fill;
    break;
  }
  case GreetingAnimation::Rise: {
    f.perCluster = true;
    const float handoverFrom = kRiseMs + kRiseStep * static_cast<float>(n - 1);
    f.fill = clamp01((t - handoverFrom) / kRiseHandover);
    break;
  }
  case GreetingAnimation::Blur: {
    const float e = easeOutCubic(t / kBlurMs);
    f.fill = e;
    f.scale = 1.14F - 0.14F * e;
    f.spread = 0.08F * (1.0F - e);
    f.ghost = std::min(0.3F, 1.2F * e * (1.0F - e));
    break;
  }
  case GreetingAnimation::Type: {
    f.shown = t < kTypeStart ? 0 : std::min(n, static_cast<int>((t - kTypeStart) / kTypeStep) + 1);
    f.reveal = static_cast<float>(f.shown) / static_cast<float>(n);
    const float typedAt = kTypeStart + kTypeStep * static_cast<float>(n);
    if (t < typedAt) {
      // Solid while letters appear; a blink in the pause before the first.
      f.caret = t < kTypeStart && std::fmod(t, 500.0F) >= 250.0F ? 0.0F : 1.0F;
    } else {
      f.caret = 1.0F - clamp01((t - typedAt - kTypeCaretHold) / kTypeCaretFade);
    }
    break;
  }
  case GreetingAnimation::Shimmer: {
    f.fill = easeOutCubic(t / kShimmerFade);
    const float q = clamp01((t - kShimmerBandFrom) / (kShimmerTotal - kShimmerBandFrom));
    f.band = -0.2F + 1.4F * easeInOutSine(q);
    f.bandAlpha = t < kShimmerBandFrom ? 0.0F : 0.85F * std::min({1.0F, q * 6.0F, (1.0F - q) * 6.0F});
    break;
  }
  }
  return f;
}
