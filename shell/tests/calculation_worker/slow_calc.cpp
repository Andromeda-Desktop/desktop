// An engine that needs longer to load than a calculation may take, as on a busy or slow computer.
#include "calculator/calc_engine.h"

#include <thread>

namespace {
  class SlowEngine final : public desk_calc::Engine {
  public:
    SlowEngine() { std::this_thread::sleep_for(desk_calc::kDeadline + std::chrono::milliseconds(200)); }

    bool loadExchangeRates() override { return false; }
    desk_calc::RateSources exchangeRateSources() override { return {}; }
    desk_calc::Result evaluate(const desk_calc::Request& request, std::chrono::milliseconds) override {
      return {.status = desk_calc::Status::Success, .value = request.expression};
    }
  };
} // namespace

desk_calc::Engine* noctalia_calc_engine_create_v2() { return new SlowEngine; }
