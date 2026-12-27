#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

// The photo edits of the Gallery (rulebook 9.19): what an edit is, where its crop may lie, and the pixels it gives.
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

  // A place on the turned photo: from its middle, in lengths of its longer side.
  struct Point {
    float x = 0.0F;
    float y = 0.0F;
    bool operator==(const Point&) const = default;
  };
  // Something drawn on the photo, or a part of it that is hidden. It turns and tilts with the photo; a text and a box
  // stay upright through a quarter turn. photo_marks.h draws it.
  struct Mark {
    enum class Kind : std::uint8_t { Pen, Marker, Arrow, Box, Text, Blur, Solid };
    Kind kind = Kind::Pen;
    std::uint32_t ink = 0xFFFFFF;
    float size = 0.005F;    // the line's width or the text's height, in lengths of the photo's longer side
    float degrees = 0.0F;   // Box, Text, Blur, Solid: clockwise against the photo
    // Pen, Marker: the line. Arrow: tail and head. Text: its middle. Box, Blur, Solid: the middle, then half the size.
    std::vector<Point> points;
    std::string text;

    bool operator==(const Mark&) const = default;
    [[nodiscard]] bool hides() const { return kind == Kind::Blur || kind == Kind::Solid; }
    [[nodiscard]] bool framed() const { return kind == Kind::Box || hides(); } // it has half a size
  };
  inline constexpr std::array<const char*, 7> kMarkNames{"pen", "marker", "arrow", "box", "text", "blur", "solid"};

  struct Picture {
    std::vector<std::uint8_t> rgba;
    int width = 0;
    int height = 0;
    bool operator==(const Picture&) const = default;
  };
  // A place that something was taken out of, and the pixels that stand there now. photo_fill.h works them out once, so a
  // saved edit gives the same picture again.
  struct Patch {
    int x = 0; // its top left corner on the untouched photo, in pixels
    int y = 0;
    int attempt = 0; // how often another filling was asked for
    Picture picture; // alpha 255 = it stands here, 0 = the photo's own pixel does
    bool operator==(const Patch&) const = default;
  };
  using PatchPtr = std::shared_ptr<const Patch>; // never null in a recipe
  struct Size {
    int width = 0;
    int height = 0;
  };
  // Lays the patches on the rgba of a rectangle of the photo that begins at left, top. `clear`: only leaves nothing there.
  void mend(std::uint8_t* rgba, Size size, int left, int top, std::span<const PatchPtr> patches, bool clear = false);
  inline constexpr std::size_t kMostPatches = 100;

  // What a camera's raw file holds past the photo made from it: a second picture of the same size with the same values on
  // a scale that goes on past white and is fine in the dark (andromeda_raw::far has it). Its alpha is 0 where it says
  // nothing. The photo itself stays what shows until a light asks for more.
  struct Beyond {
    const std::uint8_t* rgba = nullptr;
    float top = 1.0F; // the lightest value there is, 1 = white
    [[nodiscard]] explicit operator bool() const { return rgba != nullptr; }
  };
  [[nodiscard]] float topOf(const std::uint8_t* beyond, Size size);
  // How much of what lies past white a light brings back, 0 to 1.
  [[nodiscard]] float recovered(const Grade& grade);

  // Which pixels of the untouched photo belong to a part of it, 255 = all of the pixel.
  struct Mask {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> cover;
    bool operator==(const Mask&) const = default;
  };
  inline constexpr int kMaskPx = 1024; // its longer side at most
  // A part of the photo with a light of its own, over the whole photo's. photo_parts.h finds and brushes its mask.
  struct Part {
    std::shared_ptr<const Mask> mask; // never null in a recipe
    Grade grade;
    bool operator==(const Part& other) const { return grade == other.grade && (mask == other.mask || (mask && other.mask && *mask == *other.mask)); }
  };
  inline constexpr std::size_t kMostParts = 8;

  // What people changed, always counted from the untouched photo. Applied in this order: what was taken out, quarter turns,
  // mirror, straighten, crop, light, the parts' light.
  struct Recipe {
    std::vector<PatchPtr> patches{}; // the later ones on top; the same ones are equal
    int turns = 0;       // quarter turns clockwise, 0 to 3
    bool mirror = false; // left and right swapped, after the turns
    float degrees = 0.0F; // straighten, clockwise, -kMaxDegrees to kMaxDegrees
    // The crop's middle, counted from the photo's middle, and its size, as shares of the turned photo's width and height.
    float cx = 0.0F;
    float cy = 0.0F;
    float cw = 1.0F;
    float ch = 1.0F;
    Grade grade;
    std::vector<Part> parts; // each over the ones before it
    std::vector<Mark> marks; // the later ones on top, and all of them over the light

    bool operator==(const Recipe&) const = default;
    [[nodiscard]] bool untouched() const { return *this == Recipe{}; }
    // Only quarter turns and a mirror: a file format with an orientation tag needs no new pixels for these.
    [[nodiscard]] bool onlyTurned() const;
  };

  // The recipe without the parts that change nothing: one just pressed has no light yet.
  [[nodiscard]] Recipe worn(Recipe recipe);

  inline constexpr float kMaxDegrees = 45.0F;

  // The photo's size after its quarter turns.
  [[nodiscard]] Size turnedSize(Size photo, int turns);
  // The size of the finished picture in pixels, at least 1 x 1.
  [[nodiscard]] Size resultSize(Size photo, const Recipe& recipe);

  // Every value in range and the crop inside the photo; for a recipe read from a file.
  [[nodiscard]] Recipe cleaned(Recipe recipe, Size photo);
  // The marks as they can be kept. The editor and the file use this one rule, so no mark on screen is missing from the file.
  inline constexpr std::size_t kMostMarks = 500;
  inline constexpr std::size_t kMostPoints = 20000;
  [[nodiscard]] std::vector<Mark> cleanedMarks(std::vector<Mark> marks);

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
  // The same for one colour of any fineness, 0 to 1 each.
  class FineLight {
  public:
    explicit FineLight(const Grade& grade);
    [[nodiscard]] std::array<float, 3> operator()(const std::array<float, 3>& colour) const;

  private:
    std::array<std::vector<float>, 3> m_table;
    float m_color = 1.0F;
  };

  // Brightness and contrast that suit the photo, read from a sample of its pixels. The rest of the recipe is kept.
  // With `beyond`, highlights that the photo lost come back too.
  [[nodiscard]] Recipe automatic(Recipe recipe, const std::uint8_t* rgba, Size size, Beyond beyond = {});

  // Where the pixel x, y of the turned photo stands in the untouched one, counted in pixels.
  [[nodiscard]] std::size_t pixelAt(Size photo, const Recipe& recipe, int x, int y);

  // The finished picture without its marks. Without straightening every pixel is a pixel of the photo; with it they are resampled
  // (Catmull-Rom). Uses up to `threads` threads; 0 = by core count. `clear`: `rgba` is a `Beyond` itself, which says
  // nothing of a patch.
  [[nodiscard]] Picture render(const std::uint8_t* rgba, Size photo, const Recipe& recipe, unsigned threads = 0, Beyond beyond = {},
                               bool clear = false);

  // The whole picture at a smaller size, each pixel the average of the ones it covers.
  [[nodiscard]] Picture shrunk(const std::uint8_t* rgba, Size size, int width, int height);
  // At most `longest` pixels on its longer side; a smaller picture stays as it is.
  [[nodiscard]] Picture preview(const std::uint8_t* rgba, Size size, int longest);
  // That preview of a photo with the patches on it.
  [[nodiscard]] Picture mended(Picture preview, const std::uint8_t* rgba, Size size, std::span<const PatchPtr> patches, bool clear = false);

} // namespace photo_edit
