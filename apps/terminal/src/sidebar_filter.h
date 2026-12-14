#pragma once

#include "session_list.h"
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

    [[nodiscard]] bool matches(const SessionInfo& session) const {
      return m_needle.empty() || StringUtils::toLower(session.name).contains(m_needle) ||
             StringUtils::toLower(session.cwd).contains(m_needle);
    }

  private:
    std::string m_query;
    std::string m_needle;
  };

} // namespace term
