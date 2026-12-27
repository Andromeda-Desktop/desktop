#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace desk_calc {
  // How long one calculation may run, from the shell's receipt of the request. Loading the engine for the first request
  // doesn't use it up.
  inline constexpr auto kDeadline = std::chrono::seconds(2);
  // How long the app waits for a reply: the engine may load first, slowly on a busy computer.
  inline constexpr auto kReplyWait = kDeadline + std::chrono::seconds(8);

  enum class Angle : std::uint8_t { LibraryDefault, Degrees, Radians };
  // Incomplete: the expression ends where more input must follow (an operator, an open call, " to"); not an error.
  enum class Status : std::uint8_t { Success, Invalid, Timeout, Missing, Superseded, Busy, UnknownCurrency, NoRates, IncompatibleUnits, NeedsCommit, Incomplete };
  enum class RateStatus : std::uint8_t { Current, Updated, Offline, Failed };
  enum class Consumer : std::uint8_t { Launcher, App };

  struct Request {
    std::string expression;
    std::string locale;
    std::uint64_t sequence = 0;
    Angle angle = Angle::LibraryDefault;
    std::uint8_t radix = 10;
    std::uint8_t wordSize = 64;
    bool signedWord = false;
    bool integerContext = false;
    bool commit = false;
  };

  struct Result {
    Status status = Status::Invalid;
    std::string normalizedExpression;
    std::string value;
    std::string display;
    std::string unit;
    std::vector<std::string> bases;
    std::int64_t rateDate = 0;
    bool overflow = false;
  };

} // namespace desk_calc
