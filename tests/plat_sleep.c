// Test of the macOS host sleep (runtime/platform/darwin.c, plat_sleep_ns) against a thread preempted inside its loop.
// The loop reads the clock to decide whether to sleep again and must compute the time left from that same reading: a
// second reading taken after a preemption can be past the deadline, and the unsigned difference then wraps to about
// 2^64 ns, a nanosleep of centuries that ends only when a signal interrupts it. This file includes darwin.c with
// clock_gettime replaced by a clock that jumps forward on one chosen call of the sleeping thread, which is what a
// preemption looks like from inside the loop, and checks that each sleep returns within 200 ms of real time. Without
// the fix a sleep does not return, and tests/plat_sleep_test.py, which builds and runs it, fails on its time limit.
#include <time.h>
#include <stdint.h>

static __thread int skew_at;      // the call of this thread's clock that jumps forward (0: none)
static __thread int skew_calls;   // calls of the clock made by this thread since the sleep began
static __thread uint64_t skew_ns; // how far that call jumps
static uint64_t skew_total;       // the sum of all jumps so far, added to every later reading on every thread

static int skewed_clock_gettime(clockid_t id, struct timespec *t) {
    int r = clock_gettime(id, t);
    if (skew_at && ++skew_calls == skew_at) __atomic_add_fetch(&skew_total, skew_ns, __ATOMIC_RELAXED);
    uint64_t ns = (uint64_t)t->tv_sec * 1000000000u + (uint64_t)t->tv_nsec + __atomic_load_n(&skew_total, __ATOMIC_RELAXED);
    t->tv_sec = (time_t)(ns / 1000000000u), t->tv_nsec = (long)(ns % 1000000000u);
    return r;
}

#define clock_gettime skewed_clock_gettime
#include "../runtime/platform/darwin.c"
#undef clock_gettime

#include <stdio.h>

static uint64_t real_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

int main(void) {
    int bad = 0;
    // A 2 ms sleep; a jump of 1.95 ms leaves less than PLAT_SPIN_NS (0.1 ms) to the deadline, so a reading taken after
    // the jump is past the point where the loop stops sleeping. The jump lands on each of the first eight readings of
    // the sleep in turn, so whichever reading follows the loop's test is hit, whatever the loop's shape.
    for (int at = 1; at <= 8; at++) {
        skew_at = at, skew_calls = 0, skew_ns = 1950000u;
        uint64_t t0 = real_ns();
        plat_sleep_ns(2000000u);
        uint64_t took = real_ns() - t0;
        skew_at = 0;
        int ok = took < 200000000u;
        printf("jump at reading %d: the 2 ms sleep took %.3f ms%s\n", at, took / 1e6, ok ? "" : "  FAIL");
        bad += !ok;
    }
    return bad != 0;
}
