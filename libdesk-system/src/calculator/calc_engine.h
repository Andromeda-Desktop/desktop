#pragma once

#include "calculator/calculation.h"

#include <chrono>
#include <utility>
#include <vector>

namespace desk_calc {
  using RateSources = std::vector<std::pair<std::string, std::string>>;

  // libqalculate keeps a global Calculator pointer; all methods and teardown run on its one owner thread.
  class Engine {
  public:
    virtual ~Engine() = default;

    virtual bool loadExchangeRates() = 0;
    [[nodiscard]] virtual RateSources exchangeRateSources() = 0;
    [[nodiscard]] virtual Result evaluate(const Request& request, std::chrono::milliseconds budget) = 0;
  };

  using CreateEngine = Engine* (*)();
  inline constexpr const char* kEngineCreateSymbol = "noctalia_calc_engine_create_v2";
} // namespace desk_calc

extern "C" desk_calc::Engine* noctalia_calc_engine_create_v2();
