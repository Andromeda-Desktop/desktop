#pragma once

#include "helper_client.h"

#include <memory>
#include <optional>
#include <string>

class Node;

namespace preview {
  struct TextCard {
    enum class Ink : std::uint8_t { Plain, Heading, Emphasis, Header, Numeric, Keyword, String, Comment };
    struct Run {
      Ink ink;
      std::string text;
    };
    std::vector<std::vector<Run>> rows;
    std::uint32_t style = 0;
    std::uint32_t more = 0;
    bool truncated = false;

    [[nodiscard]] bool table() const { return style == 2 || style == 3; }
    [[nodiscard]] bool code() const { return style >= 4; }
    [[nodiscard]] static HelperMsg request(const std::string& path);
    [[nodiscard]] static std::optional<TextCard> decode(std::span<const std::uint8_t> data);
    [[nodiscard]] static std::optional<TextCard> from(const HelperReply& reply);
    [[nodiscard]] std::unique_ptr<Node> build(float width, float height, float scale, const char* domain) const;
  };
} // namespace preview
