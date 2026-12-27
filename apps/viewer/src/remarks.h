#pragma once

#include "document_model.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

// What people say to each other on a document: its marks with their words, the answers, and which are done.
namespace viewer {

  struct Answer {
    std::uint32_t id = 0;
    std::optional<std::int64_t> time; // seconds since 1970
    std::string author;
    std::string text;
  };

  struct Remark {
    std::uint32_t id = 0;
    std::size_t page = 0;
    std::uint32_t kind = 0; // preview::kAnnot*
    std::uint32_t rgb = 0;
    bool done = false;
    RectF area; // points of the file, origin top left
    std::optional<std::int64_t> time;
    std::string author;
    std::string text;  // what it says
    std::string quote; // the words it stands on
    std::vector<Answer> answers;
  };

  // The data of a RemarksReply; empty when it is not whole.
  [[nodiscard]] std::vector<Remark> readRemarks(std::span<const std::uint8_t> bytes, std::size_t count);

  // The order of the list: those that are open as they stand in the document, then those that are done.
  struct RemarkOrder {
    std::vector<std::size_t> open;
    std::vector<std::size_t> done;
  };
  [[nodiscard]] RemarkOrder remarkOrder(const std::vector<Remark>& remarks);

} // namespace viewer
