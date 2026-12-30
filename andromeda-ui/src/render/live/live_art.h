#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

// A live wallpaper of our own: a picture in layers that a program of its own moves on the GPU, over the still of its
// first frame. Its files are the program's assets, never the user's.
namespace live {

  // A layer of it.
  struct Pixels {
    int width = 0;
    int height = 0;
    // Emptied once they are on the GPU: an art that outlives its context is read again.
    std::vector<std::uint8_t> rgba;
  };
  // Reads one, never wider than `width`. False and a line in the log when it cannot be read.
  [[nodiscard]] bool readPixels(const std::filesystem::path& file, int width, Pixels& out);

  class Art {
  public:
    enum class Kind : std::uint8_t { Sakura, Galaxy };

    virtual ~Art() = default;
    Art(const Art&) = delete;
    Art& operator=(const Art&) = delete;

    [[nodiscard]] Kind kind() const noexcept { return m_kind; }
    // Unique per read: the GPU copies are cached by it.
    [[nodiscard]] std::uint64_t id() const noexcept { return m_id; }
    // Moves on to `seconds` since its first frame. Never back.
    virtual void to(double seconds) = 0;

  protected:
    explicit Art(Kind kind);

  private:
    Kind m_kind;
    std::uint64_t m_id;
  };

  // Reads the art whose still is `still`, sized for a surface of `width` x `height` pixels. Null and a line in the log
  // when its files are not all there.
  [[nodiscard]] std::shared_ptr<Art> readArt(const std::string& still, int width, int height);

} // namespace live
