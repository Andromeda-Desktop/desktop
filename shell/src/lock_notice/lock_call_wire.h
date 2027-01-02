#pragma once

#include "lock_notice/lock_timers.h"

#include <cstdint>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <vector>

// org.andromeda.Shell1.LockCalls, D-Bus type a(ussb): the calls in apps of this computer that ring now, the newest
// first: id, the caller, the app, whether it can be declined.
namespace lock_call_wire {

  using Call = sdbus::Struct<std::uint32_t, std::string, std::string, bool>;
  inline constexpr auto kProperty = "LockCalls";
  inline constexpr auto kAnswer = "AnswerCall";
  inline constexpr auto kDecline = "DeclineCall";

  [[nodiscard]] inline std::vector<Call> encode(const std::vector<LockCall>& calls) {
    std::vector<Call> out;
    out.reserve(calls.size());
    for (const LockCall& call : calls) {
      out.emplace_back(call.id, call.caller, call.app, call.declines);
    }
    return out;
  }

  [[nodiscard]] inline std::vector<LockCall> decode(const std::vector<Call>& wire) {
    std::vector<LockCall> out;
    out.reserve(wire.size());
    for (const Call& call : wire) {
      out.push_back({.id = call.get<0>(), .caller = call.get<1>(), .app = call.get<2>(), .declines = call.get<3>()});
    }
    return out;
  }

} // namespace lock_call_wire
