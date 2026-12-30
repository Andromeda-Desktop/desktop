#include "state_file.h"

#include "core/log.h"

#include <cerrno>
#include <cstring>
#include <nlohmann/json.hpp>

namespace {
  constexpr Logger kLog("state-file");
  constexpr unsigned kPrivate = 0600;
} // namespace

std::optional<std::string> readStateFile(const std::filesystem::path& path) {
  if (auto pending = andromeda::pendingFileText(path)) {
    return pending;
  }
  return andromeda::StateFile(path).read();
}

void saveStateFile(
    const std::filesystem::path& path, std::string text, std::function<bool(const std::string& old)> whole,
    andromeda::WriteDone done
) {
  andromeda::writeFileAsync(
      path, std::move(text),
      [whole = std::move(whole)](const std::filesystem::path& target, const std::string& next) {
        const andromeda::StateFile file(target);
        // Judged here, on the bytes that are about to be replaced. An empty file holds nothing to keep.
        if (const auto old = file.read(); old.has_value() && !old->empty() && whole && !whole(*old)) {
          file.damaged("not every part of it can be read");
        }
        return file.write(next, {.fileMode = kPrivate, .synced = true});
      },
      std::move(done)
  );
}

void saveStateJson(
    const std::filesystem::path& path, const nlohmann::json& doc, int indent,
    std::function<bool(const nlohmann::json& old)> whole, andromeda::WriteDone done
) {
  saveStateFile(
      path, doc.dump(indent) + '\n',
      [whole = std::move(whole)](const std::string& old) {
        const auto was = nlohmann::json::parse(old, nullptr, false);
        // A literal null holds nothing to keep.
        return was.is_null() || (!was.is_discarded() && whole(was));
      },
      std::move(done)
  );
}

bool writeStateFile(const std::filesystem::path& path, std::string_view content) {
  if (andromeda::writeFileReplacing(path, content, {.fileMode = kPrivate, .synced = true})) {
    return true;
  }
  const int error = errno;
  kLog.warn("save {}: {}", path.string(), std::strerror(error));
  errno = error;
  return false;
}

bool takeStrings(const nlohmann::json& list, std::vector<std::string>& out) {
  if (!list.is_array()) {
    return false;
  }
  bool whole = true;
  for (const auto& item : list) {
    if (item.is_string()) {
      out.push_back(item.get<std::string>());
    } else {
      whole = false;
    }
  }
  return whole;
}

std::string unknownKeys(const nlohmann::json& entry, std::initializer_list<const char*> known) {
  nlohmann::json rest = entry;
  for (const char* key : known) {
    rest.erase(key);
  }
  return rest.empty() ? std::string() : rest.dump();
}

nlohmann::json withKeys(const std::string& unknown, nlohmann::json entry) {
  if (unknown.empty()) {
    return entry;
  }
  auto all = nlohmann::json::parse(unknown);
  all.update(entry);
  return all;
}
