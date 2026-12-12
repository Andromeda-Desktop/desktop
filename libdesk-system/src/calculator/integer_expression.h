#pragma once

#include "calculator/calculation.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <optional>
#include <string_view>

namespace desk_calc {
  struct IntegerExpression {
    std::string expression;
    std::uint8_t radix = 10;
  };

  class IntegerSyntax {
  public:
    IntegerSyntax(std::string_view source, const Request& request) : m_source(source), m_request(request) { next(); }

    // The expression stops on an integer operator word or a bare 0x/0b/0o prefix: more input must follow.
    static bool endsInUnfinishedToken(std::string_view expression) {
      while (!expression.empty() && std::isspace(static_cast<unsigned char>(expression.back()))) {
        expression.remove_suffix(1);
      }
      auto begin = expression.size();
      while (begin > 0 && (std::isalnum(static_cast<unsigned char>(expression[begin - 1])) != 0 || expression[begin - 1] == '_')) {
        --begin;
      }
      const auto token = expression.substr(begin);
      return !token.empty() && ((radixOf(token) != 10 && token.size() == 2) || opInfo(token, true).precedence > 0
          || token == "NOT");
    }

    // Only the uppercase operator words the keypad inserts switch an expression to integer syntax; lowercase mod,
    // and, or, xor and not stay libqalculate's (mod(10,3), 7.5 mod 2).
    static bool usesIntegerSyntax(std::string_view expression) {
      const auto word = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; };
      for (std::size_t i = 0; i < expression.size();) {
        if (!word(expression[i])) {
          if (std::string_view("&|~").contains(expression[i])
              || expression.substr(i).starts_with("<<") || expression.substr(i).starts_with(">>")) {
            return true;
          }
          ++i;
          continue;
        }
        const auto begin = i++;
        while (i < expression.size() && word(expression[i])) {
          ++i;
        }
        const auto token = expression.substr(begin, i - begin);
        if (radixOf(token) != 10 || opInfo(token, true).precedence > 0 || token == "NOT") {
          return true;
        }
      }
      return false;
    }

    std::optional<IntegerExpression> lower() {
      auto lowered = parse(1, 0);
      if (!lowered || !m_token.empty()) {
        return std::nullopt;
      }
      return IntegerExpression{std::move(*lowered), m_radix == 10 ? m_request.radix : m_radix};
    }

  private:
    struct Operator {
      std::string_view key;
      int precedence = 0;
    };

    static bool same(std::string_view a, std::string_view b) {
      return std::ranges::equal(a, b, [](char x, char y) { return std::toupper(static_cast<unsigned char>(x)) == y; });
    }

    static std::uint8_t radixOf(std::string_view token) {
      if (token.size() < 2 || token[0] != '0') {
        return 10;
      }
      switch (token[1]) {
        case 'b': case 'B': return 2;
        case 'o': case 'O': return 8;
        case 'x': case 'X': return 16;
        default: return 10;
      }
    }

    static Operator opInfo(std::string_view token, bool exactCase = false) {
      constexpr std::array ops{
        Operator{"OR", 1}, Operator{"|", 1}, Operator{"NOR", 1}, Operator{"XOR", 2},
        Operator{"AND", 3}, Operator{"&", 3}, Operator{"NAND", 3},
        Operator{"<<", 4}, Operator{">>", 4}, Operator{"SHL", 4}, Operator{"SHR", 4},
        Operator{"ROL", 4}, Operator{"ROR", 4},
        Operator{"+", 5}, Operator{"-", 5}, Operator{"*", 6}, Operator{"/", 6}, Operator{"MOD", 6}, Operator{"^", 7},
      };
      const auto it = std::ranges::find_if(ops, [token, exactCase](const auto& op) {
        return exactCase ? token == op.key : same(token, op.key);
      });
      return it == ops.end() ? Operator{} : *it;
    }

    void next() {
      while (!m_source.empty() && std::isspace(static_cast<unsigned char>(m_source.front()))) {
        m_source.remove_prefix(1);
      }
      std::size_t len = 0;
      if (m_source.starts_with("<<") || m_source.starts_with(">>")) {
        len = 2;
      } else if (!m_source.empty()) {
        do {
          ++len;
        } while (len < m_source.size() && std::isalnum(static_cast<unsigned char>(m_source.front()))
            && (std::isalnum(static_cast<unsigned char>(m_source[len])) || m_source[len] == '.'));
      }
      m_token = m_source.substr(0, len);
      m_source.remove_prefix(len);
    }

    std::string wrap(std::string_view value) const {
      const auto size = std::to_string(m_request.wordSize);
      if (m_request.signedWord) {
        const auto half = "2^" + std::to_string(m_request.wordSize - 1);
        return "(mod((" + std::string(value) + ")+" + half + ",2^" + size + ")-" + half + ")";
      }
      return "mod((" + std::string(value) + "),2^" + size + ")";
    }

    std::string lowerOp(std::string_view key, const std::string& lhs, const std::string& rhs) const {
      const auto args = std::to_string(m_request.wordSize) + (m_request.signedWord ? ",1" : ",0");
      if (key == "AND" || key == "NAND" || key == "&" || key == "OR" || key == "NOR" || key == "|") {
        const char op = key == "AND" || key == "NAND" || key == "&" ? '&' : '|';
        const auto result = "(" + lhs + op + rhs + ")";
        return key == "NAND" || key == "NOR" ? "bitcmp(" + wrap(result) + "," + args + ")" : result;
      }
      if (key == "XOR") {
        return "xor(" + wrap(lhs) + "," + wrap(rhs) + ")";
      }
      if (key == "MOD") {
        return "mod(" + wrap(lhs) + "," + wrap(rhs) + ")";
      }
      if (key == "/") {
        return "trunc(" + wrap(lhs) + "/" + wrap(rhs) + ")";
      }
      if (key == "SHL" || key == "SHR" || key == "<<" || key == ">>" || key == "ROL" || key == "ROR") {
        const auto steps = (key == "SHR" || key == ">>" || key == "ROR" ? "-(" : "(") + rhs + ")";
        if (key == "ROL" || key == "ROR") {
          return "bitrot(" + wrap(lhs) + "," + steps + "," + args + ")";
        }
        return "shift(" + wrap(lhs) + "," + steps + (m_request.signedWord ? ",1)" : ",0)");
      }
      return "(" + lhs + std::string(key) + rhs + ")";
    }

    std::optional<std::string> parse(int minPrecedence, unsigned depth) {
      if (m_token.empty() || depth >= 64) {
        return std::nullopt;
      }
      const auto token = m_token;
      next();
      std::optional<std::string> left;
      if (token == "(") {
        left = parse(1, depth + 1);
        if (!left || m_token != ")") {
          return std::nullopt;
        }
        next();
      } else if (same(token, "NOT") || token == "~" || token == "+" || token == "-") {
        // A sign binds looser than ^ (-2^2 = -4); NOT and ~ bind tighter.
        left = parse(token == "-" || token == "+" ? 7 : 8, depth + 1);
        if (!left) {
          return std::nullopt;
        }
        if (token == "-" || token == "+") {
          left = std::string(token) + "(" + *left + ")";
        } else {
          left = "bitcmp(" + wrap(*left) + "," + std::to_string(m_request.wordSize) + (m_request.signedWord ? ",1)" : ",0)");
        }
      } else if (std::isdigit(static_cast<unsigned char>(token.front()))) {
        const auto radix = radixOf(token);
        if (radix != 10) {
          m_radix = radix;
          if (token.size() == 2) {
            return std::nullopt;
          }
          std::string literal(token);
          literal[1] = static_cast<char>(std::tolower(static_cast<unsigned char>(literal[1])));
          left = std::move(literal);
        } else {
          left = std::string(token);
        }
      }

      if (!left) {
        return std::nullopt;
      }
      while (true) {
        const auto op = opInfo(m_token);
        if (op.precedence < minPrecedence) {
          break;
        }
        next();
        auto right = parse(op.precedence + (op.key == "^" ? 0 : 1), depth + 1);
        if (!right || left->size() + right->size() > 16000) {
          return std::nullopt;
        }
        left = lowerOp(op.key, *left, *right);
      }
      return left;
    }

    std::string_view m_source;
    std::string_view m_token;
    const Request& m_request;
    std::uint8_t m_radix = 10;
  };
} // namespace desk_calc
