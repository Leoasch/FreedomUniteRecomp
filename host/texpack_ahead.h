/* MHFU-Android -- texture packs, read ahead: which textures the game is about
 * to draw, from the file it is loading.
 *
 * MHFU's textures lie in DATA.BIN's files as they lie in memory later (".TMH0.14"
 * blocks), and a pack knows a texture by a hash of those bytes. So when the
 * game reads a file, the textures in it can be hashed at once and their
 * replacements loaded while the game still shows its loading screen. A thread
 * of its own does that, with its own handle on the disc image: the game's
 * thread only leaves the file's number.
 *
 * Only ever started by texpack.c with a pack in use. */
#ifndef MHFU_TEXPACK_AHEAD_H
#define MHFU_TEXPACK_AHEAD_H

#include <stdint.h>

/* Both called on this module's thread. match: a texture found in a file
 * (its pixels, w * h of them in PSP format `fmt`, `avail` bytes readable):
 * the pack files that may stand for it, at most `cap`; how many. want: a file
 * the game just read holds these. */
typedef int  (*mhfu_tex_match_fn)(const uint8_t *px, uint32_t avail, int w, int h, int fmt, int *files, int cap);
typedef void (*mhfu_tex_want_fn)(const int *files, int n);

/* Starts the thread. It listens to disc reads if DATA.BIN is on the image and
 * its table of contents makes sense; else it only runs the tasks below. */
int  mhfu_texahead_init(mhfu_tex_match_fn match, mhfu_tex_want_fn want);
/* `fn` soon, on that thread (for writing a file without holding up the game).
 * Asked again before it ran: once. */
void mhfu_texahead_task(void (*fn)(void));

/* The parts of it that need no game, for tools/mhfu_texcheck.c: a table of
 * contents checked (the number of files, 0 if it is none), a stretch of a file
 * deciphered in place, the textures in a file handed to `match`. */
int  mhfu_texahead_toc(const uint32_t *toc, int words, uint32_t bytes);
void mhfu_texahead_decipher(uint8_t *p, uint32_t n, uint32_t seed, const uint8_t sbox[256]);
int  mhfu_texahead_scan(const uint8_t *p, uint32_t n, mhfu_tex_match_fn match, int **files);

#endif
