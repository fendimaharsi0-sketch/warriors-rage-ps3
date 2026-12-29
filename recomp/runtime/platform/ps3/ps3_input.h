#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void ps3_input_init(void);
void ps3_input_read(bool p[2][10], bool* service, bool* test);
void ps3_input_shutdown(void);

#ifdef __cplusplus
}
#endif
