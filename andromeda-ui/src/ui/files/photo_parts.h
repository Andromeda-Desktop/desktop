#pragma once

#include "ui/files/photo_edit.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

// The parts of a photo that have a light of their own (rulebook 9.19): their masks, how a mask follows the edges in the
// photo, and who finds the thing at a point. Everything but Finder is a pure function on plain buffers.
namespace photo_parts {

  using photo_edit::Mask;
  using MaskPtr = std::shared_ptr<const Mask>;

  // The masks of one photo all have this size.
  [[nodiscard]] photo_edit::Size maskSize(photo_edit::Size photo);
  // The untouched photo at that size, for Guide and dab().
  [[nodiscard]] photo_edit::Picture guidePicture(const std::uint8_t* rgba, photo_edit::Size photo);

  // Finds how a mask follows the colours of the photo around each of its pixels (the guided filter of He, Sun and Tang),
  // so a coarse edge comes to lie on the photo's own.
  class Guide {
  public:
    // How much of a pixel belongs to the part: red, green and blue (0 to 1) times the first three, plus the last.
    using Line = std::array<float, 4>;

    Guide(const photo_edit::Picture& photo, int radius);

    [[nodiscard]] std::vector<Line> lines(const Mask& mask) const;
    // The mask with its edges on the photo's.
    [[nodiscard]] Mask snapped(const Mask& mask) const;
    [[nodiscard]] int width() const { return m_width; }
    [[nodiscard]] int height() const { return m_height; }

  private:
    int m_width = 0;
    int m_height = 0;
    int m_radius = 0;
    std::vector<std::array<float, 3>> m_colour;
    std::vector<std::array<float, 3>> m_mean;
    std::vector<std::array<float, 6>> m_inverse; // of the colours' covariance: rr rg rb gg gb bb
  };
  // The radius for a mask that was drawn or found, and the one that carries a finished mask to a larger size.
  inline constexpr int kSnap = 8;
  inline constexpr int kEnlarge = 2;
  // How far around a pixel the colours inside and outside a found mask count.
  inline constexpr int kNear = 36;

  // A mask at any size of its photo.
  class Cover {
  public:
    Cover(const Guide& guide, const Mask& mask);
    // `out` gets the cover, 0 to 1, of `pixels` untouched pixels that begin at u, v (0 to 1 across the untouched photo)
    // and lie du, dv apart. False when none of them belongs to the part: `out` is then not written.
    bool row(const std::uint8_t* rgba, std::size_t pixels, float u, float v, float du, float dv, float* out) const;

  private:
    std::vector<Guide::Line> m_lines;
    std::vector<std::uint8_t> m_any; // per tile, whether something of the part is in reach
    int m_width = 0;
    int m_height = 0;
    int m_tilesAcross = 0;
  };

  // Where a point of the turned photo lies on the untouched one, 0 to 1 each way: u + across * uAcross + down * uDown.
  struct Way {
    float u = 0.0F;
    float v = 0.0F;
    float uAcross = 1.0F;
    float vAcross = 0.0F;
    float uDown = 0.0F;
    float vDown = 1.0F;
    [[nodiscard]] photo_edit::Point operator()(float across, float down) const {
      return {.x = u + (across * uAcross) + (down * uDown), .y = v + (across * vAcross) + (down * vDown)};
    }
  };
  [[nodiscard]] Way wayBack(int turns, bool mirror);

  // A rectangle of a photo, 0 to 1 each way.
  struct Bounds {
    float left = 0.0F;
    float top = 0.0F;
    float right = 1.0F;
    float bottom = 1.0F;
    bool operator==(const Bounds&) const = default;
  };
  // Where the mask lies on its photo.
  [[nodiscard]] Bounds boundsOf(const Mask& mask);
  // The same rectangle on the turned photo.
  [[nodiscard]] Bounds turnedBounds(const Bounds& untouched, int turns, bool mirror);

  // How four parts at most cover `shown`, untouched pixels of this region of the turned photo: the first in its red, then
  // green, blue and alpha. photo_shader::setParts reads it.
  [[nodiscard]] photo_edit::Picture packed(const photo_edit::Picture& shown, const Bounds& region, const Way& back, std::span<const Cover* const> parts);
  // The mask as it lies on the turned photo.
  [[nodiscard]] Mask turned(const Mask& mask, int turns, bool mirror);

  // What the finder's model says about each cell of its grid, above 0 = in the thing, as a mask. The whole photo fills the
  // whole grid, `side` cells each way. Where the model hardly knows, the colours of `photo`
  // (guidePicture()) decide; specks and pinholes are left out.
  [[nodiscard]] Mask fromScores(std::span<const std::int8_t> scores, int side, const photo_edit::Picture& photo);

  // What one touch of the brush takes: from its middle outwards, up to an edge in the photo. x, y and radius in mask pixels.
  void dab(Mask& mask, const photo_edit::Picture& guide, float x, float y, float radius);

  // All of a round, whatever is in it.
  void round(Mask& mask, float x, float y, float radius);

  [[nodiscard]] Mask together(const Mask& a, const Mask& b);
  [[nodiscard]] Mask without(const Mask& a, const Mask& b);
  [[nodiscard]] Mask everythingBut(const Mask& a);
  // How much of the photo a mask covers, 0 to 1.
  [[nodiscard]] double share(const photo_edit::Mask& mask);
  [[nodiscard]] bool empty(const Mask& mask);

  // What the parts of one photo are worked out with; making it takes a moment.
  class Edges {
  public:
    explicit Edges(photo_edit::Picture photo); // guidePicture()
    // What the finder found, with its edge on the photo's.
    [[nodiscard]] Mask found(const Mask& mask) const;

    photo_edit::Picture picture;
    Guide snap;
    Guide enlarge;
  };

  // Finds the thing at a point of a photo. The host runs it in a helper; without one the brush still works.
  class Finder {
  public:
    enum class State : std::uint8_t {
      None,     // this build or this computer has no finder
      Absent,   // it needs its download first
      Loading,  // downloading
      Offline,  // the download did not get through
      NoSpace,
      Failed,
      Starting, // looking at the photo
      Ready,
      NoMemory, // too little of it is free to look at the photo
    };
    virtual ~Finder() = default;

    [[nodiscard]] virtual State state() const = 0;
    [[nodiscard]] virtual float progress() const = 0;     // of the download, 0 to 1
    [[nodiscard]] virtual std::string size() const = 0; // of the download, "48 MB"
    // Looks at the photo, if the download is here. Only the first call that finds it does something.
    virtual void start(std::shared_ptr<const Edges> photo) = 0;
    // Also has another go where the photo could not be looked at.
    virtual void download() = 0;
    virtual void cancelDownload() = 0;
    // `done` gets the thing at u, v (0 to 1 across the untouched photo), its edges on the photo's; null when there is
    // none. A new question replaces one that has not begun yet, whose `done` is then never called.
    virtual void find(float u, float v, std::function<void(MaskPtr)> done) = 0;

    std::function<void()> onChange; // state() or progress()
  };

} // namespace photo_parts
