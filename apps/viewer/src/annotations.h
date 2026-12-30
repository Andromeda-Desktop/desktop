#pragma once

#include "document_model.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

// Request bodies for the helper's OP_ANNOT_ADD (andromeda-preview/helper/src/edit.rs) and the saved signatures.
// Coordinates are points, origin top left of the page.
namespace viewer::annot {

  struct Point {
    float x = 0.0F;
    float y = 0.0F;
  };
  using Stroke = std::vector<Point>;

  // For a mark on words, a box for each of their lines.
  [[nodiscard]] std::vector<std::uint8_t> wordsBody(const std::vector<RectF>& rects);
  [[nodiscard]] std::vector<std::uint8_t> noteBody(Point at, const std::string& author, const std::string& text);
  // `pen`: how wide, in points.
  [[nodiscard]] std::vector<std::uint8_t> inkBody(const std::vector<Stroke>& strokes, float pen);
  [[nodiscard]] std::vector<std::uint8_t> shapeBody(const RectF& ends, float pen);
  [[nodiscard]] std::vector<std::uint8_t> answerBody(const std::string& author, const std::string& text);
  // pixels: premultiplied BGRA (cairo ARGB32), stride width * 4.
  [[nodiscard]] std::vector<std::uint8_t> stampBody(RectF box, std::uint32_t width, std::uint32_t height,
                                                    const std::vector<std::uint8_t>& pixels);
  // How typed words look.
  struct Look {
    float size = 12.0F; // points
    std::uint32_t rgb = 0;
    std::uint32_t font = 0; // of the file, which writes the letters it has; 0: none
    bool bold = false;
    bool italic = false;
    std::string family = "Helvetica"; // of this computer, nearest to it
    bool operator==(const Look&) const = default;
  };
  [[nodiscard]] std::vector<std::uint8_t> lookBytes(const Look& look);
  struct LineLook {
    Look look;
    std::optional<float> baseline; // from the top of the page
  };
  // The data of a TypeReply; nullopt when it is not whole.
  [[nodiscard]] std::optional<LineLook> readLook(std::span<const std::uint8_t> bytes);
  // Words typed on the page: where their first line begins on its baseline.
  [[nodiscard]] std::vector<std::uint8_t> textBody(Point at, const Look& look, const std::string& text);
  // A sealed memfd holding `bytes`; -1 on failure. The caller closes it.
  [[nodiscard]] int sealedMemfd(const std::vector<std::uint8_t>& bytes);

  struct Signature {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint8_t> pixels; // premultiplied BGRA, stride width * 4
  };
  // The picture turned by `quarters` clockwise (negative: back).
  [[nodiscard]] Signature turned(const Signature& image, int quarters);
  // The saved signatures, the one used last first. A signature of an older Viewer moves in with them.
  [[nodiscard]] std::vector<std::filesystem::path> signatures();
  [[nodiscard]] std::optional<Signature> loadSignature(const std::filesystem::path& path);
  // Keeps the picture and makes it the one used last; empty when it could not be written. It waits for the disk, so
  // it belongs off the loop.
  std::filesystem::path saveSignature(const Signature& image);
  void useSignature(const std::filesystem::path& path); // the one used last
  void removeSignature(const std::filesystem::path& path);

  // Pen strokes in pad px as smooth black lines on transparent, `scale` pixels per pad px.
  [[nodiscard]] Signature drawSignature(const std::vector<Stroke>& strokes, std::uint32_t width, std::uint32_t height,
                                        float scale = 1.0F);
  // A name in the slanted letters of a Pango font family.
  [[nodiscard]] Signature typeSignature(const std::string& name, const std::string& family);
  // Without the empty edges; empty when nothing is drawn.
  [[nodiscard]] Signature trimmed(const Signature& image);

} // namespace viewer::annot
