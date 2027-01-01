#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
// Exercise the vendored bridge without a physical controller.
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <time.h>
#include "../runtime/third_party/renhdrum/renhdrum_recomp_bridge.c"

void hos_log(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    fputc('\n', stderr);
    va_end(args);
}
int64_t hos_now_ns(void) {
    struct timespec t;
    timespec_get(&t, TIME_UTC);
    return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
}
int hos_sdl_init(uint32_t subsystems) { (void)subsystems; return 0; }

int main(int argc, char **argv) {
    assert(RENHDRUM_VERSION == 0x000901);
    assert(RENHDRUM_DS5_BT_BUFFER_LENGTH_DEFAULT == 64);
    assert(!RENHDRUM_ABI_COMPATIBLE(0x000900));
    assert(!RENHDRUM_ABI_COMPATIBLE(0x010901));
    assert(RENHDRUM_ABI_COMPATIBLE(0x000901));
    assert(RENHDRUM_ABI_COMPATIBLE(0x000902));
    rh_set_speaker_volume(-1);
    assert(rh_ds_speaker_level() == 0);
    rh_set_speaker_volume(101);
    assert(rh_ds_speaker_level() == 100);
    if (argc > 1) {
        int loaded = rh_load();
        if (argv[1][0] == 'o') assert(!loaded);
        else {
            assert(loaded);
            int found_strength = 0, found_sensitivity = 0;
            for (int i = 0; i < rh_option_count(); i++) {
                const RenHdcOption *opt = rh_option_at(i);
                assert(opt && opt->key);
                found_strength |= strcmp(opt->key, "trigger_strength") == 0;
                found_sensitivity |= strcmp(opt->key, "trigger_sensitivity") == 0;
            }
            assert(found_strength && found_sensitivity);
            uint8_t raw[11] = {0x21, 0xff, 0x03, 0xff}, scaled[11];
            scale_trigger_effect(raw, 0, scaled);
            assert(scaled[0] == 0x05);
            assert(rh_option_set("trigger_strength", 0) == RENHDRUM_OK);
            assert(InterlockedCompareExchange(&rh_trig_strength_pct, 0, 0) == 0);
            assert(rh_option_set("trigger_strength", 125) == RENHDRUM_OK);
            assert(InterlockedCompareExchange(&rh_trig_strength_pct, 0, 0) == 125);
            assert(rh_option_set("trigger_sensitivity", 2) == RENHDRUM_OK);
            assert(InterlockedCompareExchange(&rh_trig_sens, 0, 0) == 2);
            rh_shutdown();
        }
    }
    puts("RenHDrum bridge checks passed");
    return 0;
}
