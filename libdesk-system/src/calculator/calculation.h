#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace desk_calc {
  enum class Angle : std::uint8_t { LibraryDefault, Degrees, Radians };
  enum class Status : std::uint8_t { Success, Invalid, Timeout, Missing, Superseded, Busy, UnknownCurrency, NoRates, IncompatibleUnits, NeedsCommit };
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
