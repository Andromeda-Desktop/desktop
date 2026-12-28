#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <variant>
#include <vector>

using OverrideScalar = std::variant<bool, std::int64_t, double, std::string, std::vector<std::string>>;

struct OverrideRow {
  std::string name;
  std::vector<std::pair<std::string, OverrideScalar>> values;

  bool operator==(const OverrideRow&) const = default;
};

// Rows of tables, written in the order given. With an empty `orderKey` they are an array of tables; otherwise a table
// of tables by `name`, with the array of names under `orderKey` beside it.
struct OverrideRows {
  std::vector<OverrideRow> rows;
  std::string orderKey;

  bool operator==(const OverrideRows&) const = default;
};

using ConfigOverrideValue =
    std::variant<bool, std::int64_t, double, std::string, std::vector<std::string>, OverrideRows>;
