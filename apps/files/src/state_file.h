#pragma once

#include "protocols/async_file_writer.h"

#include <filesystem>
#include <functional>
#include <initializer_list>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Files' state and settings files, each replaced whole through andromeda::StateFile: private, on the disk, a link
// stays, and a file that cannot be read is left alone.

// The file as its newest save leaves it; nullopt when there is none or it cannot be read (logged).
[[nodiscard]] std::optional<std::string> readStateFile(const std::filesystem::path& path);

// Replaces the file on the writer thread, in the order of the calls. An old file that `whole` refuses is first kept as
// <name>.broken, and when that fails nothing is written. `done` runs on the loop.
void saveStateFile(
    const std::filesystem::path& path, std::string text, std::function<bool(const std::string& old)> whole = {},
    andromeda::WriteDone done = {}
);

// The same for a JSON list or object; `whole` says whether its reader takes every part of the old one.
void saveStateJson(
    const std::filesystem::path& path, const nlohmann::json& doc, int indent,
    std::function<bool(const nlohmann::json& old)> whole, andromeda::WriteDone done = {}
);

// Replaces the file on the calling thread, for workers. False: the old file stays; logged, errno kept.
bool writeStateFile(const std::filesystem::path& path, std::string_view content);

// Adds the strings of a JSON list to `out`; false when it is not a list or holds something else.
bool takeStrings(const nlohmann::json& list, std::vector<std::string>& out);

// An entry may hold keys of a newer version: unknownKeys() keeps them, as JSON, and withKeys() puts them back.
[[nodiscard]] std::string unknownKeys(const nlohmann::json& entry, std::initializer_list<const char*> known);
[[nodiscard]] nlohmann::json withKeys(const std::string& unknown, nlohmann::json entry);
