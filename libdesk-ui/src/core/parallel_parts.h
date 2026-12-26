#pragma once

#include <cstddef>
#include <thread>
#include <vector>

// Runs fn(begin, end) over threads contiguous parts of [0, n); the calling thread takes the last part. Every thread is
// joined before the call returns or throws.
template <typename F> void parallelParts(std::size_t threads, std::size_t n, const F& fn) {
  std::vector<std::jthread> helpers;
  for (std::size_t part = 0; part + 1 < threads; ++part) {
    helpers.emplace_back([&fn, part, threads, n] { fn(part * n / threads, (part + 1) * n / threads); });
  }
  fn((threads - 1) * n / threads, n);
}
