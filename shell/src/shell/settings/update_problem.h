#pragma once

#include <cstdint>
#include <string_view>

// What a failed check or update means to the user (Settings, Software Update).
namespace settings {

  enum class UpdateProblem : std::uint8_t {
    ServiceUnavailable,
    NoInternet,
    ServerUnreachable,
    DiskFull,
    Busy,
    SignInCancelled,
    BadSignature,
    Other,
  };

  // `errorName` is the D-Bus error name or the store's reason (StoreJob::reason), empty for what a run or a source reports
  // as text.
  [[nodiscard]] UpdateProblem updateProblem(std::string_view errorName, std::string_view message);

  // Translation keys of the title and of the sentence that says what to do. Other has no title: the page names what
  // failed.
  struct UpdateProblemText {
    std::string_view title;
    std::string_view body;
  };
  [[nodiscard]] UpdateProblemText updateProblemText(UpdateProblem problem);

} // namespace settings
