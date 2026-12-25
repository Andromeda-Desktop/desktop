#pragma once

#include "util/string_utils.h"

#include <string>

namespace term {

  class SidebarFilter {
  public:
    void set(const std::string& query) {
      m_query = query;
      m_needle = StringUtils::toLower(query);
    }

    void clear() { set({}); }
    [[nodiscard]] const std::string& query() const { return m_query; }

    // `name` as the row shows it.
    [[nodiscard]] bool matches(const std::string& name, const std::string& cwd) const {
      return m_needle.empty() || StringUtils::toLower(name).contains(m_needle) ||
             StringUtils::toLower(cwd).contains(m_needle);
    }

  private:
    std::string m_query;
    std::string m_needle;
  };

} // namespace term
