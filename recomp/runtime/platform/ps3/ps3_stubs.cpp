// PS3 stubs for optional PC-only features (HD3D D3D11, UDP netplay, savestate test, menu art).
#include "../../hd3d.h"
#include "../../netplay.h"
#include "../../savestate.h"
#include "../../video_layers.h"
#include "../../menu_art.h"

#include <cstring>

// ---- hd3d ----
void hd3d_install(void) {}

// ---- menu_art ----
static const std::vector<MenuArt> g_empty_art;
void menu_art_build(void) {}
const std::vector<MenuArt>& menu_art_all(void) { return g_empty_art; }

// ---- netplay ----
bool netplay_start(const NetplayOptions&, const char** error) {
    if (error) *error = "netplay disabled on PS3";
    return false;
}
bool netplay_active(void) { return false; }
bool netplay_replaying(void) { return false; }
bool netplay_is_host(void) { return false; }
void netplay_frame(void*, const void*, bool) {}
void netplay_frame_inputs(uint16_t bits[2]) { bits[0] = bits[1] = 0; }
int64_t netplay_clock(uint32_t) { return 0; }
void netplay_idle(void) {}
const char* netplay_status(void) { return ""; }
int netplay_ping(void) { return -1; }
const char* netplay_local_address(void) { return ""; }
void netplay_sound_command(uint32_t) {}

// ---- savestate ----
void savestate_frame(void*, const void*, bool) {}
bool savestate_skip_video(void) { return false; }
bool savestate_skip_sound(void) { return false; }
bool savestate_without_sound(void) { return false; }
void savestate_machine(StateIO&, void*) {}
void savestate_set_without_sound(bool) {}
void savestate_set_pages_separate(bool) {}
bool savestate_pages_separate(void) { return false; }
