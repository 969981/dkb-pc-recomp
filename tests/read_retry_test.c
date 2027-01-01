// Standalone check of platform/win32.c plat_file_pread when Windows is out of memory (#851): ReadFile is replaced by one
// that fails a given number of times first. A short shortage must end in the file's bytes, a lasting one in -1 after the
// limit, and an error that has nothing to do with memory at once.
#include <windows.h>

static int fail_left;
static DWORD fail_with;
static BOOL test_read_file(HANDLE f, void *b, DWORD n, DWORD *got, OVERLAPPED *ov) {
    if (fail_left) {
        fail_left--;
        SetLastError(fail_with);
        return FALSE;
    }
    return ReadFile(f, b, n, got, ov);
}
#define ReadFile test_read_file
#define PREAD_RETRY_MS 400u
#include "../runtime/platform/win32.c"

void rt_log(const char *fmt, ...) { (void)fmt; }

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : "read_retry_test.bin";
    char b[4] = {0};
    CHECK(plat_file_write(path, "abcd", 4));
    PlatFile *f = plat_file_open(path);
    CHECK(f != NULL);
    if (!f) return 1;

    CHECK(plat_file_pread(f, b, 3, 1) == 3 && !memcmp(b, "bcd", 3));
    CHECK(!plat_read_err && !plat_read_wait_ms);

    static const DWORD mem[] = {ERROR_NO_SYSTEM_RESOURCES, ERROR_COMMITMENT_LIMIT, ERROR_NOT_ENOUGH_MEMORY};
    for (unsigned i = 0; i < sizeof mem / sizeof *mem; i++) {
        memset(b, 0, sizeof b);
        fail_left = 3, fail_with = mem[i];
        CHECK(plat_file_pread(f, b, 3, 0) == 3 && !memcmp(b, "abc", 3));
        CHECK(plat_read_err == mem[i] && plat_read_wait_ms >= 100);
    }
    fail_left = 1 << 30, fail_with = ERROR_NO_SYSTEM_RESOURCES;
    CHECK(plat_file_pread(f, b, 3, 0) == -1);
    CHECK(plat_read_err == ERROR_NO_SYSTEM_RESOURCES && plat_read_wait_ms >= 400 && plat_read_wait_ms < 5000);

    fail_with = ERROR_CRC;
    int before = fail_left;
    CHECK(plat_file_pread(f, b, 3, 0) == -1 && fail_left == before - 1);
    CHECK(plat_read_err == ERROR_CRC && !plat_read_wait_ms);
    fail_with = ERROR_NOACCESS;
    CHECK(plat_file_pread(f, b, 3, 0) == -2);
    fail_left = 0;
    CHECK(plat_file_pread(f, b, 3, 4) == 0);   // the end of the file
    plat_file_close(f);
    if (!failures) printf("OK reads are repeated while Windows is out of memory\n");
    return failures != 0;
}
