#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Loads the trained INT8 model and allocates its TFLite Micro tensor arena. */
bool heymax_wakeword_init(void);

/* Runs one inference over exactly 49 x 10 quantized MFCC features. */
bool heymax_wakeword_score(const int8_t *features, size_t feature_count,
                           float *positive_score);

#ifdef __cplusplus
}
#endif
