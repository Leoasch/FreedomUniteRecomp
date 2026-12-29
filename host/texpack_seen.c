/* MHFU-Android -- texture packs, what each area used; see texpack_seen.h.
 *
 *   MHFU textures by area 1
 *   area stage139.ovl 12           its name, how often it was visited
 *   11 ui/hud/0630d74e.ktx2        the last visit that drew it, the pack's file */
#include "texpack_seen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <process.h>
#define getpid _getpid
#else
#include <unistd.h>
#endif

#include <SDL3/SDL.h>

#define HEAD      "MHFU textures by area 1"
#define MAX_AREAS 512                       /* the game has 267 stages */
#define MAX_LIST  400                       /* textures kept for one area */
#define VISITS    10                        /* not drawn in so many visits: forgotten */

typedef struct { int file; unsigned last; } entry;
typedef struct { char name[36]; unsigned visits; entry *list; int n, cap; } area;

static area *g_areas;
static int g_nareas, g_cur = -1;
static volatile int g_dirty;                /* set again by _save, without the lock */

static area *get(const char *name) {
    for (int i = 0; i < g_nareas; i++) if (!strcmp(g_areas[i].name, name)) return &g_areas[i];
    if (!g_areas && !(g_areas = (area *)calloc(MAX_AREAS, sizeof *g_areas))) return NULL;
    if (g_nareas == MAX_AREAS || !*name || strlen(name) >= sizeof g_areas[0].name || strpbrk(name, " \r\n")) return NULL;
    area *a = &g_areas[g_nareas++];
    snprintf(a->name, sizeof a->name, "%s", name);
    return a;
}

static void put(area *a, int file, unsigned last) {
    for (int i = 0; i < a->n; i++) if (a->list[i].file == file) return;
    if (a->n == MAX_LIST) return;
    if (a->n == a->cap) {
        entry *more = (entry *)realloc(a->list, sizeof *more * (size_t)(a->cap ? a->cap * 2 : 16));
        if (!more) return;
        a->list = more;
        a->cap = a->cap ? a->cap * 2 : 16;
    }
    a->list[a->n].file = file;
    a->list[a->n++].last = last;
}

void mhfu_texseen_load(const char *file, int (*index)(const char *name)) {
    FILE *f = fopen(file, "rb");
    /* Another game may be putting its own in place just now. */
    for (int t = 0; !f && t < 5 && SDL_GetPathInfo(file, NULL); t++) { SDL_Delay(10); f = fopen(file, "rb"); }
    if (!f) return;
    char line[1200];
    area *a = NULL;
    int first = 1;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (first && strcmp(line, HEAD)) break;         /* not ours, or a later form: begun anew */
        if (first) { first = 0; continue; }
        char name[36];
        unsigned v;
        int at = 0;
        if (sscanf(line, "area %35s %u", name, &v) == 2) {
            a = get(name);
            if (a) a->visits = v;
        } else if (a && sscanf(line, "%u %n", &v, &at) == 1 && at && line[at]) {
            const int i = index(line + at);
            if (i >= 0) put(a, i, v < a->visits ? v : a->visits);
        }
    }
    fclose(f);
}

int mhfu_texseen_enter(const char *name, int *files, int cap) {
    area *a = get(name);
    g_cur = a ? (int)(a - g_areas) : -1;
    if (!a) return 0;
    a->visits++;
    int n = 0, keep = 0;
    for (int i = 0; i < a->n; i++) {
        if (a->visits - a->list[i].last > VISITS) continue;
        a->list[keep++] = a->list[i];
        if (n < cap) files[n++] = a->list[i].file;
    }
    a->n = keep;
    if (keep) g_dirty = 1;
    return n;
}

void mhfu_texseen_note(int file, int add) {
    if (g_cur < 0) return;
    area *a = &g_areas[g_cur];
    for (int i = 0; i < a->n; i++)
        if (a->list[i].file == file) {
            if (a->list[i].last != a->visits) { a->list[i].last = a->visits; g_dirty = 1; }
            return;
        }
    if (!add) return;
    put(a, file, a->visits);
    g_dirty = 1;
}

char *mhfu_texseen_text(const char *(*name)(int file)) {
    if (!g_dirty) return NULL;
    size_t need = sizeof HEAD + 2;
    for (int i = 0; i < g_nareas; i++) {
        need += 64;
        for (int k = 0; k < g_areas[i].n; k++) need += strlen(name(g_areas[i].list[k].file)) + 16;
    }
    char *t = (char *)malloc(need);
    if (!t) return NULL;
    size_t o = (size_t)snprintf(t, need, "%s\n", HEAD);
    for (int i = 0; i < g_nareas; i++) {
        const area *a = &g_areas[i];
        if (!a->n) continue;
        o += (size_t)snprintf(t + o, need - o, "area %s %u\n", a->name, a->visits);
        for (int k = 0; k < a->n; k++)
            o += (size_t)snprintf(t + o, need - o, "%u %s\n", a->list[k].last, name(a->list[k].file));
    }
    g_dirty = 0;
    return t;
}

int mhfu_texseen_save(const char *file, const char *text) {
    char tmp[1400];
    snprintf(tmp, sizeof tmp, "%s.%d.tmp", file, (int)getpid());       /* two games may share the folder */
    FILE *f = fopen(tmp, "wb");
    if (!f) return -1;
    const size_t n = strlen(text);
    int ok = fwrite(text, 1, n, f) == n;
    ok = fclose(f) == 0 && ok;
    /* In the old one's place, on Windows too; but not there while another game
     * reads that one, which takes it no time. */
    for (int t = 0; ok && t < 10; t++) {
        if (SDL_RenamePath(tmp, file)) return 0;
        SDL_Delay(5 + 5 * t);
    }
    remove(tmp);
    g_dirty = 1;                                        /* with the next area, then */
    return -1;
}
