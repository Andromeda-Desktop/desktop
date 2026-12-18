#include "typing.h"

#include <algorithm>

namespace editor {
  namespace {
    constexpr bool blank(char c) { return c == ' ' || c == '\t'; }

    constexpr bool wordChar(char c) {
      return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' ||
             static_cast<unsigned char>(c) >= 0x80;
    }

    constexpr char closerOf(char opener) {
      switch (opener) {
        case '(': return ')';
        case '[': return ']';
        case '{': return '}';
        default: return 0;
      }
    }

    constexpr bool isCloser(char c) { return c == ')' || c == ']' || c == '}'; }
    constexpr bool isQuote(char c) { return c == '"' || c == '\'' || c == '`'; }

    // End of the line, end of the text, whitespace or a closing bracket: nothing the new pair would swallow.
    bool open(std::string_view after) {
      return after.empty() || after[0] == '\n' || after[0] == '\r' || blank(after[0]) || isCloser(after[0]);
    }

    std::string unit(const TypingRule& rule) {
      return rule.style == IndentStyle::Tabs ? std::string("\t")
                                             : std::string(static_cast<std::size_t>(std::max(rule.width, 1)), ' ');
    }

    std::optional<TypingEdit> enter(const TypingContext& c, const TypingRule& rule) {
      if (!rule.indentNewLines) return std::nullopt;
      std::size_t lead = 0;
      while (lead < c.before.size() && blank(c.before[lead])) ++lead;
      auto last = c.before.size();
      while (last && blank(c.before[last - 1])) --last;
      const bool opener = last && closerOf(c.before[last - 1]) != 0;
      if (!lead && !opener) return std::nullopt;
      const std::string indent(c.before.substr(0, lead));
      TypingEdit edit;
      edit.text = "\n" + indent;
      if (opener) edit.text += unit(rule);
      edit.anchor = edit.caret = edit.text.size();
      if (opener && last == c.before.size() && !c.after.empty() && c.after[0] == closerOf(c.before[last - 1]))
        edit.text += "\n" + indent;
      return edit;
    }

    std::optional<TypingEdit> backspace(const TypingContext& c, const TypingRule& rule) {
      if (!rule.closePairs || !c.selected.empty() || c.before.empty() || c.after.empty()) return std::nullopt;
      const char left = c.before.back(), right = c.after[0];
      if (closerOf(left) != right && !(isQuote(left) && left == right)) return std::nullopt;
      return TypingEdit{.eraseBefore = 1, .eraseAfter = 1};
    }

    std::optional<TypingEdit> text(char typed, const TypingContext& c, const TypingRule& rule) {
      if (!rule.closePairs) return std::nullopt;
      const char closer = closerOf(typed) ? closerOf(typed) : isQuote(typed) ? typed : 0;
      if (closer && !c.selected.empty()) {
        TypingEdit edit;
        edit.text = std::string(1, typed) + std::string(c.selected) + closer;
        edit.anchor = 1;
        edit.caret = 1 + c.selected.size();
        return edit;
      }
      if (!c.selected.empty()) return std::nullopt;
      if ((isCloser(typed) || isQuote(typed)) && !c.after.empty() && c.after[0] == typed)
        return TypingEdit{.eraseAfter = 1, .text = std::string(1, typed), .anchor = 1, .caret = 1};
      if (!closer || !open(c.after)) return std::nullopt;
      if (isQuote(typed) && !c.before.empty() && (wordChar(c.before.back()) || c.before.back() == typed))
        return std::nullopt;
      return TypingEdit{.text = std::string{typed, closer}, .anchor = 1, .caret = 1};
    }
  }

  std::optional<TypingEdit> typingEdit(TypingKey key, std::string_view typed, const TypingContext& context,
                                       const TypingRule& rule) {
    switch (key) {
      case TypingKey::Enter: return enter(context, rule);
      case TypingKey::Backspace: return backspace(context, rule);
      case TypingKey::Text: return typed.size() == 1 ? text(typed[0], context, rule) : std::nullopt;
    }
    return std::nullopt;
  }

} // namespace editor
