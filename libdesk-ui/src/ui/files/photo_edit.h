#pragma once

#include <array>
#include <cstdint>
#include <vector>

// The photo edits of the Gallery (rulebook 9.17): what an edit is, where its crop may lie, and the pixels it gives.
// Pure functions on plain buffers, so the preview and the saved file come from the same code.
namespace photo_edit {

  // The light and the colours, each -1 to 1, 0 = as taken. photo_shader.h draws the same formula live.
  struct Grade {
    float brightness = 0.0F;
    float contrast = 0.0F;
    float highlights = 0.0F;
    float shadows = 0.0F;
    float warmth = 0.0F;
    float tint = 0.0F;  // green to magenta
    float color = 0.0F; // -1 = black and white
    int look = 0;          // of kLooks, under the values above
    float strength = 1.0F; // of the look, 0 to 1

    bool operator==(const Grade&) const = default;
    [[nodiscard]] bool lightUntouched() const { return brightness == 0.0F && contrast == 0.0F && highlights == 0.0F && shadows == 0.0F; }
    [[nodiscard]] bool colorUntouched() const { return warmth == 0.0F && tint == 0.0F && color == 0.0F; }
  };
  // Every value of a grade with its name in a saved edit; the geometry of the E2E tests uses the same names.
  struct GradeValue {
    const char* name;
    float Grade::* at;
  };
  inline constexpr std::array<GradeValue, 7> kGradeValues{{{"brightness", &Grade::brightness}, {"contrast", &Grade::contrast},
      {"highlights", &Grade::highlights}, {"shadows", &Grade::shadows}, {"warmth", &Grade::warmth}, {"tint", &Grade::tint},
      {"color", &Grade::color}}};

  // A ready mix, all of it at full strength. Its name goes into saved edits, so it stays what it is.
  struct Look {
    const char* name;
    Grade grade;
    float fade = 0.0F; // how far black is lifted
  };
  inline constexpr std::array<Look, 8> kLooks{{
      {.name = "none", .grade = {}},
      {.name = "clear", .grade = {.contrast = 0.22F, .shadows = 0.3F, .color = 0.2F}},
      {.name = "gold", .grade = {.brightness = 0.06F, .shadows = 0.25F, .warmth = 0.5F, .color = 0.1F}},
      {.name = "dusk", .grade = {.contrast = 0.1F, .warmth = -0.4F, .tint = 0.4F}},
      {.name = "film", .grade = {.contrast = 0.06F, .highlights = -0.2F, .warmth = 0.2F, .color = -0.22F}, .fade = 0.11F},
      {.name = "soft", .grade = {.brightness = 0.18F, .contrast = -0.32F, .color = -0.12F}, .fade = 0.03F},
      {.name = "mono", .grade = {.contrast = 0.1F, .shadows = 0.1F, .color = -1.0F}},
      {.name = "ink", .grade = {.brightness = -0.06F, .contrast = 0.62F, .color = -1.0F}},
  }};

  // What people changed, always counted from the untouched photo. Applied in this order: quarter turns, mirror,
  // straighten, crop, light.
  struct Recipe {
    int turns = 0;       // quarter turns clockwise, 0 to 3
    bool mirror = false; // left and right swapped, after the turns
    float degrees = 0.0F; // straighten, clockwise, -kMaxDegrees to kMaxDegrees
    // The crop's middle, counted from the photo's middle, and its size, as shares of the turned photo's width and height.
    float cx = 0.0F;
    float cy = 0.0F;
    float cw = 1.0F;
    float ch = 1.0F;
    Grade grade;

    bool operator==(const Recipe&) const = default;
    [[nodiscard]] bool untouched() const { return *this == Recipe{}; }
    // Only quarter turns and a mirror: a file format with an orientation tag needs no new pixels for these.
    [[nodiscard]] bool onlyTurned() const;
  };

  inline constexpr float kMaxDegrees = 45.0F;

  struct Size {
    int width = 0;
    int height = 0;
  };
  // The photo's size after its quarter turns.
  [[nodiscard]] Size turnedSize(Size photo, int turns);
  // The size of the finished picture in pixels, at least 1 x 1.
  [[nodiscard]] Size resultSize(Size photo, const Recipe& recipe);

  // Every value in range and the crop inside the photo; for a recipe read from a file.
  [[nodiscard]] Recipe cleaned(Recipe recipe, Size photo);

  // True when the crop's four corners lie on the straightened photo.
  [[nodiscard]] bool cropFits(const Recipe& recipe, Size photo);
  // The recipe with its crop shrunk about its own middle, keeping its shape, until it fits.
  [[nodiscard]] Recipe fitted(Recipe recipe, Size photo);

  // A quarter turn clockwise and a mirror of what is on screen: the crop stays on the same part of the photo.
  [[nodiscard]] Recipe turnedClockwise(Recipe recipe);
  [[nodiscard]] Recipe mirrored(Recipe recipe);

  // Which sides of the crop a drag moves; all four 0 moves the whole crop.
  struct Grip {
    int x = 0; // -1 left side, 1 right side
    int y = 0; // -1 top side, 1 bottom side
  };
  // The crop after its grip moved by dx, dy (turned photo pixels) from where the drag began. It stops at the photo's
  // edge and slides along it, and stays at least `minimum` pixels wide and high. `ratio` is the crop's width by height
  // to keep, 0 = free.
  [[nodiscard]] Recipe dragged(const Recipe& from, Size photo, Grip grip, float dx, float dy, float ratio, float minimum);
  // The largest crop of this shape about the present crop's middle, no larger than the present one's longer reach.
  [[nodiscard]] Recipe shaped(const Recipe& recipe, Size photo, float ratio);

  // A grade worked out: one table per channel (red, green, blue) in 8 bits and exact, then how far each colour goes
  // from its grey. Black stays black and white stays white, so no setting cuts off the ends of the range.
  struct Light {
    std::array<std::array<std::uint8_t, 256>, 3> table{};
    std::array<std::array<float, 256>, 3> exact{};
    float color = 1.0F; // 0 = grey, 1 = as it is
  };
  // A change here belongs in photo_shader.h too.
  [[nodiscard]] Light light(const Grade& grade);
  // `out` may be `in`. Alpha is copied.
  void applyLight(const std::uint8_t* in, std::uint8_t* out, std::size_t pixels, const Light& light);

  // Brightness and contrast that suit the photo, read from a sample of its pixels. The rest of the recipe is kept.
  [[nodiscard]] Recipe automatic(Recipe recipe, const std::uint8_t* rgba, Size size);

  struct Picture {
    std::vector<std::uint8_t> rgba;
    int width = 0;
    int height = 0;
  };
  // The finished picture. Without straightening every pixel is a pixel of the photo; with it they are resampled
  // (Catmull-Rom). Uses up to `threads` threads; 0 = by core count.
  [[nodiscard]] Picture render(const std::uint8_t* rgba, Size photo, const Recipe& recipe, unsigned threads = 0);

  // The whole picture at a smaller size, each pixel the average of the ones it covers.
  [[nodiscard]] Picture shrunk(const std::uint8_t* rgba, Size size, int width, int height);
  // At most `longest` pixels on its longer side; a smaller picture stays as it is.
  [[nodiscard]] Picture preview(const std::uint8_t* rgba, Size size, int longest);

} // namespace photo_edit
