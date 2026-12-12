#pragma once

#include <langinfo.h>
#include <locale.h>

#include <cctype>
#include <string>
#include <string_view>
#include <vector>

namespace desk_calc {
  class EvaluationLocale {
  public:
    explicit EvaluationLocale(const std::string& name) {
      if (locale_t locale = newlocale(LC_NUMERIC_MASK, name.c_str(), nullptr)) {
        m_decimal = nl_langinfo_l(RADIXCHAR, locale);
        m_group = nl_langinfo_l(THOUSEP, locale);
        freelocale(locale);
      }
      if (m_decimal.empty()) {
        m_decimal = ".";
      }
    }

    [[nodiscard]] const std::string& decimal() const { return m_decimal; }
    // A group separator of "," between digits reads as a thousands mark, except inside a call's parentheses or
    // brackets, where libqalculate takes "," as the argument separator.
    [[nodiscard]] std::string unlocalize(std::string_view input) const {
      std::string result;
      std::vector<bool> argumentLists;
      for (std::size_t i = 0; i < input.size();) {
        const char c = input[i];
        if (input.substr(i).starts_with(m_decimal)) {
          result += '.';
          i += m_decimal.size();
        } else if (m_decimal != "." && c == ';') {
          result += ',';
          ++i;
        } else if (!m_group.empty() && i > 0 && input.substr(i).starts_with(m_group)
            && i + m_group.size() < input.size()
            && digit(input[i - 1]) && digit(input[i + m_group.size()])
            && !(m_group == "," && !argumentLists.empty() && argumentLists.back())) {
          i += m_group.size();
        } else {
          if (c == '(' || c == '[') {
            argumentLists.push_back(c == '[' || followsName(input, i));
          } else if ((c == ')' || c == ']') && !argumentLists.empty()) {
            argumentLists.pop_back();
          }
          result += c;
          ++i;
        }
      }
      return result;
    }

  private:
    static bool digit(char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; }
    static bool followsName(std::string_view input, std::size_t open) {
      while (open > 0 && std::isspace(static_cast<unsigned char>(input[open - 1]))) {
        --open;
      }
      if (open == 0) {
        return false;
      }
      const auto before = static_cast<unsigned char>(input[open - 1]);
      return std::isalnum(before) != 0 || before == '_' || before >= 0x80;
    }
    std::string m_decimal;
    std::string m_group;
  };
} // namespace desk_calc
