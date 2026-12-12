#pragma once

#include "calculator/calculation.h"

#include <sdbus-c++/Types.h>

namespace desk_calc::wire {
  inline constexpr auto kClient = "dev.andromeda.Calculator";
  inline constexpr auto kService = "org.andromeda.Shell1";
  inline constexpr auto kPath = "/org/andromeda/Shell1";
  inline constexpr auto kEvaluate = "EvaluateCalculation";
  inline constexpr auto kCancel = "CancelCalculation";
  inline constexpr auto kRefresh = "RefreshCalculatorRates";

  using Input = sdbus::Struct<std::string, std::string, std::uint64_t, std::uint8_t, std::uint8_t, std::uint8_t,
      bool, bool, bool>;
  using Output = sdbus::Struct<std::uint8_t, std::string, std::string, std::string, std::string,
      std::vector<std::string>, std::int64_t, bool>;

  inline Input encode(const Request& request) {
    return {request.expression, request.locale, request.sequence, static_cast<std::uint8_t>(request.angle),
        request.radix, request.wordSize, request.signedWord, request.integerContext, request.commit};
  }

  inline Request decode(const Input& input) {
    const auto& [expression, locale, sequence, angle, radix, wordSize, isSigned, integer, commit] = input;
    return {expression, locale, sequence, static_cast<Angle>(angle), radix, wordSize, isSigned, integer, commit};
  }

  inline Output encode(const Result& result) {
    return {static_cast<std::uint8_t>(result.status), result.normalizedExpression, result.value, result.display,
        result.unit, result.bases, result.rateDate, result.overflow};
  }

  inline Result decode(const Output& output) {
    const auto& [status, expression, value, display, unit, bases, date, overflow] = output;
    return {static_cast<Status>(status), expression, value, display, unit, bases, date, overflow};
  }
} // namespace desk_calc::wire
