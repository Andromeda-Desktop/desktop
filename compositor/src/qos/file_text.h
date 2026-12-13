#pragma once

#include <string>

namespace andromeda::qos {

  // The whole text of a small procfs or cgroupfs file; empty when it cannot be opened or read. A /proc file of a
  // process that exits after open fails read() with ESRCH, which reads as an absent file too.
  [[nodiscard]] std::string readFile(const std::string& path);

} // namespace andromeda::qos
