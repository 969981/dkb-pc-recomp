// The game's zstd decoder on the host's libzstd. Most RomFS files of TotK 1.4.3 are zstd frames, many with a
// dictionary from Pack/ZsDic.pack.zs; the decoder is BSD zstd linked into main. The patch set "zstd"
// (recomp/patches-v143.txt) sends every call of ZSTD_decompressMultiFrame (main+0x3a1f0) and of ZSTD_decompress_usingDDict
// (main+0x3a1e0) to the two host functions below, on the patch page. Lifted, the decoder ran its literal and match
// copies as chains of small functions with the registers in Cpu; here the same frames decode in native code.
//
// - Results match the guest's: libzstd decodes the same format, and every result that is an error goes to the guest
//   decoder again (it writes its own error code; a frame libzstd rejects may still be one the game's version accepts).
// - A guest ZSTD_DDict (zstd's struct: dictBuffer, dictContent, dictSize first) becomes a host ZSTD_DDict made from a
//   copy of its content, cached by guest address, content address, size and a fingerprint of the content.
// - Inputs of at least AWAY_BYTES give the virtual core up while they decode (other guest threads run on it).
// DKB_ZSTD_NATIVE=0 keeps the guest decoder (the patch set switch); DKB_ZSTD_CHECK=1 decodes each call both ways,
// keeps the guest's result and logs every call where the two differ.
//
// Bananza (1.0.0 and 3.2.0) decodes its RomFS .zs files through a stream of its own (dkb_continue below), with the
// same host dictionaries, statistics and switches.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ZSTD_STATIC_LINKING_ONLY
#include <zstd.h>

#include "cfg.h"
#include "host.h"

#if __has_include("patches.h")
#include "patches.h"
#include "platform/platform.h"
#endif

#ifdef RT_PATCH_PAGE

#define GUEST_MULTIFRAME 0x700003a1f0ull   // 1.4.3 main: ZSTD_decompressMultiFrame (only 1.4.3 has the patch sites)
#define GUEST_USING_DDICT 0x700003a1e0ull  // ZSTD_decompress_usingDDict
#define HOST_MULTIFRAME (RT_PATCH_PAGE + 0xff0)
#define HOST_USING_DDICT (RT_PATCH_PAGE + 0xfe0)
#define AWAY_BYTES (64u << 10)
#define MAX_DICT (64u << 20)
#define NDICT 32

static void *gp(uint64_t a) { return (void *)(uintptr_t)a; }

typedef struct {
    uint64_t guest, content, size, print;
    ZSTD_DDict *dd;
} Dict;
static Dict dicts[NDICT];
static int ndicts;
static PlatMutex dict_lock = PLAT_MUTEX_INIT;

static struct {
    uint64_t calls, in, out, ns, guest_ns, fallbacks, away, inplace;
} S;

static int check_mode(void) {
    static int v = -1;
    if (v < 0) v = cfg_bool("DKB_ZSTD_CHECK");
    return v;
}

// Size, both ends and a sample of the middle: what tells a new dictionary at a reused address from the old one.
static uint64_t fingerprint(const uint8_t *p, uint64_t n) {
    uint64_t h = n * 0x9E3779B97F4A7C15ull;
    uint64_t at[3] = {0, n / 2, n > 64 ? n - 64 : 0};
    for (int k = 0; k < 3; k++)
        for (uint64_t i = at[k]; i < at[k] + 64 && i < n; i += 8) {
            uint64_t v = 0;
            memcpy(&v, p + i, n - i < 8 ? n - i : 8);
            h = (h ^ v) * 0xC2B2AE3D27D4EB4Full;
            h ^= h >> 29;
        }
    return h;
}

// The host dictionary for a guest ZSTD_DDict or raw dictionary bytes (guest == 0); NULL when its fields look wrong.
static ZSTD_DDict *dict_for(uint64_t guest, uint64_t content, uint64_t size) {
    if (!content || !size || size > MAX_DICT || content >= RT_ADDRESS_LIMIT || content + size > RT_ADDRESS_LIMIT)
        return NULL;
    uint64_t print = fingerprint(gp(content), size);
    ZSTD_DDict *dd = NULL;
    plat_mutex_lock_shared(&dict_lock);
    for (int i = 0; i < ndicts && !dd; i++)
        if (dicts[i].guest == guest && dicts[i].content == content && dicts[i].size == size && dicts[i].print == print)
            dd = dicts[i].dd;
    plat_mutex_unlock_shared(&dict_lock);
    if (dd) return dd;
    // A copy: the guest may free or reuse its buffer. Entries are never freed (another thread may be decoding with
    // one); a full table sends further dictionaries to the guest decoder.
    ZSTD_DDict *made = ZSTD_createDDict(gp(content), (size_t)size);
    if (!made) return NULL;
    int slot = -1;
    plat_mutex_lock(&dict_lock);
    for (int i = 0; i < ndicts && !dd; i++)   // another thread may have made it meanwhile
        if (dicts[i].guest == guest && dicts[i].content == content && dicts[i].size == size && dicts[i].print == print)
            dd = dicts[i].dd;
    if (!dd && ndicts < NDICT) slot = ndicts, dicts[ndicts++] = (Dict){guest, content, size, print, made}, dd = made;
    plat_mutex_unlock(&dict_lock);
    if (dd != made) {
        ZSTD_freeDDict(made);
        if (!dd) rt_log("zstd: more than %d dictionaries: further ones decode in the guest", NDICT);
        return dd;
    }
    rt_log("zstd: host dictionary %d for %s %#llx: %llu bytes at %#llx, id %u", slot, guest ? "DDict" : "raw dict",
           (unsigned long long)(guest ? guest : content), (unsigned long long)size, (unsigned long long)content,
           ZSTD_getDictID_fromDDict(dd));
    return dd;
}

// Decodes on this thread's host context. Returns libzstd's result; *ok 0 when the inputs cannot be taken.
static size_t host_decode(uint64_t dst, uint64_t cap, uint64_t src, uint64_t size, uint64_t dict, uint64_t dict_size,
                          uint64_t ddict, int *ok) {
    static __thread ZSTD_DCtx *dctx;
    *ok = 0;
    if ((cap && !dst) || !src || src + size > RT_ADDRESS_LIMIT) return 0;   // dst: decode() checks a guest one
    ZSTD_DDict *dd = NULL;
    if (ddict) {
        if (ddict >= RT_ADDRESS_LIMIT - 24) return 0;
        uint64_t f[3];   // ZSTD_DDict: dictBuffer, dictContent, dictSize
        memcpy(f, gp(ddict), sizeof f);
        if (!(dd = dict_for(ddict, f[1], f[2]))) {
            static int logged;
            if (logged < 4) {
                uint64_t w[8];
                memcpy(w, gp(ddict), sizeof w);
                logged++;
                rt_log("zstd: DDict %#llx not taken: %llx %llx %llx %llx %llx %llx %llx %llx", (unsigned long long)ddict,
                       (unsigned long long)w[0], (unsigned long long)w[1], (unsigned long long)w[2], (unsigned long long)w[3],
                       (unsigned long long)w[4], (unsigned long long)w[5], (unsigned long long)w[6], (unsigned long long)w[7]);
            }
            return 0;
        }
    } else if (dict && dict_size) {
        if (!(dd = dict_for(0, dict, dict_size))) return 0;
    }
    if (!dctx && !(dctx = ZSTD_createDCtx())) return 0;
    *ok = 1;
    return dd ? ZSTD_decompress_usingDDict(dctx, gp(dst), (size_t)cap, gp(src), (size_t)size, dd)
              : ZSTD_decompressDCtx(dctx, gp(dst), (size_t)cap, gp(src), (size_t)size);
}

// The host call inside the thread's host depth, as hostfn.c counts it for asynchronous preemption.
static size_t tracked_decode(Cpu *c, uint64_t dst, uint64_t cap, uint64_t src, uint64_t size, uint64_t dict,
                             uint64_t dict_size, uint64_t ddict, int *ok) {
    int *d = kern_host_track && c->thread ? kern_host_depth(c->thread) : NULL;
    if (d) __atomic_store_n(d, *d + 1, __ATOMIC_RELAXED);
    int away = size >= AWAY_BYTES ? kern_core_away() : 0;
    if (away) __atomic_add_fetch(&S.away, 1, __ATOMIC_RELAXED);
    size_t r = host_decode(dst, cap, src, size, dict, dict_size, ddict, ok);
    kern_core_back(&away);
    if (d) {
        int n = *d - 1;
        __atomic_store_n(d, n, __ATOMIC_RELAXED);
        if (!n && kern_preempt_pending(c->thread)) kern_host_left(c->thread);
    }
    return r;
}

static const char *stream_note(void);

static void count(uint64_t in, uint64_t out, uint64_t ns) {
    uint64_t n = __atomic_add_fetch(&S.calls, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&S.in, in, __ATOMIC_RELAXED);
    __atomic_add_fetch(&S.out, out, __ATOMIC_RELAXED);
    __atomic_add_fetch(&S.ns, ns, __ATOMIC_RELAXED);
    if (n == 1 || !(n & 0xfff))
        rt_log("zstd: %llu calls on the host, %.1f MiB in, %.1f MiB out, %.0f ms (check mode: the guest decoder %.0f ms); "
               "%llu to the guest decoder, %llu in place in the guest, %llu with the core given up%s", (unsigned long long)n,
               S.in / 1048576.0, S.out / 1048576.0, S.ns / 1e6, S.guest_ns / 1e6, (unsigned long long)S.fallbacks,
               (unsigned long long)S.inplace, (unsigned long long)S.away, stream_note());
}

// x0 dctx, x1 dst, x2 capacity, x3 src, x4 size, then (dict, dict size, ddict) as the entry has them. guest: the
// guest function with the same arguments, n of them.
static void decode(Cpu *c, uint64_t dict, uint64_t dict_size, uint64_t ddict, uint64_t guest, int n) {
    uint64_t a[8];
    memcpy(a, c->x, sizeof a);
    uint64_t dst = a[1], cap = a[2], src = a[3], size = a[4];
    // In place (the input inside the output buffer): the result depends on how the decoder's writes overtake its
    // reads, which libzstd does not promise to do as the game's version does, and a host decode that failed half way
    // would leave the guest decoder a damaged input. Such calls stay in the guest.
    if (cap && src < dst + cap && dst < src + size) {
        __atomic_add_fetch(&S.inplace, 1, __ATOMIC_RELAXED);
        rt_call(c, guest, n, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
        return;
    }
    if (check_mode()) {
        uint8_t *mine = cap ? malloc((size_t)cap) : NULL;
        int ok = 0;
        uint64_t t0 = kern_now_ns();
        size_t r = cap && !mine ? 0 : tracked_decode(c, (uint64_t)(uintptr_t)mine, cap, src, size, dict, dict_size, ddict, &ok);
        uint64_t t1 = kern_now_ns();
        uint64_t g = rt_call(c, guest, n, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
        __atomic_add_fetch(&S.guest_ns, kern_now_ns() - t1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&S.ns, t1 - t0, __ATOMIC_RELAXED);
        static int logged;
        if (logged < 6 && (!ok || ZSTD_isError(r))) {
            logged++;
            rt_log("zstd check: host %s, guest %llu; dctx %#llx dst %#llx cap %llu src %#llx size %llu dict %#llx/%llu "
                   "ddict %#llx", !ok ? "inputs not taken" : ZSTD_getErrorName(r), (unsigned long long)g,
                   (unsigned long long)a[0], (unsigned long long)dst, (unsigned long long)cap, (unsigned long long)src,
                   (unsigned long long)size, (unsigned long long)dict, (unsigned long long)dict_size,
                   (unsigned long long)ddict);
        }
        if (ok && !ZSTD_isError(r) && (g != r || (r && memcmp(mine, gp(dst), r)))) {
            const uint8_t *p = gp(src);
            size_t fs = ZSTD_findFrameCompressedSize(p, (size_t)size);
            unsigned long long cs = ZSTD_getFrameContentSize(p, (size_t)size);
            ZSTD_DCtx *fresh = ZSTD_createDCtx();
            size_t r2 = ZSTD_decompressDCtx(fresh, mine, (size_t)cap, p, (size_t)size);
            ZSTD_freeDCtx(fresh);
            static int nlog;
            if (nlog++ < 8)
                rt_log("zstd check: MISMATCH %llu bytes from %#llx (cap %llu, first frame %lld bytes, content %lld, magic "
                       "%02x%02x%02x%02x, header %02x, dict %#llx/%llu, ddict %#llx, entry %s, lr %#llx): the host decoded "
                       "%llu bytes, the guest %lld%s; a fresh context without a dictionary: %s", (unsigned long long)size,
                       (unsigned long long)src, (unsigned long long)cap, ZSTD_isError(fs) ? -1ll : (long long)fs,
                       (long long)cs, p[3], p[2], p[1], p[0], p[4], (unsigned long long)dict,
                       (unsigned long long)dict_size, (unsigned long long)ddict, n == 8 ? "MultiFrame" : "usingDDict",
                       (unsigned long long)c->x[30], (unsigned long long)r, (long long)g, g == r ? " (other contents)" : "",
                       ZSTD_isError(r2) ? ZSTD_getErrorName(r2) : "decodes");
        }
        free(mine);
        count(size, ok && !ZSTD_isError(r) ? r : 0, 0);
        return;
    }
    uint64_t t0 = kern_now_ns();
    int ok = 0;
    size_t r = dst + cap > RT_ADDRESS_LIMIT ? 0 : tracked_decode(c, dst, cap, src, size, dict, dict_size, ddict, &ok);
    if (!ok || ZSTD_isError(r)) {   // the guest decoder decides (and writes its own error code)
        __atomic_add_fetch(&S.fallbacks, 1, __ATOMIC_RELAXED);
        static int logged;
        if (logged < 8) {
            logged++;
            rt_log("zstd: %llu bytes at %#llx go to the guest decoder: %s", (unsigned long long)size,
                   (unsigned long long)src, !ok ? "inputs not taken" : ZSTD_getErrorName(r));
        }
        rt_call(c, guest, n, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
        return;
    }
    c->x[0] = r;
    count(size, r, kern_now_ns() - t0);
}

// ---- Bananza
// Bananza reads a .zs file in pieces through a stream object of its own (the function at 1.0.0 main+3ce3c4, 3.2.0
// main+38c734; state byte 1 header, 2 streaming, 3 error, 4 done). At the frame header it begins the DCtx with
// ZSTD_decompressBegin_usingDDict (1.0.0 main+1489ed0, 3.2.0 main+1677430) or that function's body inlined when there
// is no dictionary, then hands zstd's buffer-less API one frame part at a time: ZSTD_decompressContinue (a copy at
// 1.0.0 main+3ce730, 3.2.0 main+38caa0) with exactly the bytes the DCtx expects, which the stream reads itself from the
// DCtx (`expected`, +0x7068) to buffer partial input. The patch set zstd (recomp/patches-dkb100.txt,
// patches-dkb458752.txt) sends the two continue calls of the stream to dkb_continue and its begin call to dkb_begin.
//
// Each guest DCtx gets a host ZSTD_DCtx that takes the same buffer-less steps. The guest DCtx keeps only what the
// stream reads: `expected`. libzstd keeps a frame's history as pointers into the output, which is guest memory here, so
// the host steps read back what earlier steps wrote as the guest decoder would. Whether a frame decodes on the host is
// decided at its first step, which the stage word tells (+0x70a4: both begins store 0 there; the host stores 1 once it
// takes the frame). A dictionary the host cannot take, or a first step libzstd rejects (it only reads the header's
// size there), leaves that whole frame to the guest decoder, whose DCtx the guest begin set up as before. The begin
// with a DDict stores the dictionary's end (dictContent + dictSize) at +0x7060 and the inline begin stores 0, so the
// host takes the DDict of the last dkb_begin only when that word matches it. An error after the first step (the frame
// header itself is decoded at the second) goes back to the stream as the guest's would, with the same zstd error
// codes; the stream then reports the file as damaged. libzstd may keep split literals in the output buffer past the
// bytes a step returns (up to 128 KiB, within the capacity), which the guest decoder does not; the stream keeps
// nothing there.
// Off by default in Bananza (DKB_ZSTD_NATIVE=1 turns it on): unlike TotK's, Bananza's lifted decoder runs nearly as
// fast as libzstd. On 1.0.0 (the tutorial cave, a warp to the Hilltop Layer, 45 s, Ryzen 7 5700X) the stream made
// 12,288 continue calls for 756 MiB of output: 707 ms in libzstd, about 770 ms in the lifted decoder in check mode,
// and 824 ms of DKB_PROFILE samples in the lifted decoder with the set off. Check mode found no difference.
#define DKB_EXPECTED 0x7068
#define DKB_DICT_END 0x7060
#define DKB_STAGE 0x70a4
#define NSTREAM 64

typedef struct {
    uint64_t guest, ddict;   // the guest DCtx; the DDict its last begin took (0: none)
    ZSTD_DCtx *h;
    int pending, host;       // a begin since the frame started; the frame decodes on the host
} Stream;
static Stream streams[NSTREAM];
static int nstreams;

// For the statistics line: how many guest DCtx the streams used (none in TotK).
static const char *stream_note(void) {
    static _Thread_local char b[48];
    int n = __atomic_load_n(&nstreams, __ATOMIC_RELAXED);
    if (!n) return "";
    snprintf(b, sizeof b, "; %d stream DCtx", n);
    return b;
}
static uint64_t guest_continue, guest_begin;

static Stream *stream_for(uint64_t dctx) {
    Stream *s = NULL;
    plat_mutex_lock(&dict_lock);
    for (int i = 0; i < nstreams && !s; i++)
        if (streams[i].guest == dctx) s = &streams[i];
    if (!s && nstreams < NSTREAM && (streams[nstreams].h = ZSTD_createDCtx())) {
        s = &streams[nstreams++];
        s->guest = dctx;
    }
    plat_mutex_unlock(&dict_lock);
    if (!s) {
        static int logged;
        if (!logged++) rt_log("zstd: more than %d stream DCtx: further ones decode in the guest", NSTREAM);
    }
    return s;
}

// x0 dctx, x1 ddict, at the stream's bl ZSTD_decompressBegin_usingDDict: noted for the frame's first step; the guest
// begin runs as before.
static void dkb_begin(Cpu *c) {
    uint64_t dctx = c->x[0], ddict = c->x[1];
    Stream *s = dctx && dctx < RT_ADDRESS_LIMIT - DKB_STAGE - 4 ? stream_for(dctx) : NULL;
    if (s) s->ddict = ddict, s->pending = 1;
    rt_call(c, guest_begin, 2, dctx, ddict);
}

// The frame's first step: begin the host DCtx with the dictionary of the begin call that preceded it (none when the
// stream began the DCtx inline). 0: the frame stays in the guest.
static int dkb_frame_start(Stream *s) {
    ZSTD_DDict *dd = NULL;
    int pending = s->pending;
    s->pending = 0;
    uint64_t end;   // the guest DCtx's dictionary end: 0 after the inline begin
    memcpy(&end, gp(s->guest + DKB_DICT_END), sizeof end);
    if (end) {
        uint64_t f[3] = {0};   // ZSTD_DDict: dictBuffer, dictContent, dictSize
        if (pending && s->ddict && s->ddict < RT_ADDRESS_LIMIT - 24) memcpy(f, gp(s->ddict), sizeof f);
        if (!f[1] || f[1] + f[2] != end || !(dd = dict_for(s->ddict, f[1], f[2]))) {
            __atomic_add_fetch(&S.fallbacks, 1, __ATOMIC_RELAXED);
            static int logged;
            if (logged++ < 8)
                rt_log("zstd: a stream frame with the dictionary of DDict %#llx (end %#llx) goes to the guest decoder",
                       (unsigned long long)(pending ? s->ddict : 0), (unsigned long long)end);
            return 0;
        }
    }
    return !ZSTD_isError(dd ? ZSTD_decompressBegin_usingDDict(s->h, dd) : ZSTD_decompressBegin(s->h));
}

// x0 dctx, x1 dst, x2 capacity, x3 src, x4 size, at the stream's bl ZSTD_decompressContinue.
static void dkb_continue(Cpu *c) {
    uint64_t a[5];
    memcpy(a, c->x, sizeof a);
    uint64_t dctx = a[0], dst = a[1], cap = a[2], src = a[3], size = a[4];
    Stream *s = dctx && dctx < RT_ADDRESS_LIMIT - DKB_STAGE - 4 && size <= RT_ADDRESS_LIMIT &&
                src <= RT_ADDRESS_LIMIT - size && cap <= RT_ADDRESS_LIMIT && dst <= RT_ADDRESS_LIMIT - cap
                ? stream_for(dctx) : NULL;
    uint32_t *stage = s ? gp(dctx + DKB_STAGE) : NULL;
    int first = s && !*stage;
    if (first) s->host = dkb_frame_start(s);
    if (!s || !s->host) {
        rt_call(c, guest_continue, 5, a[0], a[1], a[2], a[3], a[4]);
        return;
    }
    uint64_t t0 = kern_now_ns();
    int *d = kern_host_track && c->thread ? kern_host_depth(c->thread) : NULL;
    if (d) __atomic_store_n(d, *d + 1, __ATOMIC_RELAXED);
    int away = size >= AWAY_BYTES ? kern_core_away() : 0;
    if (away) __atomic_add_fetch(&S.away, 1, __ATOMIC_RELAXED);
    size_t r = ZSTD_decompressContinue(s->h, gp(dst), (size_t)cap, gp(src), (size_t)size);
    kern_core_back(&away);
    if (d) {
        int n = *d - 1;
        __atomic_store_n(d, n, __ATOMIC_RELAXED);
        if (!n && kern_preempt_pending(c->thread)) kern_host_left(c->thread);
    }
    uint64_t t1 = kern_now_ns();
    if (first && ZSTD_isError(r)) {   // a header libzstd rejects: the frame is the guest's, its DCtx untouched
        s->host = 0;
        __atomic_add_fetch(&S.fallbacks, 1, __ATOMIC_RELAXED);
        static int logged;
        if (logged++ < 8) rt_log("zstd: a stream frame whose first step libzstd rejects (%#llx) goes to the guest decoder: %s",
                                 (unsigned long long)src, ZSTD_getErrorName(r));
        rt_call(c, guest_continue, 5, a[0], a[1], a[2], a[3], a[4]);
        return;
    }
    if (check_mode()) {   // the guest decodes the same part over the host's output; its result stands
        uint8_t *mine = r && !ZSTD_isError(r) ? malloc(r) : NULL;
        if (mine) memcpy(mine, gp(dst), r);
        uint64_t g = rt_call(c, guest_continue, 5, a[0], a[1], a[2], a[3], a[4]);
        __atomic_add_fetch(&S.guest_ns, kern_now_ns() - t1, __ATOMIC_RELAXED);
        uint64_t want = ZSTD_isError(r) ? 0 : ZSTD_nextSrcSizeToDecompress(s->h), got;
        memcpy(&got, gp(dctx + DKB_EXPECTED), sizeof got);
        static int nlog;
        if ((g != r || got != want || (mine && memcmp(mine, gp(dst), r))) && nlog++ < 8)
            rt_log("zstd check: stream MISMATCH at %#llx, %llu bytes (dst %#llx, cap %llu): host %s %llu, next %llu; "
                   "guest %lld, next %llu", (unsigned long long)src, (unsigned long long)size, (unsigned long long)dst,
                   (unsigned long long)cap, ZSTD_isError(r) ? ZSTD_getErrorName(r) : "wrote", (unsigned long long)r,
                   (unsigned long long)want, (long long)g, (unsigned long long)got);
        free(mine);
        __atomic_add_fetch(&S.ns, t1 - t0, __ATOMIC_RELAXED);
        count(size, ZSTD_isError(r) ? 0 : r, 0);
        return;
    }
    if (first) *stage = 1;
    if (!ZSTD_isError(r)) {
        uint64_t next = ZSTD_nextSrcSizeToDecompress(s->h);
        memcpy(gp(dctx + DKB_EXPECTED), &next, sizeof next);
    }
    c->x[0] = r;
    count(size, ZSTD_isError(r) ? 0 : r, t1 - t0);
}

static void host_multiframe(Cpu *c) { decode(c, c->x[5], c->x[6], c->x[7], GUEST_MULTIFRAME, 8); }
static void host_using_ddict(Cpu *c) { decode(c, 0, 0, c->x[5], GUEST_USING_DDICT, 6); }

__attribute__((constructor)) static void zstd_register(void) {
    rt_register_host(HOST_MULTIFRAME, host_multiframe);
    rt_register_host(HOST_USING_DDICT, host_using_ddict);
    int v100 = !strcmp(rt_game_target, "dkb100"), v320 = !strcmp(rt_game_target, "dkb458752");
    if (!v100 && !v320) return;
    guest_continue = v100 ? 0x70003ce730ull : 0x700038caa0ull;
    guest_begin = v100 ? 0x7001489ed0ull : 0x7001677430ull;
    rt_register_host(RT_PATCH_PAGE + 0x2b0, dkb_continue);
    rt_register_host(RT_PATCH_PAGE + 0x2c0, dkb_begin);
}

#endif
