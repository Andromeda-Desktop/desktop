#pragma once

#include "shell/auth/clock_depth.h"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

// What stands in front of the login screen's clock: the small picture with its mask that the session left beside the
// wallpaper (greeter_appearance_sync), kept in memory and cut on the spot. The login screen makes no mask, watches no
// file and reads nothing of the user's.
class StillFront final : public ClockFront {
public:
  // `wallpaper`: the login screen's picture. False when there is no small picture beside it.
  bool load(const std::filesystem::path& wallpaper);
  // Where the small picture of `wallpaper` lies.
  [[nodiscard]] static std::filesystem::path fileFor(const std::filesystem::path& wallpaper);
  // Null until loaded.
  [[nodiscard]] const DepthMask* mask() const noexcept { return m_mask ? &*m_mask : nullptr; }

  [[nodiscard]] std::optional<std::vector<std::uint8_t>>
  front(const ClockBackdrop& backdrop, const GlassCoverage& coverage, const ClockFaces& faces) override;

private:
  std::optional<DepthMask> m_mask;
  bool m_flat = true;
  std::optional<DepthBox> m_box;
  std::vector<std::uint8_t> m_cut;
  // The clock's place that was judged, and what came of it: one answer whatever the minute.
  std::optional<std::string> m_place;
  bool m_readable = false;
};
