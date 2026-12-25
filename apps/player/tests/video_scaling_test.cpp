#include "video_scaling.h"

constexpr VideoShape hd{.width = 1920, .height = 1080, .shownWidth = 1920, .shownHeight = 1080};
constexpr VideoShape uhd{.width = 3840, .height = 2160, .shownWidth = 3840, .shownHeight = 2160};
constexpr VideoShape phone{.width = 1920, .height = 1080, .shownWidth = 1920, .shownHeight = 1080, .rotation = 90};
constexpr VideoShape tilted{.width = 1920,
                            .height = 1080,
                            .shownWidth = 1920,
                            .shownHeight = 1080,
                            .rotation = 45};
constexpr VideoShape dvd{.width = 720, .height = 576, .shownWidth = 1024, .shownHeight = 576};
constexpr VideoShape hdr{.width = 1920, .height = 1080, .shownWidth = 1920, .shownHeight = 1080, .hdr = true};

static_assert(hd.scalingFor(1920, 1080) == VideoScaling::Direct);
static_assert(hd.scalingFor(1920, 1200) == VideoScaling::Direct, "bars above and below");
static_assert(hd.scalingFor(1280, 720) == VideoScaling::Direct);
static_assert(hd.scalingFor(960, 540) == VideoScaling::Direct, "exactly half");
static_assert(hd.scalingFor(961, 540) == VideoScaling::Direct, "half, with a bar of one pixel");
static_assert(hd.scalingFor(962, 541) == VideoScaling::Shrink, "almost half");
static_assert(hd.scalingFor(958, 539) == VideoScaling::Shrink, "almost half");
static_assert(uhd.scalingFor(1920, 1080) == VideoScaling::Direct);
static_assert(hd.scalingFor(1100, 619) == VideoScaling::Shrink);
static_assert(hd.scalingFor(640, 360) == VideoScaling::Shrink);
static_assert(hd.scalingFor(2880, 1800) == VideoScaling::Enlarge);
static_assert(hd.scalingFor(2880, 1080) == VideoScaling::Direct, "the height limits it");
static_assert(phone.scalingFor(1080, 1920) == VideoScaling::Direct);
static_assert(phone.scalingFor(1920, 1080) == VideoScaling::Shrink);
static_assert(tilted.scalingFor(1920, 1080) == VideoScaling::Standard);
static_assert(dvd.scalingFor(1024, 576) == VideoScaling::Enlarge, "wide pixels are enlarged along one axis");
static_assert(hdr.scalingFor(1920, 1080) == VideoScaling::Standard);
static_assert(VideoShape{}.scalingFor(1920, 1080) == VideoScaling::Standard);
static_assert(hd.scalingFor(0, 0) == VideoScaling::Standard);

int main() {}
