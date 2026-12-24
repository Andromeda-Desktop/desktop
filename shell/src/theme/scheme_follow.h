#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

// Light or dark is kept twice: the shell's theme mode owns it, and the compositor saves the scheme that follows from
// it. This decides which scheme to send there, and when a scheme found there is the choice of another program that the
// shell takes over.
class SchemeFollow {
public:
  // The shell's theme gives this scheme. While a choice of another program waits for decided(), the shell's settings
  // are older than that choice and do not count.
  void publish(std::string_view scheme);
  // The scheme in effect at the compositor. `settled`: no change the shell sent is still on its way. `masked`: a layer
  // of the shell hides the saved scheme. Returns the choice of another program; the caller answers with decided().
  [[nodiscard]] std::optional<std::string> seen(std::string_view scheme, bool settled, bool masked);
  void decided();
  // The scheme to save at the compositor now, once for each wanted one: a refused one is not sent again.
  // `unmasking`: `current` comes from a layer that goes in the same change.
  [[nodiscard]] std::optional<std::string> take(std::string_view current, bool settled, bool unmasking);

  [[nodiscard]] const std::string& scheme() const noexcept { return m_scheme; }

private:
  std::string m_scheme;
  std::string m_sent; // empty: nothing of ours on its way
  std::string m_seen; // the last scheme in effect with nothing on its way
  std::uint32_t m_undecided = 0;
};
