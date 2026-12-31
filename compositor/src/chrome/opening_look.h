#pragma once

#include <chrono>
#include <optional>

extern "C" {
#include <wlr/util/box.h>
}

struct fx_backdrop_probe;

namespace andromeda {

  class Output;

  // One look at what an output last showed where glass opens or comes back, for the ink that glass takes then
  // (glass::openInk). It never waits: with no frame to look at, or no answer within kLimit, it finds nothing.
  class OpeningLook {
  public:
    // An answer after this would turn glass the user already sees.
    static constexpr std::chrono::milliseconds kLimit{50};

    OpeningLook() = default;
    ~OpeningLook() { reset(); }
    OpeningLook(const OpeningLook&) = delete;
    OpeningLook& operator=(const OpeningLook&) = delete;

    // `behind`: the glass, in layout px. A look that runs goes on. `output` polls its backdrops until the answer is there.
    void start(Output* output, const wlr_box& behind);
    // Once per look: the brightness four fifths of the box exceed (glass::nextInk), or `nothing`. Glass that opens takes
    // darkness for nothing, and opens dark.
    std::optional<float> poll(Output* output, std::optional<float> nothing = 0.0F);
    [[nodiscard]] bool running() const { return m_since.has_value(); }
    void reset();

  private:
    // Empty while there is no answer yet; the answer is empty when there will be none.
    [[nodiscard]] std::optional<std::optional<float>> measure(Output* output);

    fx_backdrop_probe* m_probe = nullptr;
    wlr_box m_behind{};
    bool m_sampled = false;
    std::optional<std::chrono::steady_clock::time_point> m_since;
  };

} // namespace andromeda
