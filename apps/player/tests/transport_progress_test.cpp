#include "transport_progress.h"

constexpr TransportProgress playing{4.01, 4.52, false};
constexpr TransportProgress tick{4.04, 4.52, false};
constexpr TransportProgress ended{4.04, 4.52, true};
constexpr TransportProgress replay{0.0, 4.52, false};
constexpr TransportProgress unknown{1.0, 0.0, true};
constexpr TransportProgress truncated{192.0, 600.0, true};

static_assert(truncated.elapsed() == truncated.position && truncated.fraction() < 1.0);
static_assert(playing.fraction() < 1.0);
static_assert(playing.key() == tick.key());
static_assert(playing.key().second == ended.key().second);
static_assert(playing.key() != ended.key());
static_assert(ended.elapsed() == ended.duration && ended.fraction() == 1.0);
static_assert(ended.key() != tick.key() && tick.fraction() < 1.0);
static_assert(replay.fraction() == 0.0 && replay.key() != ended.key());
static_assert(unknown.fraction() == 0.0);

int main() {}
