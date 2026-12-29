/* Checks the texture pack code without the game: mhfu_texcheck DIR (an empty
 * folder to work in). Small packs and a small disc image are made there; the
 * runtime's memory, disc and renderer are the stand-ins below. Every case is a
 * process of its own, since texpack.c starts once: mhfu_texcheck DIR CASE. */
#include "../host/texpack.c"

#ifdef _WIN32
#include <direct.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define make_dir(p) _mkdir(p)
#define set_env(k, v) _putenv_s(k, v)
#else
#include <unistd.h>
#define make_dir(p) mkdir((p), 0777)
#define set_env(k, v) setenv(k, v, 1)
#endif
#include "psprecomp/hle.h"

static int g_bad;
#define CHECK(ok, ...) do { const int ok_ = (ok); printf("%s: ", ok_ ? "ok" : "FAIL"); printf(__VA_ARGS__); printf("\n"); \
                            fflush(stdout); if (!ok_) g_bad++; } while (0)

/* ---- the stand-ins ---------------------------------------------------------------- */
#define GUEST 0x08800000u
static uint8_t g_guest[4 << 20], g_box[256];
static char g_image[600];
static int g_gl = PSP_GL_BC7, g_replacers, g_hooks;
static psp_io_disc_read_fn g_hook;
void *psp_mem_ptr(uint32_t a, uint32_t n) {
    if (a == MHFU_ADDR_DATA_SBOX && n == 256) return g_box;
    return a >= GUEST && n <= sizeof g_guest && a - GUEST <= sizeof g_guest - n ? g_guest + (a - GUEST) : NULL;
}
void psp_render_gl_set_replacer(psp_texture_replacer fn) { (void)fn; g_replacers++; }
int psp_render_gl_compressed_formats(void) { return g_gl; }
void psp_io_set_disc_read_hook(psp_io_disc_read_fn fn) { g_hook = fn; g_hooks++; }
FILE *psp_io_disc_open(void) { return fopen(g_image, "rb"); }
int psp_io_disc_find(FILE *f, const char *path, uint32_t *lbn, uint32_t *size) {
    (void)path;
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    *lbn = 5;
    *size = (uint32_t)ftell(f) - 5 * 2048;
    return 0;
}
uint32_t psp_io_disc_read_at(FILE *f, uint64_t at, void *b, uint32_t n) {
    return f && !fseek(f, (long)at, SEEK_SET) ? (uint32_t)fread(b, 1, n, f) : 0;
}
uint32_t *mhfu_ktx2_decode(const uint8_t *d, size_t n, int want, int *w, int *h, uint32_t *gl, uint32_t *bytes) {
    if (n < 4 || memcmp(d, "good", 4)) return NULL;     /* a "KTX2" of 64 KB, whatever it is asked for */
    *w = *h = 256; *gl = want ? 0x8E8C : 0; *bytes = 65536;
    return (uint32_t *)calloc(1, 65536);
}

/* ---- a disc and a pack ------------------------------------------------------------ */
#define FILES 1200
#define PICS  40                                        /* textures, eight to a file: files 100..104 */
#define SIDE  64                                        /* T8: 4096 bytes */
static uint32_t rnd(void) { static uint32_t s = 2463534242u; s ^= s << 13; s ^= s >> 17; return s ^= s << 5; }
static uint8_t g_pic[PICS][SIDE * SIDE];
static void w32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

static uint32_t block(uint8_t *p, int first, int n) {    /* a .TMH0.14 with pictures, each with a palette behind it */
    uint32_t q = 16;
    memset(p, 0, 16);
    memcpy(p, ".TMH0.14", 8);
    w32(p + 8, (uint32_t)n);
    for (int i = 0; i < n; i++, q += 32 + SIDE * SIDE + 512) {
        memset(p + q, 0, 32 + SIDE * SIDE + 512);
        w32(p + q, 32 + SIDE * SIDE + 512);
        w32(p + q + 16, 16 + SIDE * SIDE);
        w32(p + q + 24, 5);
        w32(p + q + 28, SIDE | SIDE << 16);
        memcpy(p + q + 32, g_pic[first + i], SIDE * SIDE);
    }
    return q;
}
static void encipher(uint8_t *p, uint32_t n, uint32_t seed) {     /* the other way round */
    uint8_t plain[256], back[256];
    uint32_t k0 = seed & 0xFFFF ? seed & 0xFFFF : 32653, k1 = seed >> 16 ? seed >> 16 : 9029;
    for (int i = 0; i < 256; i++) plain[i] = (uint8_t)i;
    for (int i = 0; i < 256; i++) back[g_box[i]] = plain[i];
    for (uint32_t i = 0; i + 4 <= n; i += 4) {
        k0 = k0 * 32653u % 0xFFF1u; k1 = k1 * 9029u % 0xFFD9u;
        w32(p + i, rd32(p + i) ^ (k1 << 16 | k0));
    }
    for (uint32_t i = 0; i < n; i++) p[i] = back[p[i]];
}
static void make_disc(const char *dir, int cipher, int broken) {
    static uint8_t toc[17 * 2048], body[20 * 2048];
    for (int i = 0; i < 256; i++) g_box[i] = (uint8_t)(i * 167 + 13);           /* some permutation */
    snprintf(g_image, sizeof g_image, "%s/disc.img", dir);
    FILE *f = fopen(g_image, "wb");
    for (int i = 0; i < 5 * 2048; i++) fputc(0, f);
    memset(toc, 0, sizeof toc);
    for (uint32_t i = 0; i <= FILES; i++) w32(toc + i * 4, broken == 1 ? rnd() : 17 + i * 20);
    if (cipher) encipher(toc, 26632, 0);
    fwrite(toc, 1, sizeof toc, f);
    for (uint32_t i = 0; i < FILES; i++) {
        memset(body, (int)i, sizeof body);
        if (i >= 100 && i < 100 + PICS / 8) block(body + 48, (int)(i - 100) * 8, 8);
        if (broken == 2 && i >= 100 && i < 103)
            for (int k = 0; k < 400; k++) body[48 + rnd() % 30000] = (uint8_t)rnd();
        if (cipher) encipher(body, sizeof body, 17 + i * 20);
        if (!(broken == 3 && i > 101)) fwrite(body, 1, sizeof body, f);
    }
    fclose(f);
}
static void png(const char *path) {                     /* 4x4 RGBA, stored */
    static const uint8_t head[] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, 4, 0, 0, 0, 4, 8, 6, 0, 0, 0, 0, 0, 0, 0 };
    uint8_t z[2 + 5 + 68 + 4] = { 0x78, 1, 1, 68, 0, (uint8_t)~68, 0xFF };
    for (int y = 0; y < 4; y++) for (int x = 0; x < 16; x++) z[7 + y * 17 + 1 + x] = (uint8_t)(x * y);
    FILE *f = fopen(path, "wb");
    fwrite(head, 1, sizeof head, f);
    fwrite("\0\0\0\x4F" "IDAT", 1, 8, f); fwrite(z, 1, sizeof z, f); fwrite("\0\0\0\0", 1, 4, f);
    fwrite("\0\0\0\0IEND\xAE\x42\x60\x82", 1, 12, f);
    fclose(f);
}
/* keys: 0 the data alone, 1 address and data, 2 palette and data, 3 the address alone */
static uint32_t addr_of(int i) { return GUEST + 0x100000u + (uint32_t)i * 0x2000u; }
static const uint8_t g_clut[1024] = { 1, 2, 3 };
static void make_pack(const char *dir, const char *hash, int keys, const char *ext, int broken) {
    char p[900];
    snprintf(p, sizeof p, "%s/pack", dir); make_dir(p);
    snprintf(p, sizeof p, "%s/pack/textures.ini", dir);
    FILE *f = fopen(p, "wb");
    fprintf(f, "[options]\nversion = 1\nhash = %s\n[hashes]\n", hash);
    g_hash = !strcmp(hash, "xxh32") ? HASH_XXH32 : !strcmp(hash, "xxh64") ? HASH_XXH64 : HASH_QUICK;
    for (int i = 0; i < PICS; i++) {
        const uint32_t h = keys == 3 ? 0 : data_hash(g_pic[i], 0, SIDE * SIDE);
        uint64_t ck = keys == 1 || keys == 3 ? (uint64_t)(addr_of(i) & 0x3FFFFFFF) << 32 : 0;
        if (keys == 2) ck = 0x606u ^ xxh32(g_clut, 512, 0xC0108888u) ^ 0xC5000001u;
        fprintf(f, "%016llx%08x = pic %d.%s\n", (unsigned long long)ck, h, i, ext);
        snprintf(p, sizeof p, "%s/pack/pic %d.%s", dir, i, ext);
        if (broken && i % 4 == 1) { remove(p); continue; }              /* listed, not there */
        if (!strcmp(ext, "png")) png(p);
        else { FILE *k = fopen(p, "wb"); fputs("good", k); fclose(k); }
        if (broken && i % 4 == 2) { FILE *k = fopen(p, "wb"); fputs("no picture", k); fclose(k); }
    }
    /* The pictures again, further on in the list, for textures nobody draws. */
    for (int i = 0; i < PICS; i++) fprintf(f, "%016x%08x = pic %d.%s\n", 0x707, 0x1000 + i, i, ext);
    fclose(f);
    g_hash = HASH_QUICK;
}

/* ---- the game's part --------------------------------------------------------------- */
static int draw(int i) {
    int w, h;
    uint32_t *px = NULL, gl, bytes = 0;
    memcpy(g_guest + (addr_of(i) - GUEST), g_pic[i], SIDE * SIDE);
    const int r = replace(addr_of(i), SIDE, SIDE, SIDE, 5, 0, 0x606, g_clut, 512, 0xC5000001u, &w, &h, &px, &gl, &bytes);
    free(px);
    return r;
}
static void load(int file) {                            /* in pieces, as the game does */
    for (uint32_t k = 0; k < 20; k += 5) g_hook((5 + 17 + (uint64_t)file * 20 + k) * 2048, 5 * 2048);
}
static int quiet(void) {                                /* until the loaders have nothing left: 0 if they never do */
    for (int t = 0, calm = 0; t < 1000; t++) {
        SDL_Delay(5);
        SDL_LockMutex(g_lock);
        int busy = g_nq || g_nahead;
        for (int i = 0; i < g_nfiles && !busy; i++) busy = g_files[i].state == F_LOADING;
        SDL_UnlockMutex(g_lock);
        calm = busy ? 0 : calm + 1;
        if (calm == 10) return 1;
    }
    return 0;
}
static int start(const char *dir) {
    char p[900];
    snprintf(p, sizeof p, "%s/pack", dir);
    set_env("MHFU_TEXPACK", p);
    return mhfu_texpack_init(dir);
}
static int count(int want) { int n = 0; for (int i = 0; i < PICS; i++) n += draw(i) == want; return n; }

static void ahead_case(const char *dir, const char *hash, int keys, const char *ext, int cipher) {
    make_disc(dir, cipher, 0);
    make_pack(dir, hash, keys, ext, 0);
    CHECK(start(dir) == 0 && g_hook, "starts and listens to the disc");
    for (int i = 0; i < 90; i++) load(i);               /* files without a texture */
    CHECK(quiet() && g_loaded == 0, "nothing loaded for files without textures");
    for (int i = 0; i < PICS / 8; i++) load(100 + i);
    CHECK(quiet() && g_loaded == PICS, "the game reads five files: %d of %d pictures loaded", g_loaded, PICS);
    const int n = count(PSP_REPLACE_READY);
    CHECK(n == PICS && !g_late, "all %d there when first drawn", n);
    CHECK(g_undrawn == 0, "none counted as undrawn");
}

static int run(const char *dir, const char *c) {
    for (int i = 0; i < PICS; i++) for (int k = 0; k < SIDE * SIDE; k++) g_pic[i][k] = (uint8_t)rnd();
    char seen[1100];
    if (!strcmp(c, "plain")) ahead_case(dir, "quick", 0, "png", 0);
    else if (!strcmp(c, "ktx2")) ahead_case(dir, "quick", 0, "ktx2", 0);
    else if (!strcmp(c, "cipher")) ahead_case(dir, "quick", 0, "png", 1);
    else if (!strcmp(c, "xxh32")) ahead_case(dir, "xxh32", 0, "png", 0);
    else if (!strcmp(c, "xxh64")) ahead_case(dir, "xxh64", 0, "png", 0);
    else if (!strcmp(c, "address")) ahead_case(dir, "quick", 1, "png", 0);
    else if (!strcmp(c, "palette")) ahead_case(dir, "quick", 2, "png", 0);
    else if (!strcmp(c, "remember1") || !strcmp(c, "remember2") || !strcmp(c, "remember3")) {
        /* By address alone: no file of the game's tells them. */
        make_disc(dir, 0, 0);
        make_pack(dir, "quick", 3, "png", 0);
        CHECK(start(dir) == 0, "starts");
        for (int i = 0; i < PICS / 8; i++) load(100 + i);
        mhfu_texpack_area("stage007.ovl");
        CHECK(quiet(), "quiet");
        const int ready = count(PSP_REPLACE_READY);
        if (c[8] == '1') CHECK(ready == 0 && g_late == PICS, "first visit: %d too early", g_late);
        else CHECK(ready == PICS && !g_late, "after a restart: %d there when first drawn", ready);
        quiet();
        CHECK(count(PSP_REPLACE_READY) == PICS, "all shown after that");
        mhfu_texpack_area("stage008.ovl");
        CHECK(quiet() && !g_nahead, "another area asks for nothing");
        mhfu_texpack_report();
    } else if (!strcmp(c, "together")) {
        /* Run several of these at once in the folder "remember" left: they only share the list. */
        snprintf(g_image, sizeof g_image, "%s/disc.img", dir);
        CHECK(start(dir) == 0, "starts");
        for (int k = 0; k < 60; k++) {
            mhfu_texpack_area("stage007.ovl");
            if (!k) quiet();
            for (int i = 0; i < PICS; i++) draw(i);
            SDL_Delay(rnd() % 8);
        }
        quiet();
        CHECK(!g_late, "the list was whole when it was read: %d too early", g_late);
        save_seen();                                    /* as at the end of the game */
        SDL_LockMutex(g_lock);
        char *left = mhfu_texseen_text(file_name);
        SDL_UnlockMutex(g_lock);
        CHECK(!left, "and the last one was written");
    } else if (!strcmp(c, "forget")) {
        make_disc(dir, 0, 0);
        make_pack(dir, "quick", 3, "png", 0);
        start(dir);
        mhfu_texpack_area("stage001.ovl");
        count(PSP_REPLACE_READY);
        int f[8], n = 0;
        SDL_LockMutex(g_lock);
        for (int i = 0; i < 10; i++) n = mhfu_texseen_enter("stage001.ovl", f, 8);
        CHECK(n == 8, "still asked for ten visits later, no more than fit");
        CHECK(mhfu_texseen_enter("stage001.ovl", f, 8) == 0, "forgotten after that");
        for (int i = 0; i < 100000; i++) { char a[20]; snprintf(a, sizeof a, "stage%d", i); mhfu_texseen_enter(a, f, 8); mhfu_texseen_note(i % PICS, 1); }
        CHECK(mhfu_texseen_enter("stage001.ovl", f, 8) == 0 && mhfu_texseen_enter("a name with spaces", f, 8) == 0, "too many areas, a bad name: no harm");
        SDL_UnlockMutex(g_lock);
    } else if (!strncmp(c, "badlist", 7)) {
        make_disc(dir, 0, 0);
        make_pack(dir, "quick", 3, "png", 0);
        char ini[900];
        snprintf(ini, sizeof ini, "%s/pack/textures.ini", dir);
        snprintf(seen, sizeof seen, "%s/texpack_seen_%08x.txt", dir, pack_id(ini));
        FILE *f = fopen(seen, "wb");
        if (c[7] == '1') for (int i = 0; i < 200000; i++) fputc((int)rnd(), f);
        else {
            fputs("MHFU textures by area 1\n5 pic 1.png\narea stage007.ovl 4\n4 gone.png\n4 ../../x\n99 pic 3.png\n\narea\n4\n4 pic 5.png\n4 pic 5.png\n", f);
            for (int i = 0; i < 5000; i++) fputc('9', f);
        }
        fclose(f);
        CHECK(start(dir) == 0, "a damaged list: starts");
        mhfu_texpack_area("stage007.ovl");
        CHECK(quiet() && g_loaded == (c[7] == '1' ? 0 : 2), "what is good in it is used (%d)", g_loaded);
        count(0);
        quiet();
        mhfu_texpack_report();
        f = fopen(seen, "rb");
        char line[100] = "";
        if (f) { fgets(line, sizeof line, f); fclose(f); }
        CHECK(!strcmp(line, "MHFU textures by area 1\n"), "and written anew");
    } else if (!strcmp(c, "nowrite")) {
        make_disc(dir, 0, 0);
        make_pack(dir, "quick", 3, "png", 0);
        char ini[900];
        snprintf(ini, sizeof ini, "%s/pack/textures.ini", dir);
        snprintf(seen, sizeof seen, "%s/texpack_seen_%08x.txt", dir, pack_id(ini));
        remove(seen);
        make_dir(seen);                                 /* a folder where the file should go */
        CHECK(start(dir) == 0, "starts");
        mhfu_texpack_area("stage007.ovl");
        count(0);
        quiet();
        mhfu_texpack_area("stage008.ovl");
        SDL_Delay(200);
        CHECK(count(PSP_REPLACE_READY) == PICS, "a list that cannot be written: the pack works on");
#ifdef _WIN32
        _rmdir(seen);
#else
        rmdir(seen);
#endif
    } else if (!strcmp(c, "badpics")) {
        make_disc(dir, 0, 0);
        make_pack(dir, "quick", 0, "png", 1);
        CHECK(start(dir) == 0, "starts");
        for (int i = 0; i < PICS / 8; i++) load(100 + i);
        CHECK(quiet() && g_loaded == PICS / 2 && g_failed == PICS / 2, "half the pictures missing or damaged: %d loaded, %d not", g_loaded, g_failed);
        CHECK(count(PSP_REPLACE_READY) == PICS / 2 && count(PSP_REPLACE_NONE) == PICS / 2, "the game's own for the rest, at once");
    } else if (!strcmp(c, "badtoc") || !strcmp(c, "nodisc")) {
        make_disc(dir, 0, 1);
        if (c[0] == 'n') remove(g_image);
        make_pack(dir, "quick", 0, "png", 0);
        CHECK(start(dir) == 0 && !g_hook, "no table of contents: starts, does not listen");
        count(0);
        CHECK(quiet() && count(PSP_REPLACE_READY) == PICS, "pictures load as they are drawn");
    } else if (!strcmp(c, "baddata") || !strcmp(c, "cutdisc")) {
        make_disc(dir, 0, c[0] == 'b' ? 2 : 3);
        make_pack(dir, "quick", 0, "png", 0);
        CHECK(start(dir) == 0, "starts");
        if (g_hook) for (int i = 0; i < PICS / 8; i++) load(100 + i);
        CHECK(quiet(), "damaged game files: %d of %d foreseen", g_loaded, PICS);
        count(0);
        CHECK(quiet() && count(PSP_REPLACE_READY) == PICS, "the rest load as they are drawn");
    } else if (!strcmp(c, "fuzz")) {
        make_pack(dir, "quick", 0, "png", 0);
        make_disc(dir, 0, 0);
        start(dir);
        const uint32_t whole = 16 + 3 * (32 + SIDE * SIDE + 512);
        uint8_t *good = (uint8_t *)malloc(whole);
        block(good, 0, 3);
        long found = 0;
        for (int t = 0; t < 30000; t++) {
            const uint32_t n = t % 3 ? whole : rnd() % whole;
#ifdef _WIN32
            /* Up against a page nobody may read: one byte too far ends the check. */
            static uint8_t *room;
            if (!room) {
                DWORD old;
                room = (uint8_t *)VirtualAlloc(NULL, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
                VirtualProtect(room + 0xF000, 0x1000, PAGE_NOACCESS, &old);
            }
            uint8_t *b = room + 0xF000 - n;
#else
            uint8_t *b = (uint8_t *)malloc(n ? n : 1);
#endif
            memcpy(b, good, n);
            for (int k = 0; k < t % 7; k++) {
                const uint32_t at = (rnd() % 3) * (32 + SIDE * SIDE + 512) + 8 + rnd() % 40;
                if (at < n) b[at] = (uint8_t)(rnd() % 3 ? rnd() : 0xFF);
            }
            int *files = NULL;
            found += mhfu_texahead_scan(b, n, match, &files);
            free(files);
#ifndef _WIN32
            free(b);
#endif
        }
        CHECK(found > 0, "30000 damaged blocks looked through (%ld textures found)", found);
        free(good);
    } else if (!strcmp(c, "budget")) {
        /* 1 MB for 40 pictures of 64 KB: half of it for those not drawn yet. */
        set_env("MHFU_TEXPACK_MB", "1");
        make_disc(dir, 0, 0);
        make_pack(dir, "quick", 0, "ktx2", 0);
        CHECK(start(dir) == 0, "starts");
        for (int i = 0; i < PICS / 8; i++) load(100 + i);
        CHECK(quiet(), "quiet");
        CHECK(g_undrawn <= g_budget / 2 + 5 * 65536 && g_most <= g_budget + 65536, "undrawn %llu KB, at most %llu KB, %d left out",
              (unsigned long long)(g_undrawn >> 10), (unsigned long long)(g_most >> 10), g_noroom);
        int shown = 0;
        for (int i = 0; i < PICS; i++) for (int t = 0; t < 200; t++) { if (draw(i) == PSP_REPLACE_READY) { shown++; break; } SDL_Delay(5); }
        CHECK(shown == PICS && g_bytes <= g_budget, "all %d shown one after the other, %llu KB held", shown, (unsigned long long)(g_bytes >> 10));
    } else if (!strcmp(c, "nogl")) {
        g_gl = -1;
        make_disc(dir, 0, 0);
        make_pack(dir, "quick", 0, "ktx2", 0);
        CHECK(start(dir) == 0, "starts");
        load(100);
        SDL_Delay(300);
        CHECK(g_loaded == 0 && g_nahead == 8, "nothing loaded ahead before the graphics card is known");
        g_gl = PSP_GL_BC7;
        CHECK(quiet() && g_loaded == 8, "and then all of it");
    } else if (!strcmp(c, "off") || !strcmp(c, "none") || !strcmp(c, "noahead")) {
        make_disc(dir, 0, 0);
        make_pack(dir, "quick", 0, "png", 0);
        int r;
        if (c[2] == 'f') { set_env("MHFU_TEXPACK", "0"); r = mhfu_texpack_init(dir); }
        else if (c[2] == 'n') { set_env("MHFU_TEXPACK", ""); r = mhfu_texpack_init(dir); }
        else { set_env("MHFU_TEXPACK_PRELOAD", "0"); r = start(dir); }
        mhfu_texpack_area("stage001.ovl");
        mhfu_texpack_report();
        if (c[2] == 'a') {
            CHECK(r == 0 && !g_hooks && !g_ahead && g_replacers == 1, "MHFU_TEXPACK_PRELOAD=0: not listening, the pack on");
            count(0);
            CHECK(quiet() && count(PSP_REPLACE_READY) == PICS && !g_seen[0], "pictures load as they are drawn, nothing written");
        } else CHECK(r != 0 && !g_hooks && !g_replacers && !g_lock && !g_queue && !g_files && !g_ahead, "no pack: no thread, no memory, not listening");
    } else return 2;
    return g_bad != 0;
}

int main(int argc, char **argv) {
    if (argc == 3) return run(argv[1], argv[2]);
    if (argc != 2) { fprintf(stderr, "mhfu_texcheck DIR (an empty folder)\n"); return 2; }
    static const char *const cases[] = { "none", "off", "noahead", "plain", "ktx2", "cipher", "xxh32", "xxh64", "address", "palette",
        "remember1", "remember2", "remember3", "forget", "badlist1", "badlist2", "nowrite", "badpics", "badtoc", "nodisc", "baddata",
        "cutdisc", "fuzz", "budget", "nogl" };
    int bad = 0, n = (int)(sizeof cases / sizeof cases[0]);
    for (int i = 0; i < n; i++) {
        char cmd[1200], dir[700];
        /* remember1..3 share a folder: the lists stay from one to the next */
        snprintf(dir, sizeof dir, "%s/%.8s", argv[1], cases[i]);
        make_dir(dir);
        printf("--- %s\n", cases[i]);
        fflush(stdout);
#ifdef _WIN32
        snprintf(cmd, sizeof cmd, "\"\"%s\" \"%s\" %s\"", argv[0], dir, cases[i]);
#else
        snprintf(cmd, sizeof cmd, "\"%s\" \"%s\" %s", argv[0], dir, cases[i]);
#endif
        const int r = system(cmd);
        if (r) { printf("FAIL: %s ended with %d\n", cases[i], r); bad++; }
    }
    if (bad) printf("FAILED: %d of %d cases\n", bad, n);
    else printf("PASS: all %d cases\n", n);
    return bad != 0;
}
