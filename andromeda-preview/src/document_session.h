#pragma once

#include "image_loader.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace preview {

  struct DocumentInfo {
    enum class Kind { Pdf, Image };
    Kind kind;
    std::size_t pages;
    double width;
    double height;
  };

  struct DocumentFrame {
    enum class Format { OpaqueBgra, StraightRgba };
    Format format;
    Pixels pixels;
  };

  struct DocumentMatch {
    std::string text;
    double x;
    double y;
    double width;
    double height;
  };

  // One immutable snapshot per session. Main-thread only. False rejects a request before dispatch;
  // each accepted request completes once unless the caller destroys its session first.
  class DocumentSession {
  public:
    using Opened = std::function<void(std::optional<DocumentInfo>)>;
    using Rendered = std::function<void(std::optional<DocumentFrame>)>;
    using Found = std::function<void(std::optional<std::vector<DocumentMatch>>)>;

    virtual ~DocumentSession() = default;
    [[nodiscard]] virtual bool connected() const = 0;
    [[nodiscard]] virtual bool render(std::size_t page, unsigned widthPx, Rendered reply) = 0;
    // Matches ignore case and diacritics; nullopt is failure; bounds are top-left upright page points.
    [[nodiscard]] virtual bool matches(std::size_t page, std::string text, Found reply) = 0;
  };

} // namespace preview
