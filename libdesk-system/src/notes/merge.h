#pragma once

#include <string>
#include <string_view>

namespace desk::notes {

  // Three-way merge of note texts by line; front matter merges by key. Nothing either side added is lost. Where both
  // changed the same lines, ours follow theirs; a change both made appears once; a line one side deleted and the
  // other left alone is deleted. Line endings alone are no change.
  [[nodiscard]] std::string merge(std::string_view base, std::string_view ours, std::string_view theirs);

  // Two versions without a known common one: every line of both, the shared ones once.
  [[nodiscard]] std::string combine(std::string_view ours, std::string_view theirs);

} // namespace desk::notes
