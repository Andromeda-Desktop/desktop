#ifndef ANDROMEDAFX_TESTS_SDR_PQ_PICTURE_H
#define ANDROMEDAFX_TESTS_SDR_PQ_PICTURE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// The shell's picture::composeCpu() over one PQ frame of XBGR2101010 words: sRGB RGBA bytes into `rgba`.
void compose_pq_picture(const uint32_t* words, int width, int height, float sdr_white, bool gamma22, uint8_t* rgba);

#ifdef __cplusplus
}
#endif

#endif
