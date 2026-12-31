#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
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

  // A part of the surface, each length a share of it from its top left, and the points it is read at.
  struct Box {
    float x = 0.0F;
    float y = 0.0F;
    float width = 1.0F;
    float height = 1.0F;
    int across = 0;
    int down = 0;
  };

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
    // What stands in front of a clock in the picture as it is now, on a surface `shape` times as wide as high: a byte
    // for each point of `box`, 255 = all of it. False where nothing in the art ever does.
    [[nodiscard]] virtual bool front(float /*shape*/, const Box& /*box*/, std::vector<std::uint8_t>& /*out*/) const {
      return false;
    }

  protected:
    explicit Art(Kind kind);

  private:
    Kind m_kind;
    std::uint64_t m_id;
  };

  // Reads the art whose still is `still`, sized for a surface of `width` x `height` pixels. Null and a line in the log
  // when its files are not all there.
  [[nodiscard]] std::shared_ptr<Art> readArt(const std::string& still, int width, int height);

  // The still, never wider than `width`, with what stands in front of a clock in its alpha.
  struct Depth {
    Pixels picture;
    int stillWidth = 0;
    int stillHeight = 0;
    // The largest share of the picture's width that what stands in front moves by.
    float sway = 0.0F;
  };
  // Nullopt when nothing in it stands in front.
  [[nodiscard]] std::optional<Depth> readDepth(const std::string& still, int width);

} // namespace live
