#pragma once

#include <langinfo.h>
#include <locale.h>

#include <cctype>
#include <string>
#include <string_view>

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
    [[nodiscard]] std::string unlocalize(std::string_view input) const {
      std::string result;
      for (std::size_t i = 0; i < input.size();) {
        if (input.substr(i).starts_with(m_decimal)) {
          result += '.';
          i += m_decimal.size();
        } else if (m_decimal != "." && input[i] == ';') {
          result += ',';
          ++i;
        } else if (!m_group.empty() && i > 0 && input.substr(i).starts_with(m_group)
            && i + m_group.size() < input.size()
            && digit(input[i - 1]) && digit(input[i + m_group.size()])) {
          i += m_group.size();
        } else {
          result += input[i++];
        }
      }
      return result;
    }

  private:
    static bool digit(char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; }
    std::string m_decimal;
    std::string m_group;
  };
} // namespace desk_calc
