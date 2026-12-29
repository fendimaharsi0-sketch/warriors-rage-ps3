#include "ps3_input.h"
#include "ps3_log.h"
#include "ps3_rsx.h"

#ifdef __lv2ppu__
#include <io/pad.h>
#endif

extern volatile bool g_ps3_quit_requested;
extern "C" {
void ps3_menu_toggle(void);
bool ps3_menu_is_open(void);
void ps3_menu_nav(int action);
}

namespace {

bool g_init = false;
bool g_overlay_combo_prev = false;
bool g_menu_combo_prev = false;
bool g_menu_prev_up = false, g_menu_prev_dn = false, g_menu_prev_lf = false, g_menu_prev_rt = false;
bool g_menu_prev_ok = false, g_menu_prev_back = false;
// PSL1GHT ioPadGetData() returns d.len == 0 when controller state hasn't changed since the
// previous poll! Cache last valid state per player so holding directions/buttons never drops.
bool g_last_p[2][10] = {};
bool g_last_svc = false;
bool g_last_tst = false;
bool g_last_ovl = false;
bool g_last_menu_combo = false;
int g_test_pulse_frames = 0;

} // namespace

extern "C" {

void ps3_input_pulse_test(int frames) {
    if (frames > g_test_pulse_frames) g_test_pulse_frames = frames;
    PS3_LOGI("input", "arcade TEST/SERVICE button pulse queued (%d frames)", g_test_pulse_frames);
}

void ps3_input_init(void) {
#ifdef __lv2ppu__
    if (g_init) return;
    ps3_subsys_set(PS3_SYS_INPUT, PS3_STATE_INITING, "initializing ioPad");
    if (ioPadInit(2) == 0) {
        g_init = true;
        ps3_subsys_set(PS3_SYS_INPUT, PS3_STATE_RUNNING, "DualShock 3 (2 ports)");
    } else {
        ps3_subsys_set(PS3_SYS_INPUT, PS3_STATE_FAILED, "ioPadInit failed");
    }
#else
    ps3_subsys_set(PS3_SYS_INPUT, PS3_STATE_DEGRADED, "non-PS3 host stub");
#endif
}

void ps3_input_read(bool p[2][10], bool* service, bool* test) {
    // Button indices match input.cpp: UP=0, DOWN=1, LEFT=2, RIGHT=3, B1=4, B2=5, B3=6, B4=7, START=8, COIN=9
#ifdef __lv2ppu__
    if (!g_init) return;
    padInfo info;
    if (ioPadGetInfo(&info) != 0) return;

    for (int pl = 0; pl < 2; pl++) {
        if (!info.status[pl]) {
            for (int i = 0; i < 10; i++) g_last_p[pl][i] = false;
            if (pl == 0) { g_last_svc = false; g_last_tst = false; g_last_ovl = false; g_last_menu_combo = false; }
            continue;
        }
        padData d;
        if (ioPadGetData((u32)pl, &d) == 0 && d.len > 0) {
            bool up    = d.BTN_UP    || (d.ANA_L_V < 64);
            bool down  = d.BTN_DOWN  || (d.ANA_L_V > 192);
            bool left  = d.BTN_LEFT  || (d.ANA_L_H < 64);
            bool right = d.BTN_RIGHT || (d.ANA_L_H > 192);

            g_last_p[pl][0] = up;
            g_last_p[pl][1] = down;
            g_last_p[pl][2] = left;
            g_last_p[pl][3] = right;
            // Arcade A/B/C/D mapped to Square/Triangle/Cross/Circle (L1/R1 convenient duplicates for C/D,
            // suppressed when held with SELECT so SERVICE/TEST combos never leak C/D!).
            const bool sel_mod = (pl == 0) && (d.BTN_SELECT != 0);
            g_last_p[pl][4] = (d.BTN_SQUARE != 0);
            g_last_p[pl][5] = (d.BTN_TRIANGLE != 0);
            g_last_p[pl][6] = (d.BTN_CROSS != 0) || (d.BTN_L1 != 0 && !sel_mod);
            g_last_p[pl][7] = (d.BTN_CIRCLE != 0) || (d.BTN_R1 != 0 && !sel_mod);
            g_last_p[pl][8] = (d.BTN_START != 0);
            g_last_p[pl][9] = (d.BTN_SELECT != 0) && !d.BTN_L1 && !d.BTN_R1;

            if (pl == 0) {
                g_last_menu_combo = (d.BTN_SELECT != 0 && d.BTN_START != 0);
                if (g_last_menu_combo) {
                    g_last_p[pl][8] = false;
                    g_last_p[pl][9] = false;
                }
                g_last_svc = (d.BTN_SELECT && d.BTN_L1);
                g_last_tst = (d.BTN_SELECT && d.BTN_R1);
                g_last_ovl = (d.BTN_L3 && d.BTN_R3);
            }
        }
        // Suppress game inputs while Quick Menu is open so nothing leaks into the fight!
        if (!ps3_menu_is_open()) {
            for (int i = 0; i < 10; i++) p[pl][i] |= g_last_p[pl][i];
        }
    }

    if (g_last_menu_combo && !g_menu_combo_prev) {
        ps3_menu_toggle();
        // Sync previous button edges on open so held START/SELECT/CROSS don't auto-fire
        g_menu_prev_up = g_last_p[0][0];
        g_menu_prev_dn = g_last_p[0][1];
        g_menu_prev_lf = g_last_p[0][2];
        g_menu_prev_rt = g_last_p[0][3];
        g_menu_prev_ok = g_last_p[0][6] || g_last_p[0][8];
        g_menu_prev_back = g_last_p[0][7] || g_last_p[0][5];
    }
    g_menu_combo_prev = g_last_menu_combo;

    if (!ps3_menu_is_open()) {
        if (g_test_pulse_frames > 0) {
            g_test_pulse_frames--;
            if (test) *test = true;
        }
        if (g_last_svc && service) *service = true;
        if (g_last_tst && test) *test = true;
    }
    if (g_last_ovl && !g_overlay_combo_prev) {
        ps3_rsx_toggle_overlay();
    }
    g_overlay_combo_prev = g_last_ovl;
#else
    (void)p; (void)service; (void)test;
#endif
}

void ps3_input_poll_menu(void) {
#ifdef __lv2ppu__
    if (!g_init) return;
    padInfo info;
    if (ioPadGetInfo(&info) != 0 || !info.status[0]) return;
    padData d;
    if (ioPadGetData(0, &d) == 0 && d.len > 0) {
        g_last_p[0][0] = d.BTN_UP    || (d.ANA_L_V < 64);
        g_last_p[0][1] = d.BTN_DOWN  || (d.ANA_L_V > 192);
        g_last_p[0][2] = d.BTN_LEFT  || (d.ANA_L_H < 64);
        g_last_p[0][3] = d.BTN_RIGHT || (d.ANA_L_H > 192);
        g_last_p[0][5] = (d.BTN_TRIANGLE != 0);
        g_last_p[0][6] = (d.BTN_CROSS != 0);
        g_last_p[0][7] = (d.BTN_CIRCLE != 0);
        g_last_p[0][8] = (d.BTN_START != 0);
        g_last_menu_combo = (d.BTN_SELECT != 0 && d.BTN_START != 0);
    }
    const bool up   = g_last_p[0][0];
    const bool dn   = g_last_p[0][1];
    const bool lf   = g_last_p[0][2];
    const bool rt   = g_last_p[0][3];
    const bool ok   = !g_last_menu_combo && (g_last_p[0][6] || g_last_p[0][8]);
    const bool back = g_last_p[0][7] || g_last_p[0][5];

    if (g_last_menu_combo && !g_menu_combo_prev) ps3_menu_toggle();
    else if (up && !g_menu_prev_up) ps3_menu_nav(1);
    else if (dn && !g_menu_prev_dn) ps3_menu_nav(2);
    else if (lf && !g_menu_prev_lf) ps3_menu_nav(3);
    else if (rt && !g_menu_prev_rt) ps3_menu_nav(4);
    else if (ok && !g_menu_prev_ok) ps3_menu_nav(5);
    else if (back && !g_menu_prev_back) ps3_menu_nav(6);

    g_menu_combo_prev = g_last_menu_combo;
    g_menu_prev_up = up;
    g_menu_prev_dn = dn;
    g_menu_prev_lf = lf;
    g_menu_prev_rt = rt;
    g_menu_prev_ok = ok;
    g_menu_prev_back = back;
    if (!ps3_menu_is_open()) {
        // Clear menu-action buttons on close so closing never leaks a stray attack/start.
        g_last_p[0][5] = g_last_p[0][6] = g_last_p[0][7] = g_last_p[0][8] = g_last_p[0][9] = false;
    }
#endif
}

void ps3_input_shutdown(void) {
#ifdef __lv2ppu__
    if (g_init) {
        ioPadEnd();
        g_init = false;
    }
#endif
}

} // extern "C"
