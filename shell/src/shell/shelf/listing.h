#pragma once
#include "shell/shelf/held_files.h"
namespace shelf {
  enum class Tab { Recent, Downloads, Screenshots };
  struct Listing {
    Paths paths;
    std::vector<std::size_t> starts;
    std::vector<std::string> groups;
    bool limited = false;
  };
  std::filesystem::path folder(Tab, const std::string& screenshots);
  Listing list(Tab, const std::string& screenshots, const std::string& query);
}
