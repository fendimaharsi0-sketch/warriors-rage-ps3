#pragma once
#include <stdint.h>

struct Ps3Rsx3dTri;

#ifdef __cplusplus
extern "C" {
#endif

// Cell SPU 2 (SPE 2): autonomous async HNG64 3D geometry pipeline.
bool ps3_spu_v3d_init(const uint16_t* vertsrom_aligned, uint32_t vertsrom_words);
bool ps3_spu_v3d_ready(void);
void ps3_spu_v3d_submit_dl(uint32_t dl_upload, const uint16_t* wrap_mask_32, const uint16_t* dl_256);
void ps3_spu_v3d_submit_clear(void);
const Ps3Rsx3dTri* ps3_spu_v3d_wait(uint32_t* out_count);
uint32_t ps3_spu_v3d_tri_count(void);
void ps3_spu_v3d_prof_take(double* wait_ms, double* spu_ms, uint32_t* jobs);
void ps3_spu_v3d_shutdown(void);

#ifdef __cplusplus
}
#endif
