#include "word_tools.h"

#include "core/input/key_modifiers.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace viewer {

  namespace {
    constexpr std::array<WordToolInfo, kWordToolCount> kInfo{{
        {"word.bold", "bold", "viewer.type.bold", {XKB_KEY_b, KeyMod::Ctrl}},
        {"word.italic", "italic", "viewer.edit.italic", {XKB_KEY_i, KeyMod::Ctrl}},
        {"word.underline", "underline", "viewer.edit.underline", {XKB_KEY_u, KeyMod::Ctrl}},
        {"word.struck", "strikethrough", "viewer.word.struck", {}},
        {"word.above", "superscript", "viewer.word.above", {XKB_KEY_plus, KeyMod::Ctrl | KeyMod::Shift}},
        {"word.below", "subscript", "viewer.word.below", {XKB_KEY_equal, KeyMod::Ctrl}},
        {"word.larger", "text-increase", "viewer.word.larger", {}},
        {"word.smaller", "text-decrease", "viewer.word.smaller", {}},
        {"word.plain", "clear-formatting", "viewer.word.plain", {XKB_KEY_space, KeyMod::Ctrl}},
        {"word.left", "align-left", "viewer.word.left", {XKB_KEY_l, KeyMod::Ctrl}},
        {"word.center", "align-center", "viewer.word.center", {XKB_KEY_e, KeyMod::Ctrl}},
        {"word.right", "align-right", "viewer.word.right", {XKB_KEY_r, KeyMod::Ctrl}},
        {"word.justified", "align-justified", "viewer.word.justified", {XKB_KEY_j, KeyMod::Ctrl}},
        {"word.in", "indent-increase", "viewer.word.indent-more", {XKB_KEY_m, KeyMod::Ctrl}},
        {"word.out", "indent-decrease", "viewer.word.indent-less", {XKB_KEY_m, KeyMod::Ctrl | KeyMod::Shift}},
    }};

    // The next of the offered sizes; past the last ones by ten, as Word does, and below the first by one.
    float sizeBeside(float size, bool larger) {
      if (larger) {
        const auto next = std::ranges::find_if(kWordSizes, [&](int one) { return static_cast<float>(one) > size + 0.01F; });
        return next != kWordSizes.end() ? static_cast<float>(*next) : std::min(kMostWordSize, std::floor(size / 10.0F + 1.0F) * 10.0F);
      }
      if (size > static_cast<float>(kWordSizes.back()) + 10.0F) {
        return std::ceil(size / 10.0F - 1.0F) * 10.0F;
      }
      const auto before = std::ranges::find_if(kWordSizes.rbegin(), kWordSizes.rend(), [&](int one) { return static_cast<float>(one) < size - 0.01F; });
      return before != kWordSizes.rend() ? static_cast<float>(*before) : std::max(kLeastWordSize, std::ceil(size) - 1.0F);
    }
  } // namespace

  const WordToolInfo& infoOf(WordTool tool) { return kInfo[static_cast<std::size_t>(tool)]; }

  bool isOn(WordTool tool, const WordEdit::Looks& now) {
    switch (tool) {
    case WordTool::Bold: return now.bold;
    case WordTool::Italic: return now.italic;
    case WordTool::Under: return now.under;
    case WordTool::Struck: return now.struck;
    case WordTool::Above: return now.raised == 1;
    case WordTool::Below: return now.raised == 2;
    case WordTool::Left: return now.align == 0;
    case WordTool::Center: return now.align == 1;
    case WordTool::Right: return now.align == 2;
    case WordTool::Justified: return now.align == 3;
    default: return false;
    }
  }

  std::string lookOf(WordTool tool, const WordEdit::Looks& now) {
    const bool on = isOn(tool, now);
    switch (tool) {
    case WordTool::Bold: return on ? "b0" : "b1";
    case WordTool::Italic: return on ? "i0" : "i1";
    case WordTool::Under: return on ? "u0" : "u1";
    case WordTool::Struck: return on ? "s0" : "s1";
    case WordTool::Above: return on ? "r0" : "r1";
    case WordTool::Below: return on ? "r0" : "r2";
    case WordTool::Larger:
    case WordTool::Smaller: return now.size > 0.0F ? std::format("z{}", sizeBeside(now.size, tool == WordTool::Larger)) : std::string{};
    case WordTool::Plain: return "x";
    case WordTool::Left: return "a0";
    case WordTool::Center: return "a1";
    case WordTool::Right: return "a2";
    case WordTool::Justified: return "a3";
    case WordTool::In: return "n1";
    case WordTool::Out: return "n-1";
    case WordTool::Count: break;
    }
    return {};
  }

} // namespace viewer
