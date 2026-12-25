#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace desk::notes {

  // One place where a text differs: what `after` has there stands for [start, end) of `before`.
  struct Difference {
    std::size_t start = 0;
    std::size_t end = 0;
    std::string_view text;
  };

  // Where `after` differs from `before`, in order and apart: by line, each trimmed to the bytes that differ, never
  // inside a UTF-8 character. The texts of the places point into `after`.
  [[nodiscard]] std::vector<Difference> differences(std::string_view before, std::string_view after);

  // Three-way merge of note texts by line; front matter merges by key. Nothing either side added is lost. Where both
  // changed the same lines, ours follow theirs; a change both made appears once; a line one side deleted and the
  // other left alone is deleted. Line endings alone are no change.
  [[nodiscard]] std::string merge(std::string_view base, std::string_view ours, std::string_view theirs);

  // Two versions without a known common one: every line of both, the shared ones once.
  [[nodiscard]] std::string combine(std::string_view ours, std::string_view theirs);

} // namespace desk::notes
