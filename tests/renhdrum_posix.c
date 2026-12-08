// Win32 behaviour checks for renhdrum_posix.h.
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "../runtime/third_party/renhdrum/renhdrum_posix.h"

enum { THREADS = 8, ROUNDS = 100000 };

static int failures;
#define CHECK(cond, what) do { if (!(cond)) { fprintf(stderr, "FAIL: %s\n", what); failures++; } } while (0)

static int64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static SRWLOCK lock = SRWLOCK_INIT;
static long counter;

static DWORD WINAPI add_under_lock(void *arg) {
    (void)arg;
    for (int i = 0; i < ROUNDS; i++) {
        AcquireSRWLockExclusive(&lock);
        counter++;
        ReleaseSRWLockExclusive(&lock);
    }
    return 0;
}

static DWORD WINAPI read_shared(void *arg) {
    AcquireSRWLockShared(&lock);
    InterlockedExchange((volatile LONG *)arg, 1);
    ReleaseSRWLockShared(&lock);
    return 0;
}

static volatile LONG slow_done;

static DWORD WINAPI slow(void *arg) {
    (void)arg;
    Sleep(300);
    InterlockedExchange(&slow_done, 1);
    return 0;
}

static void interlocked(void) {
    CHECK(sizeof(LONG) == 4, "LONG is 32-bit");
    CHECK(sizeof(LONG64) == 8, "LONG64 is 64-bit");
    volatile LONG v = 5;
    CHECK(InterlockedCompareExchange(&v, 7, 5) == 5 && v == 7, "CompareExchange swaps and returns the old value");
    CHECK(InterlockedCompareExchange(&v, 9, 5) == 7 && v == 7, "CompareExchange keeps a mismatch, returns current");
    CHECK(InterlockedExchange(&v, 11) == 7 && v == 11, "Exchange returns the old value");
    CHECK(InterlockedIncrement(&v) == 12 && v == 12, "Increment returns the new value");
    volatile LONG64 w = 1;
    CHECK(InterlockedExchange64(&w, 1LL << 40) == 1, "Exchange64 returns the old value");
    CHECK(InterlockedCompareExchange64(&w, 3, 1LL << 40) == 1LL << 40 && w == 3, "CompareExchange64 swaps");
}

static void threads_and_lock(void) {
    HANDLE t[THREADS];
    for (int i = 0; i < THREADS; i++) t[i] = CreateThread(NULL, 0, add_under_lock, NULL, 0, NULL);
    for (int i = 0; i < THREADS; i++) {
        CHECK(t[i] != NULL, "CreateThread gives a handle");
        CHECK(WaitForSingleObject(t[i], INFINITE) == WAIT_OBJECT_0, "a finished thread is joined");
        CloseHandle(t[i]);
    }
    CHECK(counter == (long)THREADS * ROUNDS, "no increment lost under the exclusive lock");

    HANDLE again = CreateThread(NULL, 0, slow, NULL, 0, NULL);
    CHECK(WaitForSingleObject(again, INFINITE) == WAIT_OBJECT_0, "a thread is joined");
    CHECK(WaitForSingleObject(again, 0) == WAIT_OBJECT_0, "a joined thread waits again at once");
    CloseHandle(again);
    InterlockedExchange(&slow_done, 0);

    volatile LONG seen = 0;
    AcquireSRWLockShared(&lock);
    HANDLE r = CreateThread(NULL, 0, read_shared, (void *)&seen, 0, NULL);
    CHECK(WaitForSingleObject(r, 2000) == WAIT_OBJECT_0 && seen == 1, "two shared holders at once");
    ReleaseSRWLockShared(&lock);
    CloseHandle(r);
}

static void timed_out_wait(void) {
    HANDLE t = CreateThread(NULL, 0, slow, NULL, 0, NULL);
    CHECK(WaitForSingleObject(t, 20) == WAIT_TIMEOUT, "a wait on a running thread times out");
    CloseHandle(t);
    Sleep(500);
    CHECK(slow_done == 1, "a thread closed while running still finishes");
}

static void zeroed_lock(void) {
    SRWLOCK z;
    memset(&z, 0, sizeof z);
    AcquireSRWLockExclusive(&z);
    ReleaseSRWLockExclusive(&z);
    AcquireSRWLockShared(&z);
    AcquireSRWLockShared(&z);
    ReleaseSRWLockShared(&z);
    ReleaseSRWLockShared(&z);
    AcquireSRWLockExclusive(&z);
    ReleaseSRWLockExclusive(&z);
}

static void library(void) {
    HMODULE m = dlopen("libc.so.6", RTLD_NOW);
    CHECK(m != NULL, "libc opens");
    size_t (*len)(const char *) = NULL;
    FARPROC p = GetProcAddress(m, "strlen");
    memcpy(&len, &p, sizeof p);
    CHECK(len && len("abc") == 3, "GetProcAddress finds a function");
    CHECK(FreeLibrary(m), "FreeLibrary succeeds");
}

static void sleep_ms(void) {
    int64_t t0 = now_ns();
    Sleep(20);
    CHECK((now_ns() - t0) / 1000000 >= 19, "Sleep waits at least its time");
}

static void timer(void) {
    HANDLE tm = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    CHECK(tm != NULL, "a high-resolution timer is created");
    for (int i = 0; i < 3; i++) {
        LARGE_INTEGER due;
        due.QuadPart = -100000;   // 10 ms, relative, in 100 ns units
        int64_t t0 = now_ns();
        CHECK(SetWaitableTimerEx(tm, &due, 0, NULL, NULL, NULL, 0), "the timer is set");
        CHECK(WaitForSingleObject(tm, INFINITE) == WAIT_OBJECT_0, "the timer wait ends");
        int64_t ms = (now_ns() - t0) / 1000000;
        CHECK(ms >= 9 && ms < 500, "the timer waits its due time");
    }
    CloseHandle(tm);
}

int main(void) {
    interlocked();
    threads_and_lock();
    timed_out_wait();
    timer();
    zeroed_lock();
    library();
    sleep_ms();
    if (failures) return 1;
    puts("renhdrum_posix: ok");
    return 0;
}
