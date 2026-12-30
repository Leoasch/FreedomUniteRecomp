/* MHFU-Android -- see savekeep.h. */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "savekeep.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <io.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#define PATH_CAP 1024
#define NAME_CAP 260
#define FILES    32             /* in one save; the game's have 4 */

/* ---- the system ---- */

#ifdef _WIN32

static UINT g_cp = CP_ACP;
void mhfu_saves_paths_utf8(void) { g_cp = CP_UTF8; }

static SRWLOCK g_lock = SRWLOCK_INIT;
static void lock(void)   { AcquireSRWLockExclusive(&g_lock); }
static void unlock(void) { ReleaseSRWLockExclusive(&g_lock); }

static const WCHAR *wide(const char *s, WCHAR w[PATH_CAP]) {
    if (!MultiByteToWideChar(g_cp, 0, s, -1, w, PATH_CAP)) w[0] = 0;
    return w;
}
static FILE *open_file(const char *path, int write) {
    WCHAR w[PATH_CAP];
    return _wfopen(wide(path, w), write ? L"wb" : L"rb");
}
static int to_disk(FILE *f) { return fflush(f) == 0 && _commit(_fileno(f)) == 0; }
static int replace(const char *from, const char *to) {
    WCHAR a[PATH_CAP], b[PATH_CAP];
    wide(from, a); wide(to, b);
    /* A virus scanner or a backup program may have the old file open for a moment. */
    for (int i = 0; i < 20; i++) {
        if (MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return 0;
        const DWORD e = GetLastError();
        if (e != ERROR_ACCESS_DENIED && e != ERROR_SHARING_VIOLATION) break;
        Sleep(25);
    }
    return -1;
}
static void make_dir(const char *p)    { WCHAR w[PATH_CAP]; CreateDirectoryW(wide(p, w), NULL); }
static void remove_dir(const char *p)  { WCHAR w[PATH_CAP]; RemoveDirectoryW(wide(p, w)); }
static void remove_file(const char *p) { WCHAR w[PATH_CAP]; DeleteFileW(wide(p, w)); }
static int kind_of(const char *p) {                  /* 0 nothing, 1 a file, 2 a folder */
    WCHAR w[PATH_CAP];
    const DWORD a = GetFileAttributesW(wide(p, w));
    return a == INVALID_FILE_ATTRIBUTES ? 0 : a & FILE_ATTRIBUTE_DIRECTORY ? 2 : 1;
}
static void nap(int ms) { Sleep((DWORD)ms); }

/* An open file with a lock on it; NO_HOLD: none. *busy: somebody else's lock is in the way. */
typedef HANDLE hold;
#define NO_HOLD INVALID_HANDLE_VALUE
static hold hold_file(const char *path, int alone, int make, int *busy) {
    WCHAR w[PATH_CAP];
    OVERLAPPED at = { 0 };
    *busy = 0;
    HANDLE h = CreateFileW(wide(path, w), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, make ? OPEN_ALWAYS : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NO_HOLD;
    if (LockFileEx(h, LOCKFILE_FAIL_IMMEDIATELY | (alone ? LOCKFILE_EXCLUSIVE_LOCK : 0), 0, 1, 0, &at)) return h;
    *busy = GetLastError() == ERROR_LOCK_VIOLATION || GetLastError() == ERROR_IO_PENDING;
    CloseHandle(h);
    return NO_HOLD;
}
static void let_go(hold h) { CloseHandle(h); }

static int file_time(const char *p, struct tm *out) {
    WCHAR w[PATH_CAP];
    struct _stat64 st;
    return _wstat64(wide(p, w), &st) == 0 && localtime_s(out, &st.st_mtime) == 0;
}

#else

void mhfu_saves_paths_utf8(void) {}

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static void lock(void)   { pthread_mutex_lock(&g_lock); }
static void unlock(void) { pthread_mutex_unlock(&g_lock); }

static FILE *open_file(const char *path, int write) { return fopen(path, write ? "wb" : "rb"); }
static int to_disk(FILE *f) { return fflush(f) == 0 && fsync(fileno(f)) == 0; }
static int replace(const char *from, const char *to) {
    if (rename(from, to) != 0) return -1;
    char dir[PATH_CAP];
    snprintf(dir, sizeof dir, "%s", to);
    char *s = strrchr(dir, '/');
    if (s) {                                         /* the new name to the disk too, where it can be */
        *s = 0;
        const int d = open(dir, O_RDONLY);
        if (d >= 0) { (void)fsync(d); close(d); }
    }
    return 0;
}
static void make_dir(const char *p)    { (void)mkdir(p, 0777); }
static void remove_dir(const char *p)  { (void)rmdir(p); }
static void remove_file(const char *p) { (void)unlink(p); }
static int kind_of(const char *p) {
    struct stat st;
    return stat(p, &st) != 0 ? 0 : S_ISDIR(st.st_mode) ? 2 : 1;
}
static void nap(int ms) { const struct timespec t = { ms / 1000, ms % 1000 * 1000000L }; nanosleep(&t, NULL); }

typedef int hold;
#define NO_HOLD (-1)
static hold hold_file(const char *path, int alone, int make, int *busy) {
    *busy = 0;
    const int h = open(path, O_RDWR | O_CLOEXEC | (make ? O_CREAT : 0), 0666);
    if (h < 0) return NO_HOLD;
    if (flock(h, (alone ? LOCK_EX : LOCK_SH) | LOCK_NB) == 0) return h;
    *busy = errno == EWOULDBLOCK;
    close(h);
    return NO_HOLD;
}
static void let_go(hold h) { close(h); }

static int file_time(const char *p, struct tm *out) {
    struct stat st;
    return stat(p, &st) == 0 && localtime_r(&st.st_mtime, out) != NULL;
}

#endif

/* The files (want 1) or folders (want 2) in a folder; how many, at most max; -1: more. */
static int entries(const char *dir, int want, char (*out)[NAME_CAP], int max) {
    int n = 0;
#ifdef _WIN32
    char pat[PATH_CAP], name[NAME_CAP];
    WCHAR w[PATH_CAP];
    WIN32_FIND_DATAW fd;
    snprintf(pat, sizeof pat, "%s\\*", dir);
    HANDLE h = FindFirstFileW(wide(pat, w), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        const int k = fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ? 2 : 1;
        if (k != want || !wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (!WideCharToMultiByte(g_cp, 0, fd.cFileName, -1, name, sizeof name, NULL, NULL)) continue;
        if (n == max) { n = -1; break; }
        memcpy(out[n++], name, sizeof name);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(dir);
    if (!d) return 0;
    for (struct dirent *e; (e = readdir(d)) != NULL;) {
        char p[PATH_CAP];
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (kind_of(p) != want) continue;
        if (n == max) { n = -1; break; }
        snprintf(out[n++], NAME_CAP, "%s", e->d_name);
    }
    closedir(d);
#endif
    return n;
}

/* ---- a profile in play ---- */

/* The lock, tried for up to `wait` ms while another is in the way. */
static hold hold_play(const char *root, int alone, int make, int wait, int *busy) {
    char p[PATH_CAP];
    if (snprintf(p, sizeof p, "%s/playing.lock", root) >= (int)sizeof p) { *busy = 0; return NO_HOLD; }
    for (;; wait -= 25) {
        const hold h = hold_file(p, alone, make, busy);
        if (h != NO_HOLD || !*busy || wait <= 0) return h;
        nap(25);
    }
}

void mhfu_saves_play(const char *root) {
    static hold mine = NO_HOLD;                     /* until the process ends */
    int busy;
    /* Shared, so that a second game on this profile still starts. A launcher holds it only
     * while it copies a save: after that wait the game starts whatever it says. */
    if (mine == NO_HOLD) mine = hold_play(root, 0, 1, 5000, &busy);
}

int mhfu_saves_played(const char *root) {
    int busy;
    const hold h = hold_play(root, 1, 0, 0, &busy);
    if (h != NO_HOLD) let_go(h);
    return busy;
}

static hold g_own = NO_HOLD;                        /* the launcher's (lock()) */

int mhfu_saves_own(const char *root) {
    int busy;
    const hold h = hold_play(root, 1, 1, 1000, &busy);    /* a moment: it may only be another launcher asking */
    if (busy) return 0;
    lock();
    if (g_own != NO_HOLD) let_go(g_own);
    g_own = h;
    unlock();
    return 1;
}

void mhfu_saves_disown(void) {
    lock();
    if (g_own != NO_HOLD) let_go(g_own);
    g_own = NO_HOLD;
    unlock();
}

/* ---- files ---- */

static int is_part(const char *name) {
    const size_t n = strlen(name);
    return n >= 5 && !strcmp(name + n - 5, ".part");
}

static int part_name(const char *path, char part[PATH_CAP]) {
    return snprintf(part, PATH_CAP, "%s.part", path) < PATH_CAP ? 0 : -1;
}

/* path.part, on the disk; the file itself is not touched. */
static int put_part(const char *path, const void *data, size_t n) {
    char part[PATH_CAP];
    if (part_name(path, part) != 0) return -1;
    FILE *f = open_file(part, 1);
    if (!f) return -1;
    int ok = (!n || fwrite(data, 1, n, f) == n) && to_disk(f);
    if (fclose(f) != 0) ok = 0;
    if (!ok) remove_file(part);
    return ok ? 0 : -1;
}

/* ... which takes its place. */
static int part_in(const char *path) {
    char part[PATH_CAP];
    if (part_name(path, part) != 0) return -1;
    if (replace(part, path) == 0) return 0;
    remove_file(part);
    return -1;
}

static int put_whole(const char *path, const void *data, size_t n) {
    return put_part(path, data, n) == 0 && part_in(path) == 0 ? 0 : -1;
}

int mhfu_file_put(const char *path, const void *data, size_t n) { return put_whole(path, data, n); }

/* A file's bytes (malloc), or NULL. */
static void *whole(const char *path, size_t *n) {
    FILE *f = open_file(path, 0);
    if (!f) return NULL;
    void *b = NULL;
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size >= 0 && (b = malloc((size_t)size + 1)) != NULL && fread(b, 1, (size_t)size, f) != (size_t)size) { free(b); b = NULL; }
    fclose(f);
    *n = b ? (size_t)size : 0;
    return b;
}

static int same_file(const char *a, const char *b) {
    size_t na, nb;
    void *x = whole(a, &na), *y = whole(b, &nb);
    const int same = x && y && na == nb && !memcmp(x, y, na);
    free(x);
    free(y);
    return same;
}

/* from's bytes as to.part, read again: a copy that is wrong is none. */
static int copy_part(const char *from, const char *to) {
    char part[PATH_CAP];
    size_t n;
    void *b = whole(from, &n);
    if (!b) return -1;
    const int r = put_part(to, b, n);
    free(b);
    if (r != 0) return -1;
    if (part_name(to, part) == 0 && same_file(from, part)) return 0;
    remove_file(part);
    return -1;
}
static int copy_file(const char *from, const char *to) { return copy_part(from, to) == 0 && part_in(to) == 0 ? 0 : -1; }

/* A save's files, without what a stopped write left; how many, 0 if none has anything in it. */
static int save_files(const char *dir, char (*names)[NAME_CAP]) {
    int n = entries(dir, 1, names, FILES), k = 0, filled = 0;
    for (int i = 0; i < n; i++) {
        char p[PATH_CAP];
        if (is_part(names[i])) continue;
        if (k != i) memcpy(names[k], names[i], NAME_CAP);
        snprintf(p, sizeof p, "%s/%s", dir, names[k++]);
        FILE *f = open_file(p, 0);
        if (f) { filled |= fgetc(f) != EOF; fclose(f); }
    }
    return n < 0 ? n : filled ? k : 0;
}

static int same_save(const char *a, const char *b) {
    static char x[FILES][NAME_CAP], y[FILES][NAME_CAP];
    const int n = save_files(a, x);
    if (n <= 0 || save_files(b, y) != n) return 0;
    for (int i = 0; i < n; i++) {
        char p[PATH_CAP], q[PATH_CAP];
        snprintf(p, sizeof p, "%s/%s", a, x[i]);
        snprintf(q, sizeof q, "%s/%s", b, x[i]);
        if (!same_file(p, q)) return 0;
    }
    return 1;
}

static void drop(const char *dir) {                  /* a backup: its files, then the folder */
    static char names[FILES][NAME_CAP];
    for (int n; (n = entries(dir, 1, names, FILES)) != 0;) {
        for (int i = 0; i < (n < 0 ? FILES : n); i++) {
            char p[PATH_CAP];
            snprintf(p, sizeof p, "%s/%s", dir, names[i]);
            remove_file(p);
            if (kind_of(p)) return;                  /* it will not go: leave it */
        }
    }
    remove_dir(dir);
}

/* ---- backups ---- */

static int g_frozen;

int mhfu_saves_begin(void) {
    lock();
    if (!g_frozen) return 1;
    unlock();
    return 0;
}
void mhfu_saves_end(void) { unlock(); }

static void live_dir(const char *root, const char *save, char *out) { snprintf(out, PATH_CAP, "%s/ms/PSP/SAVEDATA/%s", root, save); }
static void kept_dir(const char *root, const char *save, char *out) { snprintf(out, PATH_CAP, "%s/save-backups/%s", root, save); }

/* A folder name and nothing else. */
static int plain_name(const char *s) {
    return s[0] && s[0] != '.' && !strpbrk(s, "/\\:") && strlen(s) < 48;
}

static int parse_id(const char *id, mhfu_save_backup *b) {
    int end = 0;
    memset(b, 0, sizeof *b);
    if (strlen(id) >= sizeof b->id ||
        sscanf(id, "%lld-%4d%2d%2d-%2d%2d%2d%n", &b->seq, &b->year, &b->month, &b->day, &b->hour, &b->minute, &b->second, &end) != 7 ||
        id[end] || b->seq < 0 || b->month < 1 || b->month > 12) return 0;
    snprintf(b->id, sizeof b->id, "%s", id);
    return 1;
}

static int newest_first(const void *a, const void *b) {
    const long long x = ((const mhfu_save_backup *)a)->seq, y = ((const mhfu_save_backup *)b)->seq;
    return x < y ? 1 : x > y ? -1 : 0;
}

#define KEPT_MAX 64
/* One save's backups, newest first. */
static int kept(const char *root, const char *save, mhfu_save_backup *out) {
    static char names[KEPT_MAX][NAME_CAP];
    char dir[PATH_CAP];
    kept_dir(root, save, dir);
    int n = entries(dir, 2, names, KEPT_MAX), k = 0;
    if (n < 0) n = KEPT_MAX;
    for (int i = 0; i < n; i++)
        if (parse_id(names[i], &out[k])) snprintf(out[k++].save, sizeof out[0].save, "%s", save);
    qsort(out, (size_t)k, sizeof *out, newest_first);
    return k;
}

/* ---- when a save was made ----
 * Its files' time, except for one that came back, whose files are as new as its coming.
 * root/save-backups/times.txt has the last of those, newest first: what is in it, and when
 * it was made. A line counts only for a save with just that in it. */
#define TIMES "%s/save-backups/times.txt"
#define TIMES_MAX 16

/* A file's name, size and bytes in a number (FNV-1a); a save's is the sum. */
static unsigned long long mix(unsigned long long h, const void *data, size_t n) {
    const unsigned char *p = data;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ULL;
    return h;
}
static unsigned long long file_print(const char *name, const void *data, size_t n) {
    char size[24];
    snprintf(size, sizeof size, "%llu", (unsigned long long)n);
    return mix(mix(mix(14695981039346656037ULL, name, strlen(name) + 1), size, strlen(size) + 1), data, n);
}
static int save_print(const char *dir, char (*names)[NAME_CAP], int n, unsigned long long *out) {
    *out = 0;
    for (int i = 0; i < n; i++) {
        char p[PATH_CAP];
        size_t size;
        snprintf(p, sizeof p, "%s/%s", dir, names[i]);
        void *b = whole(p, &size);
        if (!b) return 0;
        *out += file_print(names[i], b, size);
        free(b);
    }
    return 1;
}

typedef struct { unsigned long long print; mhfu_save_backup at; } made;

static int times_read(const char *root, made *out) {
    char p[PATH_CAP];
    int n = 0;
    snprintf(p, sizeof p, TIMES, root);
    FILE *f = open_file(p, 0);
    if (!f) return 0;
    for (char line[80]; n < TIMES_MAX && fgets(line, sizeof line, f);) {
        mhfu_save_backup *b = &out[n].at;
        memset(&out[n], 0, sizeof *out);
        if (sscanf(line, "%llx %4d-%2d-%2d %2d:%2d:%2d", &out[n].print, &b->year, &b->month, &b->day, &b->hour, &b->minute, &b->second) == 7) n++;
    }
    fclose(f);
    return n;
}

/* Before the save takes its place: a line for one that then does not come is no harm. Where
 * it cannot be written the save still comes, and shows when it came. */
static void remember(const char *root, unsigned long long print, const mhfu_save_backup *when) {
    made all[TIMES_MAX + 1];
    char p[PATH_CAP], text[(TIMES_MAX + 1) * 64];
    size_t at = 0;
    if (when->year < 1980 || when->year > 9999 || when->month < 1 || when->month > 12 || when->day < 1 || when->day > 31 ||
        when->hour < 0 || when->hour > 23 || when->minute < 0 || when->minute > 59 || when->second < 0 || when->second > 60) return;
    all[0].print = print;
    all[0].at = *when;
    const int n = times_read(root, all + 1) + 1;
    for (int i = 0, k = 0; i < n && k < TIMES_MAX; i++) {
        const mhfu_save_backup *b = &all[i].at;
        if (i && all[i].print == print) continue;
        at += (size_t)snprintf(text + at, sizeof text - at, "%016llx %04d-%02d-%02d %02d:%02d:%02d\n", all[i].print,
                               b->year, b->month, b->day, b->hour, b->minute, b->second);
        k++;
    }
    snprintf(p, sizeof p, "%s/save-backups", root);
    make_dir(p);
    snprintf(p, sizeof p, TIMES, root);
    put_whole(p, text, at);
}

static int saved_at(const char *root, const char *dir, mhfu_save_backup *b) {
    static char names[FILES][NAME_CAP];
    made all[TIMES_MAX];
    unsigned long long print;
    const int n = save_files(dir, names), m = n > 0 ? times_read(root, all) : 0;
    if (m && save_print(dir, names, n, &print))
        for (int i = 0; i < m; i++) if (all[i].print == print) {
            const mhfu_save_backup *a = &all[i].at;
            b->year = a->year; b->month = a->month; b->day = a->day;
            b->hour = a->hour; b->minute = a->minute; b->second = a->second;
            return 1;
        }
    struct tm best = { 0 };
    int have = 0;
    for (int i = 0; i < n; i++) {
        char p[PATH_CAP];
        struct tm t;
        snprintf(p, sizeof p, "%s/%s", dir, names[i]);
        if (!file_time(p, &t)) continue;
        if (!have || mktime(&t) > mktime(&best)) { best = t; have = 1; }
    }
    if (!have) return 0;
    b->year = best.tm_year + 1900; b->month = best.tm_mon + 1; b->day = best.tm_mday;
    b->hour = best.tm_hour; b->minute = best.tm_min; b->second = best.tm_sec;
    return 1;
}

static void prune(const char *root, const char *save) {
    static mhfu_save_backup all[KEPT_MAX];
    static char names[KEPT_MAX][NAME_CAP];
    char dir[PATH_CAP], p[PATH_CAP];
    kept_dir(root, save, dir);
    const int n = kept(root, save, all), m = entries(dir, 2, names, KEPT_MAX);
    for (int i = MHFU_SAVES_KEPT; i < n; i++) { snprintf(p, sizeof p, "%s/%s", dir, all[i].id); drop(p); }
    for (int i = 0; i < m; i++) if (is_part(names[i])) { snprintf(p, sizeof p, "%s/%s", dir, names[i]); drop(p); }
}

/* The save now, put aside. -2: it is there already, as the newest. */
static int put_aside(const char *root, const char *save) {
    static mhfu_save_backup all[KEPT_MAX];
    static char names[FILES][NAME_CAP];
    char live[PATH_CAP], dir[PATH_CAP], to[PATH_CAP], part[PATH_CAP];
    mhfu_save_backup b;
    memset(&b, 0, sizeof b);
    if (!plain_name(save)) return -1;
    live_dir(root, save, live);
    int n = save_files(live, names);
    if (n < 0) return -1;
    if (!n || !saved_at(root, live, &b)) return 0;
    kept_dir(root, save, dir);
    const int k = kept(root, save, all);
    if (k) {
        snprintf(to, sizeof to, "%s/%s", dir, all[0].id);
        if (same_save(live, to)) return -2;
    }
    snprintf(to, sizeof to, "%s/save-backups", root);
    make_dir(to);
    make_dir(dir);
    snprintf(to, sizeof to, "%s/%04lld-%04d%02d%02d-%02d%02d%02d", dir, k ? all[0].seq + 1 : 1,
             b.year, b.month, b.day, b.hour, b.minute, b.second);
    if (snprintf(part, sizeof part, "%s.part", to) >= (int)sizeof part) return -1;
    if (kind_of(part)) drop(part);
    make_dir(part);
    n = save_files(live, names);
    for (int i = 0; i < n; i++) {
        char a[PATH_CAP], c[PATH_CAP];
        snprintf(a, sizeof a, "%s/%s", live, names[i]);
        snprintf(c, sizeof c, "%s/%s", part, names[i]);
        if (copy_file(a, c) != 0) { drop(part); return -1; }
    }
    if (replace(part, to) != 0) { drop(part); return -1; }
    return 1;
}

int mhfu_saves_backup(const char *root, const char *save) {
    const int r = put_aside(root, save);
    if (r == 1) prune(root, save);
    return r == -2 ? 0 : r;
}

int mhfu_saves_list(const char *root, mhfu_save_backup *out, int max) {
    static mhfu_save_backup one[KEPT_MAX];
    static char saves[KEPT_MAX][NAME_CAP];
    char dir[PATH_CAP];
    int n = 0;
    lock();
    snprintf(dir, sizeof dir, "%s/save-backups", root);
    const int s = entries(dir, 2, saves, KEPT_MAX);
    for (int i = 0; i < s; i++) {
        if (!plain_name(saves[i])) continue;
        const int k = kept(root, saves[i], one);
        for (int j = 0; j < k && j < MHFU_SAVES_KEPT && n < max; j++) out[n++] = one[j];
    }
    unlock();
    return n;
}

int mhfu_saves_current(const char *root, const char *save, mhfu_save_backup *out) {
    char dir[PATH_CAP];
    memset(out, 0, sizeof *out);
    if (!plain_name(save)) return 0;
    snprintf(out->save, sizeof out->save, "%s", save);
    live_dir(root, save, dir);
    lock();
    const int r = saved_at(root, dir, out);
    unlock();
    return r;
}

/* The save's folder, made if it is not there. */
static void make_live(const char *root, const char *save, char live[PATH_CAP]) {
    live_dir(root, save, live);
    for (char *s = live + strlen(root) + 1; (s = strchr(s, '/')) != NULL; s++) { *s = 0; make_dir(live); *s = '/'; }
    make_dir(live);
}

static void drop_parts(const char *live, char (*names)[NAME_CAP], int n) {
    char p[PATH_CAP];
    for (int i = 0; i < n; i++) { snprintf(p, sizeof p, "%s/%s.part", live, names[i]); remove_file(p); }
}

/* The n files that wait as .part beside the save take its place. */
static int swap_in(const char *live, char (*names)[NAME_CAP], int n, char *err, size_t cap) {
    static char old[FILES][NAME_CAP];
    char p[PATH_CAP], q[PATH_CAP];
    for (int i = 0; i < n; i++) {
        snprintf(q, sizeof q, "%s/%s", live, names[i]);
        if (part_in(q) == 0) continue;
        drop_parts(live, names + i + 1, n - i - 1);
        snprintf(err, cap, "The save's files are in use by another program. Close it and try again. "
                           "The save you had is the newest backup.");
        return -1;
    }
    const int m = save_files(live, old);             /* what only the other save had */
    for (int i = 0; i < m; i++) {
        int in = 0;
        for (int j = 0; j < n; j++) in |= !strcmp(old[i], names[j]);
        if (!in) { snprintf(p, sizeof p, "%s/%s", live, old[i]); remove_file(p); }
    }
    return 0;
}

static int restore(const char *root, const mhfu_save_backup *b, char *err, size_t cap) {
    static char names[FILES][NAME_CAP];
    char from[PATH_CAP], live[PATH_CAP], p[PATH_CAP], q[PATH_CAP];
    mhfu_save_backup check;
    if (!plain_name(b->save) || !parse_id(b->id, &check)) { snprintf(err, cap, "That is not a backup."); return -1; }
    kept_dir(root, b->save, p);
    snprintf(from, sizeof from, "%s/%s", p, b->id);
    const int n = save_files(from, names);
    if (n <= 0) { snprintf(err, cap, "That backup is not there any more, or is empty. Nothing was changed."); return -1; }
    /* The save now first. Pruned only at the end: the one to go back to may be the oldest. */
    if (put_aside(root, b->save) == -1) {
        snprintf(err, cap, "The save you have now could not be backed up, so nothing was changed. Is the disk full?");
        return -1;
    }
    make_live(root, b->save, live);
    /* All of it beside the save first; only then file by file into its place. */
    for (int i = 0; i < n; i++) {
        snprintf(p, sizeof p, "%s/%s", from, names[i]);
        snprintf(q, sizeof q, "%s/%s", live, names[i]);
        if (copy_part(p, q) == 0) continue;
        drop_parts(live, names, i);
        snprintf(err, cap, "The backup could not be copied back, so nothing was changed. Is the disk full?");
        return -1;
    }
    unsigned long long print;
    if (save_print(from, names, n, &print)) remember(root, print, &check);
    if (swap_in(live, names, n, err, cap) != 0) return -1;
    prune(root, b->save);
    return 0;
}

int mhfu_saves_restore(const char *root, const mhfu_save_backup *b, int freeze, char *err, size_t cap) {
    if (cap) err[0] = 0;
    lock();
    int r = -1;
    if (g_frozen) snprintf(err, cap, "The game is closing already.");
    else if ((r = restore(root, b, err, cap)) == 0 && freeze) g_frozen = 1;
    unlock();
    return r;
}

/* ---- a save from elsewhere (the cloud) ---- */

/* The bytes as path.part, read again. */
static int data_part(const char *path, const mhfu_save_file *f) {
    char part[PATH_CAP];
    size_t n;
    if (put_part(path, f->data, f->size) != 0 || part_name(path, part) != 0) return -1;
    void *b = whole(part, &n);
    const int same = b && n == f->size && (!n || !memcmp(b, f->data, n));
    free(b);
    if (!same) remove_file(part);
    return same ? 0 : -1;
}

/* As Windows compares them. */
static int same_name(const char *a, const char *b) {
    for (; *a && tolower((unsigned char)*a) == tolower((unsigned char)*b); a++, b++) {}
    return tolower((unsigned char)*a) == tolower((unsigned char)*b);
}

static int take_names(const char *save, const mhfu_save_file *f, int n, char (*names)[NAME_CAP]) {
    size_t total = 0;
    if (!plain_name(save) || n < 1 || n > FILES) return -1;
    for (int i = 0; i < n; i++) {
        if (!plain_name(f[i].name) || is_part(f[i].name)) return -1;
        for (int j = 0; j < i; j++) if (same_name(names[j], f[i].name)) return -1;
        snprintf(names[i], NAME_CAP, "%s", f[i].name);
        total += f[i].size;
    }
    return total ? 0 : -1;
}

static int take(const char *root, const char *save, const mhfu_save_file *f, int n, const mhfu_save_backup *when, char *err, size_t cap) {
    static char names[FILES][NAME_CAP];
    char live[PATH_CAP], q[PATH_CAP];
    if (take_names(save, f, n, names) != 0) { snprintf(err, cap, "That is not a save. Nothing was changed."); return -1; }
    if (put_aside(root, save) == -1) {
        snprintf(err, cap, "The save you have now could not be backed up, so nothing was changed. Is the disk full?");
        return -1;
    }
    make_live(root, save, live);
    for (int i = 0; i < n; i++) {
        snprintf(q, sizeof q, "%s/%s", live, names[i]);
        if (data_part(q, &f[i]) == 0) continue;
        drop_parts(live, names, i);
        snprintf(err, cap, "The save could not be written, so nothing was changed. Is the disk full?");
        return -1;
    }
    unsigned long long print = 0;
    for (int i = 0; i < n; i++) print += file_print(names[i], f[i].data, f[i].size);
    if (when) remember(root, print, when);
    if (swap_in(live, names, n, err, cap) != 0) return -1;
    prune(root, save);
    return 0;
}

int mhfu_saves_take(const char *root, const char *save, const mhfu_save_file *f, int n, const mhfu_save_backup *when, char *err, size_t cap) {
    if (cap) err[0] = 0;
    lock();
    int r = -1;
    if (g_frozen) snprintf(err, cap, "The game is closing already.");
    else r = take(root, save, f, n, when, err, cap);
    unlock();
    return r;
}

static int take_aside(const char *root, const char *save, const mhfu_save_file *f, int n, const mhfu_save_backup *when) {
    static mhfu_save_backup all[KEPT_MAX];
    static char names[FILES][NAME_CAP];
    char dir[PATH_CAP], to[PATH_CAP], part[PATH_CAP], q[PATH_CAP];
    if (take_names(save, f, n, names) != 0) return -1;
    snprintf(to, sizeof to, "%s/save-backups", root);
    make_dir(to);
    kept_dir(root, save, dir);
    make_dir(dir);
    const int k = kept(root, save, all);
    snprintf(to, sizeof to, "%s/%04lld-%04d%02d%02d-%02d%02d%02d", dir, k ? all[0].seq + 1 : 1,
             when->year, when->month, when->day, when->hour, when->minute, when->second);
    if (!parse_id(to + strlen(dir) + 1, &all[0])) return -1;
    if (snprintf(part, sizeof part, "%s.part", to) >= (int)sizeof part) return -1;
    if (kind_of(part)) drop(part);
    make_dir(part);
    for (int i = 0; i < n; i++) {
        snprintf(q, sizeof q, "%s/%s", part, names[i]);
        if (data_part(q, &f[i]) != 0 || part_in(q) != 0) { drop(part); return -1; }
    }
    if (replace(part, to) != 0) { drop(part); return -1; }
    prune(root, save);
    return 0;
}

int mhfu_saves_take_aside(const char *root, const char *save, const mhfu_save_file *f, int n, const mhfu_save_backup *when) {
    lock();
    const int r = take_aside(root, save, f, n, when);
    unlock();
    return r;
}

void mhfu_saves_when(const mhfu_save_backup *b, char *out, size_t cap) {
    static const char *const mon[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    snprintf(out, cap, "%d %s %d, %02d:%02d:%02d", b->day, mon[(b->month + 11) % 12], b->year, b->hour, b->minute, b->second);
}
