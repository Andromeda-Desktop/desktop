#include "shell/auth/still_front.h"

#include "render/core/image_file_loader.h"

#include <system_error>
#include <utility>

std::filesystem::path StillFront::fileFor(const std::filesystem::path& wallpaper) {
  std::filesystem::path file = wallpaper;
  file.replace_extension(".front.png");
  return file;
}

bool StillFront::load(const std::filesystem::path& wallpaper) {
  *this = {};
  const std::filesystem::path file = fileFor(wallpaper);
  std::error_code ec;
  if (!std::filesystem::is_regular_file(file, ec)) {
    return false;
  }
  auto picture = loadImageFile(file.string());
  if (!picture || picture->width <= 0 || picture->height <= 0) {
    return false;
  }
  // The login screen covers its output with the picture, which goes by the sides' ratio alone.
  m_mask = DepthMask{
      .pixels = std::move(picture->rgba),
      .width = picture->width,
      .height = picture->height,
      .sourceWidth = picture->width,
      .sourceHeight = picture->height,
  };
  for (std::size_t alpha = 3; alpha < m_mask->pixels.size() && m_flat; alpha += 4) {
    m_flat = m_mask->pixels[alpha] < 128;
  }
  return true;
}

std::optional<std::vector<std::uint8_t>>
StillFront::front(const ClockBackdrop& backdrop, const GlassCoverage& coverage, const ClockFaces& faces) {
  if (!m_mask || m_flat || backdrop.wallpaper.empty() || coverage.alpha.empty()) {
    return std::vector<std::uint8_t>{};
  }
  if (const DepthBox box = depthBox(coverage); m_box != box || m_place != faces.place) {
    m_box = box;
    m_cut = cropDepthFront(*m_mask, backdrop.view, box);
    if (m_place != faces.place && !m_cut.empty()) {
      m_place = faces.place;
      m_readable = depthFrontReadable(faces.draw()(), m_cut);
    }
  }
  return m_readable ? m_cut : std::vector<std::uint8_t>{};
}
