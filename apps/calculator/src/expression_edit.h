#pragma once

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>

namespace calculator_edit {
  // The text a hex digit key inserts at byte offset `at` of `text`: "0xA" where a new number starts, a bare "A" when it
  // continues the token before the caret (a 0x literal, or a decimal number or name that must not gain a 0x).
  inline std::string hexDigit(std::string_view text, std::size_t at, char digit) {
    at = std::min(at, text.size());
    const bool continues = at > 0
        && (std::isalnum(static_cast<unsigned char>(text[at - 1])) != 0 || text[at - 1] == '_' || text[at - 1] == '.');
    return continues ? std::string(1, digit) : "0x" + std::string(1, digit);
  }

  // The expression with its sign flipped: -(x) becomes x only when the opening parenthesis after the minus closes at
  // the very end, so -(1)+(2) is wrapped, not stripped.
  inline std::string negated(std::string_view expression) {
    if (expression.starts_with("-(") && expression.ends_with(')')) {
      int depth = 0;
      std::size_t closes = 0;
      for (std::size_t i = 1; i < expression.size(); ++i) {
        depth += expression[i] == '(' ? 1 : expression[i] == ')' ? -1 : 0;
        if (depth == 0) {
          closes = i;
          break;
        }
      }
      if (closes == expression.size() - 1) {
        return std::string(expression.substr(2, expression.size() - 3));
      }
    }
    return "-(" + std::string(expression) + ")";
  }
} // namespace calculator_edit
