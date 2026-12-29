/* MHFU-Android -- texture packs, read ahead; see texpack_ahead.h. */
#include "texpack_ahead.h"
#include "region.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "psprecomp/hle.h"
#include "psprecomp/mem.h"

#define SECTOR     2048u
#define TOC_BYTES  26632u                    /* DATA.BIN's start: word i is file i's first sector */
#define TOC_WORDS  (TOC_BYTES / 4)
#define MAX_FILE   (16u << 20)               /* the largest with textures has 3 MB; movies and music are left */
#define MAX_FOUND  4096                      /* pack files in one file of the game's (159 is the most seen) */

static const int BITS[8] = { 16, 16, 16, 32, 4, 8, 16, 32 };   /* PSP_TPSM_5650 .. T32 */

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

/* ---- DATA.BIN (tools/re/databin.py has the whole story) --------------------------- */

int mhfu_texahead_toc(const uint32_t *toc, int words, uint32_t bytes) {
    /* The first file follows the table (at sector 17), and there are 6602 of
     * them, each behind the last: nothing else looks like that. */
    if (words < 2 || toc[0] < TOC_BYTES / SECTOR || toc[0] > 64) return 0;
    int n = 0;
    while (n + 1 < words && toc[n + 1] > toc[n] && toc[n + 1] <= bytes / SECTOR) n++;
    return n >= 1000 ? n : 0;
}

void mhfu_texahead_decipher(uint8_t *p, uint32_t n, uint32_t seed, const uint8_t sbox[256]) {
    uint32_t k0 = seed & 0xFFFF, k1 = seed >> 16;
    if (!k0) k0 = 32653;
    if (!k1) k1 = 9029;
    for (uint32_t i = 0; i < n; i++) p[i] = sbox[p[i]];
    for (uint32_t i = 0; i + 4 <= n; i += 4) {
        k0 = k0 * 32653u % 0xFFF1u;
        k1 = k1 * 9029u % 0xFFD9u;
        p[i] ^= (uint8_t)k0;
        p[i + 1] ^= (uint8_t)(k0 >> 8);
        p[i + 2] ^= (uint8_t)k1;
        p[i + 3] ^= (uint8_t)(k1 >> 8);
    }
}

/* A block: ".TMH0.14", how many pictures, 4 bytes; then for each 16 bytes that
 * start with its size, and 16 with its format at +8, width and height (u16) at
 * +12, then the pixels (and a palette after them, for the paletted ones). */
int mhfu_texahead_scan(const uint8_t *p, uint32_t n, mhfu_tex_match_fn match, int **files) {
    int *out = NULL, have = 0, cap = 0;
    for (uint32_t at = 0; at + 48 <= n; at += 4) {
        if (p[at] != '.' || memcmp(p + at, ".TMH0.14", 8)) continue;
        const uint32_t count = rd32(p + at + 8);
        uint32_t q = at + 16;
        for (uint32_t k = 0; k < count && n - q > 32; k++) {
            const uint32_t size = rd32(p + q), fmt = rd32(p + q + 24);
            const uint32_t w = p[q + 28] | p[q + 29] << 8, h = p[q + 30] | p[q + 31] << 8;
            if (size < 32 || size > n - q) break;
            if (fmt < 8 && w && h && w <= 512 && h <= 512 && w * h * (uint32_t)BITS[fmt] / 8 <= size - 32) {
                int hit[8];
                const int m = match(p + q + 32, size - 32, (int)w, (int)h, (int)fmt, hit, 8);
                for (int i = 0; i < m && have < MAX_FOUND; i++) {
                    int old = 0;
                    for (int j = 0; j < have && !old; j++) old = out[j] == hit[i];
                    if (old) continue;
                    if (have == cap) {
                        int *more = (int *)realloc(out, sizeof *out * (size_t)(cap ? cap * 2 : 32));
                        if (!more) { *files = out; return have; }
                        out = more;
                        cap = cap ? cap * 2 : 32;
                    }
                    out[have++] = hit[i];
                }
            }
            q += size;
        }
        if (q > at + 16) at = (q & ~3u) - 4;            /* on behind the block */
    }
    *files = out;
    return have;
}

/* ---- the thread --------------------------------------------------------------------- */

typedef struct { int *files, n, done; } known;           /* what was in a file, once it was looked at */

static mhfu_tex_match_fn g_match;
static mhfu_tex_want_fn g_want;
static uint32_t g_toc[TOC_WORDS];
static int g_nfiles;
static known *g_known;
static uint64_t g_at, g_end;                             /* DATA.BIN on the image, bytes */
static uint8_t g_sbox[256];
static int g_cipher;

static SDL_Mutex *g_lock;
static SDL_Condition *g_wake;
#define RING 1024
static int g_ring[RING], g_head, g_count;                /* files read, oldest first */
static void (*g_task)(void);

/* On the game's thread, at every read from the disc. */
static void disc_read(uint64_t at, uint32_t size) {
    if (at + size <= g_at + g_toc[0] * (uint64_t)SECTOR || at >= g_end) return;
    const uint32_t from = at < g_at ? 0 : (uint32_t)((at - g_at) / SECTOR);
    const uint32_t to = (uint32_t)((at - g_at + size - 1) / SECTOR);
    int lo = 0, hi = g_nfiles - 1;                       /* the last file that starts at or before `from` */
    while (lo < hi) {
        const int mid = (lo + hi + 1) / 2;
        if (g_toc[mid] <= from) lo = mid; else hi = mid - 1;
    }
    static int last = -1;
    int woke = 0;
    for (int i = lo; i < g_nfiles && g_toc[i] <= to; i++) {
        /* A file read in pieces is one file; read again from its start, a new load. */
        if (i == last && (g_toc[i] < from || at > g_at + (uint64_t)g_toc[i] * SECTOR)) continue;
        last = i;
        SDL_LockMutex(g_lock);
        if (g_count == RING) { g_head = (g_head + 1) % RING; g_count--; }
        g_ring[(g_head + g_count++) % RING] = i;
        SDL_UnlockMutex(g_lock);
        woke = 1;
    }
    if (woke) SDL_SignalCondition(g_wake);
}

static void look(FILE *image, int i) {
    known *k = &g_known[i];
    if (!k->done) {
        k->done = 1;
        const uint32_t n = (g_toc[i + 1] - g_toc[i]) * SECTOR;
        if (n > MAX_FILE) return;
        uint8_t *p = (uint8_t *)malloc(n);
        if (!p) return;
        if (psp_io_disc_read_at(image, g_at + (uint64_t)g_toc[i] * SECTOR, p, n) == n) {
            if (g_cipher) mhfu_texahead_decipher(p, n, g_toc[i], g_sbox);
            if (memcmp(p, "MWo3", 4)) k->n = mhfu_texahead_scan(p, n, g_match, &k->files);
        }
        free(p);
    }
    if (k->n) g_want(k->files, k->n);
}

static int SDLCALL ahead(void *arg) {
    FILE *image = (FILE *)arg;
    SDL_LockMutex(g_lock);
    for (;;) {
        while (!g_count && !g_task) SDL_WaitCondition(g_wake, g_lock);
        if (g_count) {
            const int i = g_ring[g_head];
            g_head = (g_head + 1) % RING;
            g_count--;
            SDL_UnlockMutex(g_lock);
            look(image, i);
        } else {
            void (*fn)(void) = g_task;
            g_task = NULL;
            SDL_UnlockMutex(g_lock);
            fn();
        }
        SDL_LockMutex(g_lock);
    }
    return 0;
}

void mhfu_texahead_task(void (*fn)(void)) {
    if (!g_lock) return;
    SDL_LockMutex(g_lock);
    g_task = fn;
    SDL_UnlockMutex(g_lock);
    SDL_SignalCondition(g_wake);
}

static int find_data(FILE *image) {
    uint32_t lbn = 0, bytes = 0;
    if (psp_io_disc_find(image, "PSP_GAME/USRDIR/DATA.BIN", &lbn, &bytes) != 0 || bytes < TOC_BYTES) return 0;
    g_at = (uint64_t)lbn * SECTOR;
    g_end = g_at + bytes;
    uint8_t *raw = (uint8_t *)malloc(TOC_BYTES);
    if (!raw) return 0;
    const int got = psp_io_disc_read_at(image, g_at, raw, TOC_BYTES) == TOC_BYTES;
    /* FUComplete's is plain; the others' go through the table in the EBOOT. */
    for (g_cipher = 0; got && g_cipher < 2 && !g_nfiles; g_cipher++) {
        if (g_cipher) {
            const uint8_t *t = (const uint8_t *)psp_mem_ptr(MHFU_ADDR_DATA_SBOX, 256);
            if (!t) break;
            memcpy(g_sbox, t, 256);
            mhfu_texahead_decipher(raw, TOC_BYTES, 0, g_sbox);
        }
        for (uint32_t i = 0; i < TOC_WORDS; i++) g_toc[i] = rd32(raw + i * 4);
        g_nfiles = mhfu_texahead_toc(g_toc, (int)TOC_WORDS, bytes);
        if (g_nfiles) break;
    }
    free(raw);
    return g_nfiles;
}

int mhfu_texahead_init(mhfu_tex_match_fn match, mhfu_tex_want_fn want) {
    g_match = match;
    g_want = want;
    FILE *image = psp_io_disc_open();
    if (find_data(image)) g_known = (known *)calloc((size_t)g_nfiles, sizeof *g_known);
    SDL_Mutex *lock = SDL_CreateMutex();
    g_wake = SDL_CreateCondition();
    if (!lock || !g_wake) return -1;
    g_lock = lock;
    if (!SDL_CreateThread(ahead, "texpack ahead", image)) { g_lock = NULL; return -1; }
    if (g_known) psp_io_set_disc_read_hook(disc_read);
    printf("texpack: %s\n", g_known ? "textures are loaded as the game reads its files"
                                    : "DATA.BIN not understood: textures are not loaded ahead from it");
    return 0;
}
