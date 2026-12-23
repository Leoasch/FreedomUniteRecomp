/* MHFU-Android -- "Create Server" / "Join Server": rooms with a short code
 * instead of addresses and port forwarding. The UI (the desktop window's menu,
 * later the Android overlay) calls these; the game's ad hoc calls then go
 * through whatever room this is in (adhoc.c).
 *
 * Create: on the relay (over the internet), or with a hub inside this app for
 * players on the same Wi-Fi, hotspot or VPN. Join: the code is looked for on
 * the LAN and among the players met before, then on the relay. Over a VPN
 * without broadcast (Tailscale) the first join needs the host's invite, or
 * their address; both sides are remembered, so later rooms are simply listed.
 * The relay is net.cfg's relay=, else the build's (MHFU_DEFAULT_RELAY).
 *
 * Settings live in <root>/net.cfg (written on first run):
 *     nick=Hunter
 *     mac=02:4D:48:xx:xx:xx      a random locally administered address
 *     relay=host[:port]          optional: a public mhfu_hub other than the build's
 *     known=a.b.c.d              players met before, newest first (up to 16 lines) */
#ifndef MHFU_LOBBY_H
#define MHFU_LOBBY_H

#include <stddef.h>
#include <stdint.h>

/* Read (or create) <dir>/net.cfg. Non-NULL overrides win over the file and
 * are not saved: `mac` as "02:AA:BB:CC:DD:EE". */
void mhfu_lobby_init(const char *dir, const char *nick, const char *mac, const char *relay);

/* All of these block for a few seconds at most; run them off the UI thread.
 * create and join return 0, or -1 with a message for the player in `err`.
 *
 * Rooms work as Monster Hunter's online lobbies do: every open room is listed
 * (who hosts it, how many are in), and a room may have a 4-digit passcode
 * that joining it asks for. The code (MH-4K7Q) still joins directly. */
int  mhfu_lobby_create(const char *passcode, int internet, char *err, size_t cap);   /* "" or NULL: no passcode */
/* Whether there is a relay to make rooms on (else create stays on the LAN). */
int  mhfu_lobby_has_relay(void);
/* `where` is a room's code, the host's IPv4 address, or a whole invite with both. */
int  mhfu_lobby_join(const char *where, const char *passcode, char *err, size_t cap);
/* Whether a text (the clipboard's) has a room's code or an address in it. */
int  mhfu_lobby_is_invite(const char *text);
/* The invite to the room this device hosts, to be sent as a message. Returns who
 * can use it; MHFU_INVITE_NONE (and "") when not hosting. */
enum { MHFU_INVITE_NONE = 0, MHFU_INVITE_LAN, MHFU_INVITE_VPN, MHFU_INVITE_INTERNET };
int  mhfu_lobby_invite(char *out, size_t cap);
void mhfu_lobby_leave(void);

typedef struct {
    char code[8];           /* "MH-4K7Q" */
    char name[32];          /* "Fathir's room" */
    int  players;
    int  locked;            /* has a passcode */
    int  internet;          /* on the relay, rather than this network */
    int  fps;               /* the room's frame rate (30 or 60; 0 when its hub does not say) */
    int  ping_ms;           /* the round trip to its hub; -1 not known */
    char game[16];          /* the release its maker plays ("EU" ...), "" when not said */
} mhfu_room;

/* A release's name for the room's notices and lists: "MHFU: Europe", ...,
 * "MHFU: Complete Edition"; "" for "" (a game too old to say). */
const char *mhfu_game_label(const char *tag);

/* The rooms on this network and on the relay (if one is set); how many were
 * written. Takes about a second: it waits for hubs on the LAN to answer. */
int  mhfu_lobby_list(mhfu_room *out, int max);

/* A passcode as typed: "" is fine, else exactly 4 digits. 0 if acceptable. */
int  mhfu_lobby_check_passcode(const char *passcode);

/* One line for a title bar or a banner: "Room MH-4K7Q (LAN), 2 players". */
void mhfu_lobby_status(char *out, size_t cap);
/* The room's code, or "" when not in one. */
void mhfu_lobby_code(char code[8]);

/* The frame rate the game should play at: the player's choice (MHFU_FPS=60,
 * F4 in the window, the Android menu), and in a room no more than the room's
 * (the slowest member's; 30 while unknown). The recompiled EBOOT asks
 * mhfu_fps60() / mhfu_frame_vblanks() where tools/fps60_patch.py put them. */
int  mhfu_fps_target(void);
int  mhfu_fps_preferred(void);
int  mhfu_fps60(void);
/* The cheat's toggles (tools/fps60_patch.py): flips toggle `which`, returns it. */
unsigned mhfu_fps_tog(int which);
/* game_task's table of floats that the 60 fps mode changes (data, not code):
 * once an interrupt tick, as a cheat engine would. */
void mhfu_fps60_data(void);
void mhfu_fps_set_preferred(int fps);

void mhfu_lobby_mac(uint8_t mac[6]);
const char *mhfu_lobby_nick(void);
/* A new name for the rooms this app makes and joins, kept in net.cfg. */
void mhfu_lobby_set_nick(const char *nick);

#endif
