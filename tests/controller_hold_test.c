// Default menu chord and opt-in fullscreen hold: deterministic time, no SDL, game data or display changes.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#include "input.h"
#include "input_map.h"

// Other input_map.c entry points use these services; the pure hold gate must not.
const char *cfg_get(const char *key) { (void)key; abort(); }
void rt_log(const char *fmt, ...) { (void)fmt; abort(); }

static InputHoldGate gate;
static const uint64_t start = 1ull << B_PLUS, back = 1ull << B_MINUS;

static void sample(uint32_t device, uint64_t now, uint64_t buttons, int fires, uint64_t expected) {
    assert(input_hold_gate(&gate, device, now, &buttons) == fires);
    assert(buttons == expected);
}

int main(void) {
    // The keyboard prompts' bind hash, in any order, matches tools/dkb_ps_prompts.py bind_hash (tests/dkb_ps_prompts_test.py
    // test_bind_hash checks the same value there).
    const char *const binds[] = {"BIND_ZR=key:f", "BIND_A=pad:south, key:e"};
    assert(input_bind_hash(binds, 2) == 0x486833ddcc985ea9ull);
    assert(input_bind_hash(binds, 0) == 0xcbf29ce484222325ull);
    const uint64_t both = start | back, a = 1ull << B_A;
    // Default mode restores the original immediate menu chord, including its release latch.
    int held = 0;
    int32_t sticks[4] = {1, 2, 3, 4};
    uint64_t buttons = start | a;
    assert(!input_menu_gate(&held, 0, &buttons, sticks) && buttons == (start | a));
    buttons = both | a;
    assert(input_menu_gate(&held, 0, &buttons, sticks) && buttons == a);
    buttons = both | a;
    assert(!input_menu_gate(&held, 1, &buttons, sticks) && !buttons);
    for (int i = 0; i < 4; i++) assert(!sticks[i]);
    buttons = start;
    assert(!input_menu_gate(&held, 0, &buttons, sticks) && !buttons);
    buttons = both;
    assert(!input_menu_gate(&held, 0, &buttons, sticks) && !buttons);
    buttons = 0;
    assert(!input_menu_gate(&held, 0, &buttons, sticks));
    buttons = both;
    assert(input_menu_gate(&held, 1, &buttons, sticks) && !buttons);

    sample(1, 0, 0, 0, 0);
    sample(1, 1, start | a, 0, start | a);
    sample(1, 2, back, 0, back);
    sample(1, 10, both | a, 0, a);
    sample(1, 500000009, both, 0, 0);
    sample(1, 500000010, both | a, 1, a);
    sample(1, 9000000000ull, both, 0, 0);
    sample(1, 9100000000ull, start, 0, 0);
    sample(1, 9200000000ull, both, 0, 0);
    sample(1, 9300000000ull, back, 0, 0);
    sample(1, 9400000000ull, 0, 0, 0);
    sample(1, 9500000000ull, start, 0, start);

    // A partial release before activation restarts the continuous hold timer.
    sample(1, 10000000000ull, both, 0, 0);
    sample(1, 10200000000ull, back, 0, 0);
    sample(1, 10400000000ull, both, 0, 0);
    sample(1, 10899999999ull, both, 0, 0);
    sample(1, 10900000000ull, both, 1, 0);

    // Switching to a held controller cannot inherit or immediately start a hold.
    sample(2, 11000000000ull, both, 0, 0);
    sample(2, 12000000000ull, both, 0, 0);
    sample(2, 12100000000ull, back, 0, 0);
    sample(2, 12200000000ull, 0, 0, 0);
    sample(2, 12300000000ull, both, 0, 0);
    sample(2, 12800000000ull, both, 1, 0);

    // Disconnect and reconnect are a new SDL instance, requiring a fresh release.
    sample(0, 13000000000ull, 0, 0, 0);
    sample(3, 14000000000ull, both, 0, 0);
    sample(3, 15000000000ull, both, 0, 0);
    sample(3, 16000000000ull, 0, 0, 0);
    sample(3, 17000000000ull, both, 0, 0);
    sample(3, 17500000000ull, both, 1, 0);

    // pad_background = 0: nothing passes while the window is in the background, held or not; after it returns a held
    // input keeps being dropped until everything is released, then input passes again.
    int latch = 0;
    assert(!input_background_gate(&latch, 0, 0) && !latch);
    assert(!input_background_gate(&latch, 0, 1));   // in front, a held button passes
    assert(input_background_gate(&latch, 1, 0) && latch);
    assert(input_background_gate(&latch, 1, 1));
    assert(input_background_gate(&latch, 0, 1));    // back in front, still held: dropped
    assert(input_background_gate(&latch, 0, 1));
    assert(!input_background_gate(&latch, 0, 0) && !latch);   // released: passes from this poll on
    assert(!input_background_gate(&latch, 0, 1));   // a fresh press passes
    assert(input_background_gate(&latch, 1, 1));    // a press made in the background, released there
    assert(input_background_gate(&latch, 1, 0));
    assert(!input_background_gate(&latch, 0, 0));   // returns with nothing held: passes at once
    // pad_background = 1 never reports the background, so input always passes.
    latch = 0;
    for (int held_now = 0; held_now < 2; held_now++) assert(!input_background_gate(&latch, 0, held_now) && !latch);
    puts("controller shortcuts: original menu chord and opt-in fullscreen timing, release, isolation and reconnect passed");
    puts("controller background gate: drop in the background, hold-over latch until release passed");
    return 0;
}
