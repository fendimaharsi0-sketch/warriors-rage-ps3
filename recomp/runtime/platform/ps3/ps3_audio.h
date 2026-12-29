#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void ps3_audio_init(int sample_rate, bool play);
void ps3_audio_push(const int16_t* stereo, int frames);
void ps3_audio_pause(bool on);
void ps3_audio_close(void);

#ifdef __cplusplus
}
#endif
