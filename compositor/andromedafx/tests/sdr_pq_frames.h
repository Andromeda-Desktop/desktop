#ifndef ANDROMEDAFX_TESTS_SDR_PQ_FRAMES_H
#define ANDROMEDAFX_TESTS_SDR_PQ_FRAMES_H

#include <stdint.h>

#define SDR_PQ_WIDTH 16
#define SDR_PQ_HEIGHT 16
#define SDR_PQ_PIXELS (SDR_PQ_WIDTH * SDR_PQ_HEIGHT)
// Gray and bright codes, each at two SDR whites and with both SDR curves.
#define SDR_PQ_FRAMES 8

// One frame of sdr_pq_frames.c on its standard output, read by tests/sdr_pq_picture.cpp.
struct sdr_pq_frame {
  char set[16];
  float sdr_white;
  // 1: gamma 2.2, 0: sRGB.
  uint32_t gamma22;
  // XRGB8888 as composited.
  uint32_t codes[SDR_PQ_PIXELS];
  // The PQ frame, XBGR2101010.
  uint32_t words[SDR_PQ_PIXELS];
};

#endif
