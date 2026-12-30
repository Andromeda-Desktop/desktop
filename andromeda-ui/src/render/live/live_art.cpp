#include "render/live/live_art.h"

#include "render/live/sakura.h"

#include <atomic>
#include <filesystem>

namespace live {

  namespace {
    std::uint64_t nextId() {
      static std::atomic<std::uint64_t> last{0};
      return ++last;
    }
  } // namespace

  Art::Art(Kind kind) : m_kind(kind), m_id(nextId()) {}

  std::shared_ptr<Art> readArt(const std::string& still, int width, int height) {
    const std::filesystem::path path(still);
    if (path.parent_path().filename() == "sakura") {
      return Sakura::read(path, width, height);
    }
    return nullptr;
  }

} // namespace live
