#pragma once

#include "extract.h"

#include <sys/types.h>

#include <optional>
#include <string>

namespace andromeda::index {

  // The andromeda-index-extract process for one pass: paths go in on a pipe, text comes back framed by its size.
  class Extractor {
  public:
    Extractor();
    ~Extractor();
    Extractor(const Extractor&) = delete;
    Extractor& operator=(const Extractor&) = delete;

    [[nodiscard]] bool ok() const { return m_pid > 0; }

    // The text of path, which holds no newline; the outer nullopt when the helper crashed, took longer than 30 s or
    // broke the reply format (a header that is neither "-" nor a size of at most kMaxText).
    std::optional<std::optional<std::string>> extract(DocumentKind kind, const std::string& path);

  private:
    bool readExact(char* data, std::size_t size);

    pid_t m_pid = -1;
    int m_in = -1;
    int m_out = -1;
  };

} // namespace andromeda::index
