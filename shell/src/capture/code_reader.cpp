#include "capture/code_reader.h"

#include <ZXing/ReadBarcode.h>
#include <algorithm>
#include <cstddef>
#include <utility>

namespace capture {
  namespace {

    // One call of the library sees at most this many pixels a side, so a request to stop is seen soon.
    constexpr int kTile = 1280;
    // A code up to this size lies whole in a tile. A larger one is found in the reduced picture.
    constexpr int kOverlap = 400;
    // A picture up to this size is also read enlarged when nothing was found: codes with modules of one or two pixels.
    constexpr int kEnlargeUpTo = 640;
    constexpr int kEnlarge = 3;
    // Rows of a bar code that must agree, and the shortest text: letters and window edges look like short bar codes.
    constexpr int kAgreeingRows = 3;
    constexpr std::size_t kShortestLooseText = 4;

    // Luminance, opaque over white, one byte a pixel.
    struct Gray {
      int width = 0;
      int height = 0;
      std::vector<std::uint8_t> pixels;

      [[nodiscard]] const std::uint8_t* row(int y) const {
        return pixels.data() + (static_cast<std::size_t>(y) * static_cast<std::size_t>(width));
      }
      [[nodiscard]] std::uint8_t* row(int y) {
        return pixels.data() + (static_cast<std::size_t>(y) * static_cast<std::size_t>(width));
      }
    };

    [[nodiscard]] Gray makeGray(int width, int height) {
      return Gray{
          .width = width,
          .height = height,
          .pixels = std::vector<std::uint8_t>(static_cast<std::size_t>(width) * static_cast<std::size_t>(height)),
      };
    }

    [[nodiscard]] bool wholePicture(const ScreencopyImage& picture) {
      return picture.width > 0
          && picture.height > 0
          && picture.rgba.size() / 4 / static_cast<std::size_t>(picture.width)
          >= static_cast<std::size_t>(picture.height);
    }

    [[nodiscard]] std::optional<PictureArea> clip(const PictureArea& area, const ScreencopyImage& picture) {
      const std::int64_t left = std::max<std::int64_t>(area.x, 0);
      const std::int64_t top = std::max<std::int64_t>(area.y, 0);
      const std::int64_t right = std::min<std::int64_t>(std::int64_t{area.x} + area.width, picture.width);
      const std::int64_t bottom = std::min<std::int64_t>(std::int64_t{area.y} + area.height, picture.height);
      if (right <= left || bottom <= top) {
        return std::nullopt;
      }
      return PictureArea{
          .x = static_cast<int>(left),
          .y = static_cast<int>(top),
          .width = static_cast<int>(right - left),
          .height = static_cast<int>(bottom - top),
      };
    }

    [[nodiscard]] Gray grayOf(const ScreencopyImage& picture, const PictureArea& area) {
      Gray gray = makeGray(area.width, area.height);
      const std::size_t stride = static_cast<std::size_t>(picture.width) * 4;
      for (int y = 0; y < area.height; ++y) {
        const int upright = area.y + y;
        const int stored = picture.yInvert ? picture.height - 1 - upright : upright;
        const std::uint8_t* source =
            picture.rgba.data() + (static_cast<std::size_t>(stored) * stride) + (static_cast<std::size_t>(area.x) * 4);
        std::uint8_t* target = gray.row(y);
        for (int x = 0; x < area.width; ++x, source += 4) {
          const std::uint32_t luma = ((source[0] * 77U) + (source[1] * 150U) + (source[2] * 29U)) >> 8U;
          target[x] = static_cast<std::uint8_t>(((luma * source[3]) + (255U * (255U - source[3])) + 127U) / 255U);
        }
      }
      return gray;
    }

    // Each pixel is the average of factor x factor pixels; a last part that is not whole is left out.
    [[nodiscard]] Gray reduced(const Gray& source, int factor) {
      Gray small = makeGray(source.width / factor, source.height / factor);
      const auto count = static_cast<std::uint32_t>(factor * factor);
      for (int y = 0; y < small.height; ++y) {
        std::uint8_t* target = small.row(y);
        for (int x = 0; x < small.width; ++x) {
          std::uint32_t sum = 0;
          for (int dy = 0; dy < factor; ++dy) {
            const std::uint8_t* from = source.row((y * factor) + dy) + (static_cast<std::ptrdiff_t>(x) * factor);
            for (int dx = 0; dx < factor; ++dx) {
              sum += from[dx];
            }
          }
          target[x] = static_cast<std::uint8_t>(sum / count);
        }
      }
      return small;
    }

    [[nodiscard]] Gray enlarged(const Gray& source, int factor) {
      Gray large = makeGray(source.width * factor, source.height * factor);
      for (int y = 0; y < large.height; ++y) {
        const std::uint8_t* from = source.row(y / factor);
        std::uint8_t* target = large.row(y);
        for (int x = 0; x < large.width; ++x) {
          target[x] = from[x / factor];
        }
      }
      return large;
    }

    [[nodiscard]] std::optional<CodeKind> kindOf(ZXing::BarcodeFormat format) {
      using enum ZXing::BarcodeFormat;
      switch (format) {
      case QRCode:
        return CodeKind::Qr;
      case MicroQRCode:
        return CodeKind::MicroQr;
      case Aztec:
        return CodeKind::Aztec;
      case DataMatrix:
        return CodeKind::DataMatrix;
      case PDF417:
        return CodeKind::Pdf417;
      case EAN13:
        return CodeKind::Ean13;
      case EAN8:
        return CodeKind::Ean8;
      case UPCA:
        return CodeKind::UpcA;
      case UPCE:
        return CodeKind::UpcE;
      case Code128:
        return CodeKind::Code128;
      case Code93:
        return CodeKind::Code93;
      case Code39:
        return CodeKind::Code39;
      case ITF:
        return CodeKind::Itf;
      default:
        return std::nullopt;
      }
    }

    [[nodiscard]] Gray inverted(Gray gray) {
      for (std::uint8_t& pixel : gray.pixels) {
        pixel = static_cast<std::uint8_t>(255 - pixel);
      }
      return gray;
    }

    enum class Ink : std::uint8_t { Dark, Light };

    [[nodiscard]] ZXing::ReaderOptions options(Ink ink) {
      using enum ZXing::BarcodeFormat;
      const auto bars = PDF417 | EAN13 | EAN8 | UPCA | UPCE | Code128 | Code93 | Code39 | ITF;
      ZXing::ReaderOptions options;
      // The library looks for light squares on dark itself, but not for light bars: those are read inverted.
      if (ink == Ink::Light) {
        options.setFormats(bars);
      } else {
        options.setFormats(bars | QRCode | MicroQRCode | Aztec | DataMatrix);
      }
      options.setTryHarder(true);
      options.setTryRotate(true);
      options.setTryInvert(ink == Ink::Dark);
      options.setTryDownscale(true);
      options.setMinLineCount(kAgreeingRows);
      options.setEanAddOnSymbol(ZXing::EanAddOnSymbol::Ignore);
      options.setTextMode(ZXing::TextMode::Plain);
      return options;
    }

    struct Bounds {
      int left, top, right, bottom;
    };

    [[nodiscard]] Bounds boundsOf(const ReadCode& code) {
      const auto [left, right] = std::ranges::minmax(code.corners, {}, &PicturePoint::x);
      const auto [top, bottom] = std::ranges::minmax(code.corners, {}, &PicturePoint::y);
      return {.left = left.x, .top = top.y, .right = right.x, .bottom = bottom.y};
    }

    // Two parts of the picture found the same printed code.
    [[nodiscard]] bool sameCode(const ReadCode& a, const ReadCode& b) {
      if (a.kind != b.kind || a.text != b.text) {
        return false;
      }
      const Bounds x = boundsOf(a);
      const Bounds y = boundsOf(b);
      return x.left <= y.right && y.left <= x.right && x.top <= y.bottom && y.top <= x.bottom;
    }

    class Finder {
    public:
      Finder(PictureArea area, std::stop_token stop) : m_area(area), m_stop(std::move(stop)) {}

      // What the next reads look for: dark codes on light, or light bars on dark in a picture that is inverted.
      void look(Ink ink) { m_options = options(ink); }

      // Reads `part` of `gray`. One pixel of `gray` is numerator/denominator pixels of the area. False: stopped.
      bool read(const Gray& gray, const PictureArea& part, int numerator, int denominator) {
        if (m_stop.stop_requested()) {
          return false;
        }
        const ZXing::ImageView view(
            gray.row(part.y) + part.x, part.width, part.height, ZXing::ImageFormat::Lum, gray.width
        );
        for (const auto& found : ZXing::ReadBarcodes(view, m_options)) {
          add(found, part, numerator, denominator);
        }
        return true;
      }

      // `gray` in overlapping tiles.
      bool readTiles(const Gray& gray) {
        const auto starts = [](int length) {
          std::vector<int> out{0};
          while (out.back() + kTile < length) {
            out.push_back(std::min(out.back() + kTile - kOverlap, length - kTile));
          }
          return out;
        };
        for (const int y : starts(gray.height)) {
          for (const int x : starts(gray.width)) {
            const PictureArea tile{
                .x = x, .y = y, .width = std::min(kTile, gray.width - x), .height = std::min(kTile, gray.height - y)
            };
            if (!read(gray, tile, 1, 1)) {
              return false;
            }
          }
        }
        return true;
      }

      [[nodiscard]] bool empty() const { return m_codes.empty(); }

      [[nodiscard]] std::vector<ReadCode> take() {
        std::ranges::stable_sort(m_codes, [](const ReadCode& a, const ReadCode& b) {
          const Bounds x = boundsOf(a);
          const Bounds y = boundsOf(b);
          return std::pair(x.top, x.left) < std::pair(y.top, y.left);
        });
        return std::move(m_codes);
      }

    private:
      template <class Found> void add(const Found& found, const PictureArea& part, int numerator, int denominator) {
        const std::optional<CodeKind> kind = found.isValid() ? kindOf(found.format()) : std::nullopt;
        if (!kind.has_value()) {
          return;
        }
        ReadCode code{.kind = *kind, .text = found.text(), .corners = {}};
        // These two carry no check digit.
        const bool loose = *kind == CodeKind::Itf || *kind == CodeKind::Code39;
        if (code.text.empty() || (loose && code.text.size() < kShortestLooseText)) {
          return;
        }
        const auto& position = found.position();
        for (std::size_t i = 0; i < code.corners.size(); ++i) {
          const auto along = [&](int inPart, int partStart, int areaStart, int areaLength) {
            const std::int64_t scaled = (std::int64_t{inPart} + partStart) * numerator / denominator;
            return areaStart + static_cast<int>(std::clamp<std::int64_t>(scaled, 0, areaLength - 1));
          };
          code.corners[i] = {
              .x = along(position[i].x, part.x, m_area.x, m_area.width),
              .y = along(position[i].y, part.y, m_area.y, m_area.height),
          };
        }
        if (std::ranges::none_of(m_codes, [&](const ReadCode& known) { return sameCode(known, code); })) {
          m_codes.push_back(std::move(code));
        }
      }

      PictureArea m_area;
      std::stop_token m_stop;
      ZXing::ReaderOptions m_options = options(Ink::Dark);
      std::vector<ReadCode> m_codes;
    };

    // False: stopped.
    [[nodiscard]] bool readAll(Finder& finder, const Gray& gray) {
      const auto whole = [](const Gray& g) {
        return PictureArea{.x = 0, .y = 0, .width = g.width, .height = g.height};
      };
      const int longest = std::max(gray.width, gray.height);
      // Large codes first, in the picture reduced to one tile, then the small ones in full size.
      if (longest > kTile) {
        const int factor = (longest + kTile - 1) / kTile;
        if (gray.width >= factor && gray.height >= factor) {
          const Gray small = reduced(gray, factor);
          if (!finder.read(small, whole(small), factor, 1)) {
            return false;
          }
        }
      }
      if (!finder.readTiles(gray)) {
        return false;
      }
      if (finder.empty() && longest <= kEnlargeUpTo) {
        const Gray large = enlarged(gray, kEnlarge);
        return finder.read(large, whole(large), 1, kEnlarge);
      }
      return true;
    }

  } // namespace

  std::expected<std::vector<ReadCode>, CodeReadError>
  readCodes(const ScreencopyImage& picture, std::optional<PictureArea> area, std::stop_token stop) {
    if (!wholePicture(picture)) {
      return std::unexpected(CodeReadError::BadPicture);
    }
    const std::optional<PictureArea> clipped =
        clip(area.value_or(PictureArea{.x = 0, .y = 0, .width = picture.width, .height = picture.height}), picture);
    if (!clipped.has_value()) {
      return std::unexpected(CodeReadError::BadPicture);
    }
    if (stop.stop_requested()) {
      return std::unexpected(CodeReadError::Cancelled);
    }

    Gray gray = grayOf(picture, *clipped);
    Finder finder(*clipped, std::move(stop));
    for (const Ink ink : {Ink::Dark, Ink::Light}) {
      if (ink == Ink::Light) {
        gray = inverted(std::move(gray));
      }
      finder.look(ink);
      if (!readAll(finder, gray)) {
        return std::unexpected(CodeReadError::Cancelled);
      }
    }
    return finder.take();
  }

  std::optional<WebAddress> webAddress(std::string_view text) {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
    const auto startsWith = [&](std::string_view prefix) {
      return text.size() > prefix.size() && std::ranges::equal(text.substr(0, prefix.size()), prefix, {}, lower);
    };
    std::size_t hostStart = 0;
    if (startsWith("https://")) {
      hostStart = 8;
    } else if (startsWith("http://")) {
      hostStart = 7;
    } else {
      return std::nullopt;
    }
    if (!std::ranges::all_of(text, [](char c) { return c > ' ' && c <= '~' && c != '\\'; })) {
      return std::nullopt;
    }
    const std::string_view rest = text.substr(hostStart);
    std::string_view host = rest.substr(0, rest.find_first_of("/?#"));
    if (host.contains('@')) {
      return std::nullopt;
    }
    if (const std::size_t port = host.starts_with('[') ? host.find(':', host.find(']')) : host.find(':');
        port != std::string_view::npos) {
      host = host.substr(0, port);
    }
    if (host.empty()) {
      return std::nullopt;
    }
    WebAddress address{.full = std::string(text), .host = std::string(host)};
    std::ranges::transform(address.host, address.host.begin(), lower);
    return address;
  }

} // namespace capture
