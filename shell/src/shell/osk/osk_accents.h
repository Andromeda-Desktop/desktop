#pragma once

#include <cstddef>
#include <string_view>
#include <vector>

inline constexpr std::size_t kOskMaxAccents = 8;

// What holding a Latin letter offers, in the order around the ring; capitals for a capital. Those in `preferred` (what
// the user's layouts and language write) come first, those in `shown` (they have a key) are left out. Both are lower
// case.
[[nodiscard]] std::vector<char32_t>
oskAccents(char32_t letter, std::u32string_view shown, std::u32string_view preferred);

// The letters with marks of an interface language ("de", "pt-BR").
[[nodiscard]] std::u32string_view oskLanguageLetters(std::string_view language) noexcept;

[[nodiscard]] char32_t oskLower(char32_t letter) noexcept;
