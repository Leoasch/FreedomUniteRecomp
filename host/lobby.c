/* MHFU-Android -- see lobby.h. */
#include "lobby.h"
#include "region.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "about.h"
#include "psprecomp/mem.h"
#include "net/client.h"
#include "net/hub.h"
#include "net/sys.h"

static char     g_cfg[700];
static char     g_nick[MHN_NICK_LEN] = "Hunter";
static uint8_t  g_mac[6];
static char     g_relay[256];
static uint16_t g_relay_port = MHN_PORT;
static char     g_cfg_relay[256];    /* net.cfg's own relay= line: the only relay saved back */
static mhn_hub *g_hub;           /* the in-app hub, while this app hosts a LAN room */
static int      g_on_relay;
static char     g_room_pass[MHN_PASS_LEN];   /* of the room this device made, for the invite */
static int      g_made_room;
static net_mutex *g_cfg_lock;        /* net.cfg is saved from the UI's threads and the network's */

static int parse_mac(const char *s, uint8_t mac[6]) {
    unsigned v[6];
    if (sscanf(s, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) return -1;
    for (int i = 0; i < 6; i++) mac[i] = (uint8_t)v[i];
    return 0;
}

static void trim(char *s) {
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) s[--n] = 0;
}

static void set_relay(const char *r) {
    snprintf(g_relay, sizeof g_relay, "%s", r ? r : "");
    g_relay_port = MHN_PORT;
    char *colon = strrchr(g_relay, ':');
    if (colon) { g_relay_port = (uint16_t)atoi(colon + 1); *colon = 0; }
}

static void save_cfg(void) {
    uint32_t known[MHN_KNOWN_MAX];
    const int n = mhn_client_known(known, MHN_KNOWN_MAX);
    net_lock(g_cfg_lock);
    FILE *f = fopen(g_cfg, "w");
    if (!f) { net_unlock(g_cfg_lock); return; }
    fprintf(f, "# MHFU-Android multiplayer settings\n");
    fprintf(f, "nick=%s\n", g_nick);
    fprintf(f, "mac=%02X:%02X:%02X:%02X:%02X:%02X\n", g_mac[0], g_mac[1], g_mac[2], g_mac[3], g_mac[4], g_mac[5]);
    fprintf(f, "# relay=host:port of a public mhfu_hub, for rooms over the internet\n");
    if (g_cfg_relay[0]) fprintf(f, "relay=%s\n", g_cfg_relay);
    fprintf(f, "# known=players met before: their rooms are asked for by address\n");
    for (int i = 0; i < n; i++) {
        char ip[16];
        net_ip_str(known[i], ip, sizeof ip);
        fprintf(f, "known=%s\n", ip);
    }
    fclose(f);
    net_unlock(g_cfg_lock);
}

void mhfu_lobby_init(const char *dir, const char *nick, const char *mac, const char *relay) {
    snprintf(g_cfg, sizeof g_cfg, "%s/net.cfg", dir);
    int have_mac = 0, nknown = 0;
    uint32_t known[MHN_KNOWN_MAX];
    if (!g_cfg_lock) g_cfg_lock = net_mutex_new();
    FILE *f = fopen(g_cfg, "r");
    if (f) {
        char line[512];
        while (fgets(line, sizeof line, f)) {
            trim(line);
            if (!strncmp(line, "nick=", 5)) snprintf(g_nick, sizeof g_nick, "%s", line + 5);
            else if (!strncmp(line, "mac=", 4)) have_mac = parse_mac(line + 4, g_mac) == 0;
            else if (!strncmp(line, "relay=", 6)) snprintf(g_cfg_relay, sizeof g_cfg_relay, "%s", line + 6);
            else if (!strncmp(line, "known=", 6) && nknown < MHN_KNOWN_MAX) nknown += net_ip_parse(line + 6, &known[nknown]);
        }
        fclose(f);
    }
    while (nknown) mhn_client_know(known[--nknown]);     /* the newest last, so that it ends up first */
    mhn_client_on_known(save_cfg);
    if (!have_mac) {
        net_random(g_mac + 3, 3);
        g_mac[0] = 0x02;                 /* locally administered, unicast */
        g_mac[1] = 'M';
        g_mac[2] = 'H';
    }
    if (!f || !have_mac) save_cfg();
    mhfu_fps_target();                   /* reads MHFU_FPS and tells the client what to say in rooms */
    mhn_client_set_game(MHFU_REGION_TAG);   /* the rooms show everyone's release */
    /* net.cfg's relay, else the build's (never saved: a newer build may move it). */
    set_relay(g_cfg_relay[0] ? g_cfg_relay : MHFU_DEFAULT_RELAY);
    if (nick && nick[0]) snprintf(g_nick, sizeof g_nick, "%s", nick);
    if (mac && mac[0]) parse_mac(mac, g_mac);
    if (relay && relay[0]) set_relay(relay);
}

static const char *status_text(int st) {
    switch (st) {
    case MHN_NO_ROOM:     return "no room with that code";
    case MHN_ROOM_FULL:   return "the room is full (16 players)";
    case MHN_BAD_VERSION: return "the server runs a different version";
    case MHN_MAC_IN_USE:  return "this device is already in that room";
    case MHN_BAD_PASSCODE: return "wrong passcode";
    default:              return "could not reach the server";
    }
}

static void stop_hub(void) {
    if (!g_hub) return;
    mhn_hub_stop(g_hub);
    mhn_hub_free(g_hub);
    g_hub = NULL;
}

void mhfu_lobby_leave(void) {
    mhn_client_stop();
    stop_hub();
    g_on_relay = 0;
    g_made_room = 0;
}

int mhfu_lobby_check_passcode(const char *p) {
    if (!p || !p[0]) return 0;
    if (strlen(p) != 4) return -1;
    for (int i = 0; i < 4; i++) if (!isdigit((unsigned char)p[i])) return -1;
    return 0;
}

int mhfu_lobby_has_relay(void) { return g_relay[0] != 0; }

int mhfu_lobby_create(const char *pass, int internet, char *err, size_t cap) {
    mhfu_lobby_leave();
    if (mhfu_lobby_check_passcode(pass) != 0) { snprintf(err, cap, "A passcode is 4 digits, or empty."); return -1; }
    if (!pass) pass = "";
    if (internet && g_relay[0]) {
        int st = mhn_client_start(g_relay, g_relay_port, 1, NULL, g_mac, g_nick, pass);
        if (st == MHN_OK) {
            g_on_relay = g_made_room = 1;
            snprintf(g_room_pass, sizeof g_room_pass, "%s", pass);
            return 0;
        }
        snprintf(err, cap, "The internet server: %s.", status_text(st));
        return -1;
    }
    g_hub = mhn_hub_new(MHN_PORT, 1, 0);
    if (!g_hub) g_hub = mhn_hub_new(0, 1, 0);       /* the usual port is taken: any will do */
    char code[MHN_CODE_LEN];
    if (!g_hub || mhn_hub_make_room(g_hub, code, pass, g_nick) != 0 || mhn_hub_start_thread(g_hub) != 0) {
        stop_hub();
        snprintf(err, cap, "Could not start a server on this device.");
        return -1;
    }
    int st = mhn_client_start("127.0.0.1", mhn_hub_port(g_hub), 0, code, g_mac, g_nick, pass);
    if (st != MHN_OK) {
        stop_hub();
        snprintf(err, cap, "The server on this device did not answer.");
        return -1;
    }
    g_made_room = 1;
    snprintf(g_room_pass, sizeof g_room_pass, "%s", pass);
    return 0;
}

/* ---- invites ---- */

int mhfu_lobby_invite(char *out, size_t cap) {
    char code[MHN_CODE_LEN], where[40] = "", pass[24] = "";
    out[0] = 0;
    mhn_client_code(code);
    if (!g_made_room || !code[0]) return MHFU_INVITE_NONE;
    int kind = MHFU_INVITE_INTERNET;
    if (!g_on_relay) {
        /* Tailscale's address if there is one (phones have it too), else another VPN's, else the LAN's. */
        net_local on[32];
        const int n = net_local_list(on, 32);
        int best = -1, best_rank = 0;
        for (int i = 0; i < n; i++) {
            const int rank = !net_ip_private(on[i].ip) ? 0
                           : on[i].kind == NET_VPN ? (on[i].ip >> 22 == (100u << 2 | 1) ? 3 : 2)
                           : on[i].kind == NET_LAN ? 1 : 0;
            if (rank > best_rank) { best = i; best_rank = rank; }
        }
        kind = best_rank >= 2 ? MHFU_INVITE_VPN : MHFU_INVITE_LAN;
        if (best >= 0) {
            char ip[16], port[8] = "";
            net_ip_str(on[best].ip, ip, sizeof ip);
            if (g_hub && mhn_hub_port(g_hub) != MHN_PORT) snprintf(port, sizeof port, ":%u", mhn_hub_port(g_hub));
            snprintf(where, sizeof where, " at %s%s", ip, port);
        }
    }
    if (g_room_pass[0]) snprintf(pass, sizeof pass, ", passcode %s", g_room_pass);
    snprintf(out, cap, "Monster Hunter room %s%s%s. Copy this whole message, then in the game: Join Server > Paste invite.",
             code, where, pass);
    return kind;
}

static int same_word(const char *s, const char *word) {     /* s starts with word, any case */
    for (; *word; s++, word++) if (tolower((unsigned char)*s) != *word) return 0;
    return 1;
}

/* What a typed or pasted text says: "MH-4K7Q" or "" into code, the address (or 0), its port,
 * and the passcode or "". */
static void read_invite(const char *text, char code[MHN_CODE_LEN], uint32_t *ip, uint16_t *port, char pass[MHN_PASS_LEN]) {
    code[0] = pass[0] = 0;
    *ip = 0;
    *port = MHN_PORT;
    for (const char *p = text; *p; p++) {
        if (p > text && (isalnum((unsigned char)p[-1]) || p[-1] == '.')) continue;     /* not at a word's start */
        if (!code[0] && same_word(p, "mh-")) {
            size_t n = 0;
            while (isalnum((unsigned char)p[3 + n])) n++;
            if (n == 4) {
                snprintf(code, MHN_CODE_LEN, "MH-%.4s", p + 3);
                for (char *c = code; *c; c++) *c = (char)toupper((unsigned char)*c);
            }
        } else if (!pass[0] && same_word(p, "passcode")) {
            const char *d = p + 8;
            while (*d == ' ' || *d == ':') d++;
            size_t n = 0;
            while (isdigit((unsigned char)d[n])) n++;
            if (n == 4) snprintf(pass, MHN_PASS_LEN, "%.4s", d);
        } else if (!*ip && isdigit((unsigned char)*p)) {
            char a[16];
            size_t n = strspn(p, "0123456789.");
            const char *end = p + n;
            while (n && p[n - 1] == '.') n--;               /* a full stop after it */
            if (n >= sizeof a || isalnum((unsigned char)*end)) continue;
            memcpy(a, p, n);
            a[n] = 0;
            if (!net_ip_parse(a, ip)) { *ip = 0; continue; }
            const int v = *end == ':' ? atoi(end + 1) : 0;
            if (v > 0 && v < 65536) *port = (uint16_t)v;
        }
    }
    if (code[0] || *ip) return;
    /* Nothing but a code, as typed: "4k7q", "mh4k7q", "mh 4k7q". */
    char raw[8];
    size_t n = 0;
    for (const char *p = text; *p; p++) {
        if (!isalnum((unsigned char)*p)) continue;
        if (n == sizeof raw - 1) return;
        raw[n++] = (char)toupper((unsigned char)*p);
    }
    raw[n] = 0;
    const char *tail = n == 6 && raw[0] == 'M' && raw[1] == 'H' ? raw + 2 : raw;
    if (strlen(tail) == 4) snprintf(code, MHN_CODE_LEN, "MH-%s", tail);
}

int mhfu_lobby_is_invite(const char *text) {
    char code[MHN_CODE_LEN], pass[MHN_PASS_LEN];
    uint32_t ip;
    uint16_t port;
    read_invite(text, code, &ip, &port, pass);
    return code[0] || ip;
}

int mhfu_lobby_list(mhfu_room *out, int max) {
    static mhn_room_info found[MHN_LIST_MAX];
    int n = mhn_lan_list(found, MHN_LIST_MAX, 900);
    if (g_relay[0]) {
        const int k = mhn_hub_list(g_relay, g_relay_port, found + n, MHN_LIST_MAX - n, 3000);
        if (k > 0) n += k;
    }
    int w = 0;
    for (int i = 0; i < n && w < max; i++) {
        int dup = 0;                     /* a relay room seen on the LAN too */
        for (int k = 0; k < w; k++) dup |= !strcmp(out[k].code, found[i].code);
        if (dup) continue;
        memcpy(out[w].code, found[i].code, sizeof out[w].code);
        snprintf(out[w].name, sizeof out[w].name, "%s", found[i].name);
        out[w].players = found[i].players;
        out[w].locked = found[i].locked;
        out[w].internet = found[i].relay;
        out[w].fps = found[i].fps;
        out[w].ping_ms = found[i].ping_ms;
        snprintf(out[w].game, sizeof out[w].game, "%s", found[i].game);
        w++;
    }
    return w;
}

/* In: the host is asked directly from now on. */
static int joined(const char *host) {
    uint32_t ip;
    if (net_ip_parse(host, &ip) && mhn_client_know(ip)) save_cfg();
    return 0;
}

static int join_failed(char *err, size_t cap, const char *code, int st, const char *pass) {
    if (st == MHN_BAD_PASSCODE && !pass[0]) snprintf(err, cap, "%s has a passcode: type it too.", code);
    else snprintf(err, cap, "%s: %s.", code, status_text(st));
    return -1;
}

int mhfu_lobby_join(const char *where, const char *pass, char *err, size_t cap) {
    mhfu_lobby_leave();
    char code[MHN_CODE_LEN], said[MHN_PASS_LEN], host[64];
    uint32_t ip;
    uint16_t port, at;
    read_invite(where, code, &ip, &at, said);
    if (!code[0] && !ip) {
        snprintf(err, cap, "Type a room code (MH-4K7Q) or the host's address, or paste the whole invite.");
        return -1;
    }
    if (!pass || !pass[0]) pass = said;

    if (code[0] && mhn_lan_find(code, host, sizeof host, &port, 1500) == 0) {
        int st = mhn_client_start(host, port, 0, code, g_mac, g_nick, pass);
        if (st == MHN_OK) return joined(host);
        if (st != -1) return join_failed(err, cap, code, st, pass);
    }
    if (ip) {
        /* Whatever room is open there now: an invite to last week's room still finds its host. */
        static mhn_room_info rooms[MHN_LIST_MAX];
        net_ip_str(ip, host, sizeof host);
        const int n = mhn_hub_list(host, at, rooms, MHN_LIST_MAX, 4000);
        if (n > 0) {
            int k = 0;
            for (int i = 0; i < n; i++) if (!strcmp(rooms[i].code, code)) k = i;
            int st = mhn_client_start(host, at, 0, rooms[k].code, g_mac, g_nick, pass);
            if (st == MHN_OK) return joined(host);
            return join_failed(err, cap, rooms[k].code, st, pass);
        }
        if (!g_relay[0] || !code[0]) {
            if (n == 0) snprintf(err, cap, "No room is open at %s.", host);
            else snprintf(err, cap, "No answer from %s. Is the room open, and is the same VPN (like Tailscale) on for both of you?", host);
            return -1;
        }
    }
    if (g_relay[0]) {
        int st = mhn_client_start(g_relay, g_relay_port, 0, code, g_mac, g_nick, pass);
        if (st == MHN_OK) { g_on_relay = 1; return 0; }
        return join_failed(err, cap, code, st, pass);
    }
    snprintf(err, cap, "No room %s here. If the host is somewhere else, ask them for the invite and paste it.", code);
    return -1;
}

void mhfu_lobby_code(char code[8]) { mhn_client_code(code); }

const char *mhfu_game_label(const char *tag) {
    if (!tag || !tag[0]) return "";
    if (!strcmp(tag, "EU")) return "MHFU: Europe";
    if (!strcmp(tag, "US")) return "MHFU: USA";
    if (!strcmp(tag, "JP")) return "MHP2G: Japan";
    if (!strcmp(tag, "FUC")) return "MHFU: Complete Edition";
    return tag;                          /* a release newer than this build */
}

void mhfu_lobby_status(char *out, size_t cap) {
    char code[MHN_CODE_LEN];
    mhn_client_code(code);
    if (!code[0]) { snprintf(out, cap, "Offline"); return; }
    mhn_peer m[MHN_MAX_MEMBERS];
    int n = mhn_client_members(m, MHN_MAX_MEMBERS) + 1;
    const int ms = mhn_client_ping_ms();
    char ping[24] = "";
    if (ms >= 0) snprintf(ping, sizeof ping, ", ping %d ms", ms);
    snprintf(out, cap, "Room %s (%s%s), %d player%s%s", code, g_on_relay ? "internet" : "LAN",
             g_hub ? ", hosting" : "", n, n == 1 ? "" : "s", ping);
}

static int g_fps_pref = -1;          /* -1: not read yet */

void mhfu_fps_set_preferred(int fps) {
    /* A build without the 60 fps patches (the USA one, for now) stays at 30. */
    g_fps_pref = fps >= 60 && MHFU_HAS_FPS60 ? 60 : 30;
    mhn_client_set_fps(g_fps_pref);
}

int mhfu_fps60(void) { return mhfu_fps_target() >= 60; }

unsigned mhfu_fps_tog(int which) {
    static unsigned t[8];
    return t[which & 7] ^= 1u;
}

/* At 0x09B07C98 in game_task's data: 2.0, 3.0, 4.0 at 30 fps, halved at 60
 * (the "60 FPS" cheat's last group). Only written when the three are one of
 * the two sets, which is also how another overlay in the slot is left alone. */
void mhfu_fps60_data(void) {
    static const uint32_t at30[3] = { 0x40000000u, 0x40400000u, 0x40800000u };
    static const uint32_t at60[3] = { 0x3F800000u, 0x3FC00000u, 0x40000000u };
    const uint32_t a = MHFU_ADDR_FPS60_TABLE;
    if (!a) return;                      /* not known in this build */
    const uint32_t now[3] = { psp_read32(a), psp_read32(a + 4), psp_read32(a + 8) };
    const int fps60 = mhfu_fps60();
    const uint32_t *from = fps60 ? at30 : at60, *to = fps60 ? at60 : at30;
    if (memcmp(now, from, sizeof now)) return;
    for (int i = 0; i < 3; i++) psp_write32(a + 4u * (uint32_t)i, to[i]);
}

int mhfu_fps_preferred(void) {
    if (g_fps_pref < 0) mhfu_fps_target();
    return g_fps_pref;
}

int mhfu_fps_target(void) {
    if (g_fps_pref < 0) {
        const char *e = getenv("MHFU_FPS");
        mhfu_fps_set_preferred(e && atoi(e) >= 60 ? 60 : 30);
    }
    if (!mhn_client_online()) return g_fps_pref;
    const int room = mhn_client_room_fps();
    return room >= 60 && g_fps_pref >= 60 ? 60 : 30;
}

void mhfu_lobby_mac(uint8_t mac[6]) { memcpy(mac, g_mac, 6); }
const char *mhfu_lobby_nick(void) { return g_nick; }

void mhfu_lobby_set_nick(const char *nick) {
    snprintf(g_nick, sizeof g_nick, "%s", nick);
    save_cfg();
}
