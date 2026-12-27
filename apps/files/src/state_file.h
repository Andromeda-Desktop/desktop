#pragma once

#include <filesystem>
#include <nlohmann/json_fwd.hpp>
#include <string_view>

// Replaces a state file (JSON, TSV) whole or not at all: a temp file, fsync, checked rename. A full disk or a crash
// keeps the old file instead of a truncated one. Makes the parent folders. False: the old file stays; logged.
bool writeStateFile(const std::filesystem::path& path, std::string_view content);

// writeStateFile for a JSON list or object. A file that is not one, such as after a typing error by hand, was read as
// empty: it is kept as <name>.bad first, and when that fails nothing is written.
bool writeStateJson(const std::filesystem::path& path, const nlohmann::json& doc, int indent = -1);
