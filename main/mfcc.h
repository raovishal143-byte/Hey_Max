#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Exact training-pipeline frontend: 44.1 kHz, 1 s, 49x10 MFCC, peak norm,
   global per-utterance CMVN, clip [-3,3], then INT8 quantization. */
bool heymax_mfcc_quantize(const int16_t *pcm, size_t sample_count,
                          float input_scale, int32_t input_zero_point,
                          int8_t *features, size_t feature_count);

#ifdef __cplusplus
}
#endif
