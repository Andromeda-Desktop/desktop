#include "config/output_selector.h"

#include "util/string_utils.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <initializer_list>

bool outputMatchesSelector(const std::string& match, const WaylandOutput& output) {
  // Exact connector name match.
  if (!output.connectorName.empty() && match == output.connectorName) {
    return true;
  }

  // Each identity field is searched independently so selector semantics don't depend on
  // whether the compositor advertised output management, nor on any join order.
  return std::ranges::any_of(
      std::initializer_list{&output.description, &output.make, &output.model, &output.serialNumber},
      [&](const std::string* field) { return StringUtils::containsWholeToken(*field, match); }
  );
}
