/* MHFU-Android -- texture packs, what each area used: the textures nothing
 * foresaw (texpack_ahead.h), by area, kept in a text file from one run to the
 * next and loaded ahead when the player comes back. The idea is JeffQCD's
 * (FreedomUniteRecomp-Pi4, host/texpack_stage.h). texpack.c calls all of
 * these with its lock held, but for _save. */
#ifndef MHFU_TEXPACK_SEEN_H
#define MHFU_TEXPACK_SEEN_H

/* `file`: where the lists are. index: the number of a pack file by its name
 * (-1: the pack has it no more). */
void mhfu_texseen_load(const char *file, int (*index)(const char *name));
/* The player is in this area now: the pack files to load, at most `cap`. */
int  mhfu_texseen_enter(const char *area, int *files, int cap);
/* A pack file drawn there: kept in its list; put into it when `add`. */
void mhfu_texseen_note(int file, int add);
/* The file as text if it changed since the last call (the caller frees it). */
char *mhfu_texseen_text(const char *(*name)(int file));
/* Writes that text, through a second file: 0 if it is on the disk. No lock. */
int  mhfu_texseen_save(const char *file, const char *text);

#endif
