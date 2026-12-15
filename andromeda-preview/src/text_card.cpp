#include "text_card.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <glib.h>

namespace preview {
  HelperMsg TextCard::request(const std::string& path) {
    const auto dot = path.rfind('.');
    std::string ext = dot == std::string::npos ? std::string() : path.substr(dot + 1);
    std::ranges::transform(ext, ext.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    static constexpr std::array kSlash = {"c", "h", "cc", "cpp", "cxx", "hpp", "hh", "rs", "js", "mjs", "ts",
                                            "tsx", "jsx", "java", "kt", "go", "swift", "cs", "dart", "scala",
                                            "glsl", "frag", "vert", "qml", "css", "scss", "json", "jsonc", "zig"};
      static constexpr std::array kHash = {"py", "sh", "bash", "zsh", "fish", "rb", "pl", "toml", "yaml", "yml",
                                           "conf", "ini", "cmake", "nix", "r", "jl", "build"};
      static constexpr std::array kDash = {"lua", "luau", "sql", "hs"};
    std::uint32_t style = 0;
    if (ext == "md" || ext == "markdown" || ext == "mdown") {
      style = 1;
    } else if (ext == "csv") {
      style = 2;
    } else if (ext == "tsv") {
      style = 3;
    } else if (std::ranges::find(kSlash, ext) != kSlash.end()) {
      style = 4;
    } else if (std::ranges::find(kHash, ext) != kHash.end()) {
      style = 5;
    } else if (std::ranges::find(kDash, ext) != kDash.end()) {
      style = 6;
    }
    return {.op = op::Card, .a = style};
  }

  std::optional<TextCard> TextCard::from(const HelperReply& reply) {
    if (reply.msg.op != op::CardReply || !reply.data || reply.msg.a != reply.data->bytes().size()) {
      return {};
    }
    return decode(reply.data->bytes());
  }

  std::optional<TextCard> TextCard::decode(std::span<const std::uint8_t> data) {
    if (data.size() < 8 || data.size() > 65536 || data[0] != 1 || data[1] > 6 || data[2] > 14 || data[3] > 1) {
      return {};
    }
    TextCard card;
    card.style = data[1];
    const auto count = data[2];
    card.truncated = data[3] != 0;
    card.more = static_cast<std::uint32_t>(data[4]) | (static_cast<std::uint32_t>(data[5]) << 8)
        | (static_cast<std::uint32_t>(data[6]) << 16) | (static_cast<std::uint32_t>(data[7]) << 24);
    if (card.table() ? count > 8 || card.more > 65536 : card.more > 1) {
      return {};
    }
    data = data.subspan(8);
    for (unsigned r = 0; r < count; ++r) {
      if (data.empty() || data.front() == 0 || data.front() > (card.table() ? 8 : 32)) {
        return {};
      }
      const auto runs = data.front();
      data = data.subspan(1);
      auto& row = card.rows.emplace_back();
      std::size_t used = 0;
      for (unsigned i = 0; i < runs; ++i) {
        if (data.size() < 3 || data[0] > static_cast<std::uint8_t>(Ink::Comment)) {
          return {};
        }
        const auto ink = static_cast<Ink>(data[0]);
        const auto n = static_cast<std::size_t>(data[1] + 256U * data[2]);
        data = data.subspan(3);
        used += n;
        if (n > 512 || n > data.size() || used > (card.table() ? 4096 : 2048)
            || (card.table() && (r == 0 ? ink != Ink::Header : ink != Ink::Numeric && ink != Ink::Plain))
            || (card.code() && ink != Ink::Plain && ink < Ink::Keyword)
            || (card.style == 0 && ink != Ink::Plain) || (card.style == 1 && ink > Ink::Emphasis)) {
          return {};
        }
        const auto* bytes = reinterpret_cast<const char*>(data.data());
        if (!g_utf8_validate(bytes, static_cast<gssize>(n), nullptr)) {
          return {};
        }
        row.push_back({ink, std::string(bytes, n)});
        data = data.subspan(n);
      }
    }
    if (!data.empty()) {
      return {};
    }
    return card;
  }
} // namespace preview
