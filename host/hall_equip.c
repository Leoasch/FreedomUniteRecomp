/* MHFU-Android -- see hall_equip.h.
 *
 * The method, the layouts and most of the reasoning are Whetstone's (vallode/
 * mhfu-blacksmith, packages/whetstone: blob/hall-equipment.c, blob/hall-rebuild.c;
 * Copyright (c) vallode, GPL-3.0-or-later), written anew here for the host side
 * of the recompiled game, with the addresses found in FUComplete.
 *
 * What the game does:
 *
 *  - Both kinds of Item Box run one menu, init(menu, farm); `farm` 1 leaves out
 *    Change Equipment. The hall's box makes the call with 1 (mhfu_hall_box).
 *
 *  - The hunters' model files sit in groups of 8 slots, a group a hunter. The
 *    rebuild after a change, and the previews, load into group 1: free at home,
 *    the second hunter's in an online hall, whose model then draws from freed
 *    memory. While such a request runs, group 1's slots are exchanged for a
 *    spare group's (mhfu_hall_rebuild_begin / _end).
 *
 *  - A hunter's record goes into the net manager's member lists only on joining
 *    a hall, and a quest builds everybody from those lists: after a change the
 *    quest would have the old weapon's class with the new weapon's model. So the
 *    lists, the record and the copy it joined with are kept as the save is, and
 *    the others are told, who do the same with theirs and draw the hunter again.
 *
 *  - A quest keeps the models the hall loaded. As the hall closes, its members
 *    take the equipment those models were loaded with (mhfu_hall_depart), so the
 *    two agree whatever was still on its way.
 *
 * The others are told by datagrams on a port of our own in the game's group (the
 * hall): every hub and relay carries those, and an older game has no socket
 * there. Each says that its sender has this, whether it is switched on, and the
 * equipment. The full box opens online only when everybody in the hall has said
 * "on"; what is heard is always applied, whatever the own switch says. */
#include "hall_equip.h"
#include "region.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static volatile int g_on = -1;               /* -1: MHFU_HALL_EQUIP not read yet */

int mhfu_hall_on(void) {
    if (g_on < 0) {
        const char *e = getenv("MHFU_HALL_EQUIP");
        g_on = mhfu_hall_available() && e && atoi(e) != 0;
    }
    return g_on;
}

void mhfu_hall_set(int on) { g_on = on && mhfu_hall_available(); }

#if !MHFU_REGION_FUC

int mhfu_hall_available(void) { return 0; }
void mhfu_hall_frame(void) {}
unsigned mhfu_hall_box(unsigned farm) { return farm; }
void mhfu_hall_rebuild_begin(unsigned queue) { (void)queue; }
void mhfu_hall_rebuild_end(void) {}
void mhfu_hall_depart(unsigned town) { (void)town; }
void mhfu_hall_town(unsigned town) { (void)town; }

#else

#include "adhoc.h"
#include "hle_mhfu.h"
#include "net/client.h"
#include "net/proto.h"
#include "net/sys.h"

#include "psprecomp/cpu.h"
#include "psprecomp/dispatch.h"
#include "psprecomp/mem.h"

int mhfu_hall_available(void) { return 1; }

/* ---- the game's memory ---- */

#define RECORDS      6          /* the players table, at the start of the save */
#define RECORD_FIRST 0x30u
#define RECORD_BYTES 0x8Cu      /* +0 (u8): present */
#define RECORD_ID    0x81u      /* the hunter ID */
#define ID_BYTES     8
#define GEAR_AT      0x2Cu      /* in a record: a word, the weapon, 5 pieces of armour (12 bytes each) */
#define GEAR_BYTES   0x4C
#define SAVE_HUNTER  0x28u      /* u8: the local hunter's record */
#define SAVE_GEAR    (0x4A0u + 0x1Cu)     /* the character's, the same bytes as a record's */

#define UNITS_SLOT   0x0Cu      /* the unit manager: 6 hunters' pointers */
#define UNITS_FREED  0x24u      /* a word a unit, which freeing its group clears */
#define UNIT_STAGE   0x29Au     /* u16 */
#define STAGE_HALL   0x55u

#define MEMBERS       4         /* of each of the net manager's lists */
#define MEMBER_BYTES  0xC8u     /* +0 the MAC */
#define MEMBER_RECORD 0x10u
#define QUEST_LIST    0xBC0u
#define QUEST_COUNT   0xBBDu    /* u8 */
#define JOIN_RECORD   0x28u     /* the record the local hunter joined with */
static const uint32_t k_lists[] = { 0x57Cu, 0x89Cu, QUEST_LIST };

#define TOWN_MACS    0x50u      /* the hall's object: its hunters' MACs, 8 bytes apart */

/* The hall's queue of hunters to load: 8 requests of 0x84 bytes, the first one runs. */
#define Q_REQUESTS   8
#define Q_BYTES      0x84u
#define Q_TYPE       0u
#define Q_PLAYER     4u
#define Q_RECORD     8u         /* a record's +0x10 to +0x8B */
#define Q_STATE      0x420u
#define REC_FROM     0x10u
#define REC_TO       0x8Cu
enum { Q_SPAWN = 1, Q_REBUILD = 3, Q_PREVIEW = 4, Q_PREVIEW_WEAPON = 5 };

static int ram(uint32_t a) { return a >= 0x08804000u && a < 0x0A000000u; }
static uint32_t global(uint32_t a) { const uint32_t p = psp_read32(a); return ram(p) ? p : 0; }
static uint32_t save(void)  { return global(MHFU_ADDR_HALL_SAVE); }
static uint32_t net_man(void) { return global(MHFU_ADDR_HALL_NET); }
/* In lobby_task's memory: only while that is loaded. */
static uint32_t queue_(void) { return mhfu_in_lobby() ? global(MHFU_ADDR_HALL_QUEUE) : 0; }

static uint32_t unit(uint32_t n) {
    const uint32_t u = global(MHFU_ADDR_HALL_UNITS);
    return u && n < RECORDS ? global(u + UNITS_SLOT + 4 * n) : 0;
}
/* A hunter as the village and the halls have them, not a quest's. */
static int lobby_unit(uint32_t u) { return u && psp_read32(u) == MHFU_ADDR_HALL_CLASS; }

static uint32_t record(uint32_t s, uint32_t n) { return s + RECORD_FIRST + n * RECORD_BYTES; }

static void get(uint8_t *to, uint32_t from, int n) { for (int i = 0; i < n; i++) to[i] = psp_read8(from + (uint32_t)i); }
static int same(uint32_t a, const uint8_t *b, int n) {
    for (int i = 0; i < n; i++) if (psp_read8(a + (uint32_t)i) != b[i]) return 0;
    return 1;
}
/* Writes what differs; 1 if anything did. */
static int put(uint32_t to, const uint8_t *from, int n) {
    int changed = 0;
    for (int i = 0; i < n; i++)
        if (psp_read8(to + (uint32_t)i) != from[i]) { psp_write8(to + (uint32_t)i, from[i]); changed = 1; }
    return changed;
}
static int any(const uint8_t *b, int n) { for (int i = 0; i < n; i++) if (b[i]) return 1; return 0; }

/* One of the game's own functions, from its thread; everything but memory as it was. */
static uint32_t game_call(uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2) {
    if (!psp_lookup(fn)) return 0;
    const psp_cpu_state saved = psp_cpu;
    psp_cpu.r[PSP_REG_SP] = (psp_cpu.r[PSP_REG_SP] - 64) & ~15u;
    psp_cpu.r[PSP_REG_A0] = a0;
    psp_cpu.r[PSP_REG_A1] = a1;
    psp_cpu.r[PSP_REG_A2] = a2;
    psp_cpu.r[PSP_REG_RA] = 0;
    psp_call_from_host(fn);
    const uint32_t v0 = psp_cpu.r[PSP_REG_V0];
    psp_cpu = saved;
    return v0;
}

/* ---- a spare group for the rebuild ---- */

#define RES_TABLES 0x80000u     /* in the resource manager; then by slot (group * 8 + part): */
#define RES_CONFIG 0xA8u        /* 8 bytes: the pool (u8), the buffer's size */
#define RES_BUFFER 0x258u
#define RES_SIZE   0x318u
#define RES_STATE  0x3D8u       /* u8: 0 empty, 1 and 2 loading, 3 loaded */
#define RES_FILE   0x408u       /* u16 */
#define SLOTS      8u
#define GROUPS     6u
#define SCRATCH    1u           /* the group the rebuild loads into */
#define SPARE      4u           /* the group given memory when every hunter's is taken */
#define BLOCK_TAG  0x7266u      /* our block's in the heap: the game's own are below 0x20 */

static uint32_t g_block, g_block_bytes;      /* SPARE's memory while it has some */

static uint32_t tables(void) { const uint32_t r = global(MHFU_ADDR_HALL_RES); return r ? r + RES_TABLES : 0; }
static uint32_t slot_size(uint32_t t, uint32_t s) { return psp_read32(t + RES_CONFIG + s * 8 + 4); }
static uint32_t slot_buf(uint32_t t, uint32_t s) { return psp_read32(t + RES_BUFFER + s * 4); }

static int buffered(uint32_t t, uint32_t g) {
    for (uint32_t k = 0; k < SLOTS; k++) if (!slot_buf(t, g * SLOTS + k)) return 0;
    return 1;
}

static void set_slot(uint32_t t, uint32_t s, uint32_t pool, uint32_t size, uint32_t at) {
    psp_write8(t + RES_CONFIG + s * 8, (uint8_t)pool);
    psp_write32(t + RES_CONFIG + s * 8 + 4, size);
    psp_write32(t + RES_BUFFER + s * 4, at);
    psp_write32(t + RES_SIZE + s * 4, 0);
    psp_write8(t + RES_STATE + s, 0);
    psp_write16(t + RES_FILE + s * 2, 0xFFFFu);
}

/* SPARE's slots are the block's, cut in order. */
static int is_cut(uint32_t t) {
    uint32_t at = g_block;
    for (uint32_t k = 0; k < SLOTS; k++) {
        if (slot_buf(t, SPARE * SLOTS + k) != at) return 0;
        at += slot_size(t, SPARE * SLOTS + k);
    }
    return 1;
}

static void uncut(uint32_t t) {
    if (is_cut(t)) for (uint32_t k = 0; k < SLOTS; k++) set_slot(t, SPARE * SLOTS + k, 0, 0, 0);
}

/* The heap may have been set up again meanwhile: then the block is no more. */
static void block_check(uint32_t t, uint32_t heap) {
    if (!g_block || (heap && game_call(MHFU_ADDR_HALL_FIND, heap, BLOCK_TAG, 0) == g_block)) return;
    if (t) uncut(t);
    g_block = 0;
}

static int give_spare(uint32_t t, uint32_t heap) {
    uint32_t bytes = 0;
    for (uint32_t k = 0; k < SLOTS; k++) {
        if (psp_read8(t + RES_CONFIG + k * 8) != 1) return 0;     /* group 0's: from the pool */
        bytes += slot_size(t, k);
    }
    if (!bytes) return 0;
    if (!g_block) {
        const uint32_t b = game_call(MHFU_ADDR_HALL_ALLOC, heap, BLOCK_TAG, bytes);
        if (!ram(b)) { printf("hall: no memory for a full hall's spare model (%u bytes)\n", bytes); return 0; }
        g_block = b;
        g_block_bytes = bytes;
        printf("hall: a full hall: %u bytes for the spare model\n", bytes);
    }
    if (is_cut(t)) return 1;
    if (bytes > g_block_bytes) return 0;
    uint32_t at = g_block;
    for (uint32_t k = 0; k < SLOTS; k++) {
        const uint32_t size = slot_size(t, k);
        set_slot(t, SPARE * SLOTS + k, 1, size, at);
        at += size;
    }
    return 1;
}

/* An empty hunter's group with buffers, or 0. */
static uint32_t spare_group(uint32_t t) {
    const uint32_t heap = global(MHFU_ADDR_HALL_HEAP);
    block_check(t, heap);
    for (uint32_t g = GROUPS - 1; g > SCRATCH; g--) if (!unit(g) && buffered(t, g)) return g;
    return heap && !unit(SPARE) && give_spare(t, heap) ? SPARE : 0;
}

/* The block back to the heap, unless a file is loading into it. */
static void release(void) {
    if (!g_block) return;
    const uint32_t t = tables(), heap = global(MHFU_ADDR_HALL_HEAP);
    block_check(t, heap);
    if (!g_block || !t) return;
    if (is_cut(t)) {
        for (uint32_t k = 0; k < SLOTS; k++) {
            const uint8_t st = psp_read8(t + RES_STATE + SPARE * SLOTS + k);
            if (st == 1 || st == 2) return;
        }
        uncut(t);
    }
    game_call(MHFU_ADDR_HALL_FREE, heap, BLOCK_TAG, 0);
    g_block = 0;
}

static void swap_mem(uint32_t a, uint32_t b, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t x = psp_read8(a + i);
        psp_write8(a + i, psp_read8(b + i));
        psp_write8(b + i, x);
    }
}

static void exchange(uint32_t t, uint32_t g) {
    const uint32_t a = SCRATCH * SLOTS, b = g * SLOTS;
    swap_mem(t + RES_CONFIG + a * 8, t + RES_CONFIG + b * 8, SLOTS * 8);
    swap_mem(t + RES_BUFFER + a * 4, t + RES_BUFFER + b * 4, SLOTS * 4);
    swap_mem(t + RES_SIZE + a * 4, t + RES_SIZE + b * 4, SLOTS * 4);
    swap_mem(t + RES_STATE + a, t + RES_STATE + b, SLOTS);
    swap_mem(t + RES_FILE + a * 2, t + RES_FILE + b * 2, SLOTS * 2);
}

static uint32_t g_swapped, g_freed;          /* the group in SCRATCH's place now, and its word */

void mhfu_hall_rebuild_begin(unsigned queue) {
    g_swapped = 0;
    const uint32_t t = tables();
    if (!ram(queue) || !t) return;
    const uint32_t type = psp_read32(queue + Q_TYPE);
    if (type != Q_REBUILD && type != Q_PREVIEW && type != Q_PREVIEW_WEAPON) {
        release();
        /* As a hunter comes into group 1: what a preview left there goes. The load takes a
         * slot that is loaded as done, whichever file it has. */
        if (type == Q_SPAWN && psp_read32(queue + Q_PLAYER) == SCRATCH && !psp_read32(queue + Q_STATE) && !unit(SCRATCH))
            for (uint32_t s = SCRATCH * SLOTS; s < (SCRATCH + 1) * SLOTS; s++)
                if (psp_read8(t + RES_STATE + s) == 3) {
                    psp_write8(t + RES_STATE + s, 0);
                    psp_write16(t + RES_FILE + s * 2, 0xFFFFu);
                }
        return;
    }
    if (!unit(SCRATCH)) return;              /* nobody's: as at home */
    const uint32_t g = spare_group(t);
    if (!g) return;
    g_freed = psp_read32(global(MHFU_ADDR_HALL_UNITS) + UNITS_FREED + 4 * SCRATCH);
    exchange(t, g);
    g_swapped = g;
}

void mhfu_hall_rebuild_end(void) {
    if (!g_swapped) return;
    const uint32_t t = tables(), u = global(MHFU_ADDR_HALL_UNITS);
    if (t) exchange(t, g_swapped);
    if (u) psp_write32(u + UNITS_FREED + 4 * SCRATCH, g_freed);
    g_swapped = 0;
}

/* ---- the others in the hall ---- */

#define PORT       MHFU_HALL_PORT
#define MAGIC      0x3151454Du               /* "MEQ1" */
#define SAY_FRAMES 30
#define FRESH_MS   10000                     /* not heard for this long: not known to have it */
enum { F_ON = 1, F_GEAR = 2 };
#define PACKET     (4 + 1 + ID_BYTES + GEAR_BYTES)

typedef struct {
    uint8_t mac[6], used, on, gear_known;
    uint8_t id[ID_BYTES], gear[GEAR_BYTES];
    uint64_t heard_ms;
} other;
static other g_others[MHN_MAX_MEMBERS];
static volatile int g_allowed = 1;           /* everybody in the hall has it on (or nobody else is there) */
static uint32_t g_respawn;                   /* records (bit n) whose hunter is to be drawn again */

/* The equipment the hall's model of each record's hunter was loaded with. */
static struct { int on; uint8_t id[ID_BYTES], gear[GEAR_BYTES]; } g_drawn[RECORDS];

/* Each piece absent, or of its part's kind with a number inside the game's tables. */
static int gear_valid(const uint8_t *g) {
    static const uint16_t armour[5] = { 420, 436, 420, 411, 409 };
    const uint8_t *w = g + 4;
    const unsigned id = w[2] | w[3] << 8;
    if (w[0] > 1 || (w[0] && !((w[1] == 5 && id < 1150) || (w[1] == 6 && id < 354)))) return 0;
    for (int p = 0; p < 5; p++) {
        const uint8_t *a = g + 0x10 + 12 * p;
        if (a[0] > 1 || (a[0] && (a[1] != p || (unsigned)(a[2] | a[3] << 8) >= armour[p]))) return 0;
    }
    return 1;
}

/* The queued request that loads hunter n, or 0. */
static uint32_t spawning(uint32_t q, uint32_t n) {
    for (uint32_t k = 0; q && k < Q_REQUESTS; k++) {
        const uint32_t r = q + k * Q_BYTES;
        if (psp_read32(r + Q_TYPE) == Q_SPAWN && psp_read32(r + Q_PLAYER) == n) return r;
    }
    return 0;
}

/* What each hunter's model was loaded with: their record, but for one still waiting to be
 * drawn again; one being loaded takes the request's, from its second step on. With no
 * local hunter, as the hall closes, it stays as it was. */
static void look(uint32_t s, uint32_t own, uint32_t q) {
    const uint32_t me = unit(own);
    if (!me) return;
    if (!lobby_unit(me) || !q) { g_respawn = 0; return; }
    for (uint32_t n = 0; n < RECORDS; n++) {
        uint32_t from = record(s, n);
        if (!psp_read8(from)) { g_respawn &= ~(1u << n); g_drawn[n].on = 0; continue; }
        const uint32_t r = spawning(q, n);
        if (r) {
            if (r != q || !psp_read32(q + Q_STATE)) continue;
            from = r + Q_RECORD - REC_FROM;
        } else if (g_respawn >> n & 1 || !lobby_unit(unit(n))) continue;
        get(g_drawn[n].id, from + RECORD_ID, ID_BYTES);
        get(g_drawn[n].gear, from + GEAR_AT, GEAR_BYTES);
        g_drawn[n].on = 1;
    }
}

/* Into every member with this MAC and hunter ID (two players from copies of one save share the ID). */
static int into_members(const uint8_t *mac, const uint8_t *id, const uint8_t *gear) {
    const uint32_t net = net_man();
    int changed = 0;
    for (int l = 0; net && l < 3; l++)
        for (uint32_t m = 0; m < MEMBERS; m++) {
            const uint32_t at = net + k_lists[l] + m * MEMBER_BYTES;
            if (same(at, mac, 6) && same(at + MEMBER_RECORD + RECORD_ID, id, ID_BYTES))
                changed |= put(at + MEMBER_RECORD + GEAR_AT, gear, GEAR_BYTES);
        }
    return changed;
}

static uint32_t g_town;                      /* the hall's object, as its frame last ran */

void mhfu_hall_town(unsigned town) { g_town = ram(town) ? town : 0; }

/* Record n is this other player's: by hunter ID, and by the MAC the hall has for it once it
 * has the own one right (friends with copies of one save share the ID). */
static int is_theirs(uint32_t s, uint32_t own, uint32_t n, const other *o) {
    uint8_t mac[6];
    if (n == own || !psp_read8(record(s, n)) || !same(record(s, n) + RECORD_ID, o->id, ID_BYTES)) return 0;
    mhn_client_mac(mac);
    if (g_town && own < MEMBERS && n < MEMBERS && same(g_town + TOWN_MACS + own * 8, mac, 6))
        return same(g_town + TOWN_MACS + n * 8, o->mac, 6);
    /* The hall does not say: only when nobody else has this ID. */
    for (uint32_t k = 0; k < RECORDS; k++)
        if (k != n && psp_read8(record(s, k)) && same(record(s, k) + RECORD_ID, o->id, ID_BYTES)) return 0;
    return 1;
}

/* What another hunter wears, into the game. In a quest only the members take it: its hunters
 * are built. With no local hunter (the hall or a quest loading) it waits. */
static void apply(const other *o, uint32_t s, uint32_t own, uint32_t q) {
    const uint32_t me = unit(own);
    if (!me) return;
    uint32_t theirs = 0;
    if (lobby_unit(me)) {
        for (uint32_t n = 0; n < RECORDS; n++) {
            if (!is_theirs(s, own, n, o)) continue;
            if (spawning(q, n)) return;      /* the record is what that loads */
            theirs |= 1u << n;
        }
    }
    into_members(o->mac, o->id, o->gear);
    for (uint32_t n = 0; n < RECORDS; n++)
        if (theirs >> n & 1 && put(record(s, n) + GEAR_AT, o->gear, GEAR_BYTES)) {
            g_respawn |= 1u << n;
            printf("hall: hunter %u changed equipment\n", n);
        }
}

/* Draws the hunters again whose equipment changed, one request a frame while the queue is free. */
static void redraw(uint32_t s, uint32_t own, uint32_t q) {
    if (!g_respawn || !q || !lobby_unit(unit(own))) return;
    for (uint32_t n = 0; n < RECORDS; n++) {
        if (!(g_respawn >> n & 1) || !lobby_unit(unit(n))) continue;
        if (psp_read32(q + Q_TYPE)) return;
        const uint32_t r = record(s, n);
        for (uint32_t b = REC_FROM; b < REC_TO; b += 4) psp_write32(q + Q_RECORD + b - REC_FROM, psp_read32(r + b));
        psp_write32(q + Q_PLAYER, n);
        psp_write32(q + Q_STATE, 0);
        psp_write32(q + Q_TYPE, Q_SPAWN);
        g_respawn &= ~(1u << n);
        return;
    }
}

static other *find_other(const uint8_t *mac) {
    for (int i = 0; i < MHN_MAX_MEMBERS; i++)
        if (g_others[i].used && !memcmp(g_others[i].mac, mac, 6)) return &g_others[i];
    return NULL;
}

static void heard(const uint8_t *mac, const uint8_t *b, int len, uint64_t now) {
    if (len != PACKET || mhn_get32(b) != MAGIC) return;
    other *o = find_other(mac);
    if (!o) return;                          /* not in the hall (yet): said again soon */
    o->on = (b[4] & F_ON) != 0;
    o->heard_ms = now;
    if (!(b[4] & F_GEAR) || !any(b + 5, ID_BYTES) || !gear_valid(b + 5 + ID_BYTES)) return;
    memcpy(o->id, b + 5, ID_BYTES);
    memcpy(o->gear, b + 5 + ID_BYTES, GEAR_BYTES);
    o->gear_known = 1;
}

/* Who is in the hall, as the room's hub has it; how many. */
static int others_now(void) {
    mhn_peer p[MHN_MAX_MEMBERS];
    const int n = mhn_ctl_peers(p, MHN_MAX_MEMBERS);
    int fresh = 0;
    for (int i = 0; i < MHN_MAX_MEMBERS; i++) {
        int here = 0;
        for (int k = 0; k < n; k++) here |= g_others[i].used && !memcmp(g_others[i].mac, p[k].mac, 6);
        if (!here) memset(&g_others[i], 0, sizeof g_others[i]);
    }
    for (int k = 0; k < n; k++) {
        if (find_other(p[k].mac)) continue;
        for (int i = 0; i < MHN_MAX_MEMBERS; i++)
            if (!g_others[i].used) { memcpy(g_others[i].mac, p[k].mac, 6); g_others[i].used = 1; fresh = 1; break; }
    }
    return fresh ? -n : n;
}

void mhfu_hall_frame(void) {
    static int sock, frames, last_flags = -1, was_allowed = -1;
    static uint8_t said[ID_BYTES + GEAR_BYTES];
    const uint32_t s = save();
    if (!mhfu_in_lobby()) { g_town = 0; release(); }
    if (!s) return;
    const uint32_t own = psp_read8(s + SAVE_HUNTER), q = queue_();
    if (own >= RECORDS) return;
    look(s, own, q);

    char group[MHN_GROUP_LEN];
    uint8_t bssid[6];
    if (!mhfu_adhoc_in_group() || !mhn_client_online() || !mhn_ctl_group(group, bssid)) {
        memset(g_others, 0, sizeof g_others);
        g_allowed = 1;                       /* alone */
        was_allowed = last_flags = -1;
        return;
    }
    const uint64_t now = net_now_ms();
    int n = others_now(), say = ++frames >= SAY_FRAMES;
    if (n < 0) { say = 1; n = -n; }          /* someone new */
    /* Leaving a hall deletes every socket, and the game's next one gets the number ours had. */
    if (sock <= 0 || mhn_pdp_port(sock) != PORT) sock = mhn_pdp_create(PORT);
    for (int i = 0; sock > 0 && i < 64; i++) {
        uint8_t mac[6], b[512];
        int len = sizeof b;
        const int r = mhn_pdp_recv(sock, mac, NULL, b, &len);
        if (r == 2) { mhn_pdp_delete(sock); sock = 0; break; }      /* nothing of ours is that long */
        if (r != 0) break;
        heard(mac, b, len, now);
    }

    int on = 1, unknown = 0;
    for (int i = 0; i < MHN_MAX_MEMBERS; i++) {
        const other *o = &g_others[i];
        if (!o->used) continue;
        if (!o->heard_ms || now - o->heard_ms > FRESH_MS) { on = 0; unknown++; }
        else if (!o->on) on = 0;
    }
    g_allowed = on;
    if (on != was_allowed && mhfu_hall_on() && n) {
        printf("hall: %d other hunter(s): %s\n", n, on ? "everyone can change equipment" :
               unknown ? "not everyone has said they have the mod: the box stays the hall's" : "someone has it switched off: the box stays the hall's");
        was_allowed = on;
    }

    /* The own equipment into the game's records, and to the others. */
    uint8_t mac[6], out[PACKET], id[ID_BYTES], gear[GEAR_BYTES];
    int flags = mhfu_hall_on() ? F_ON : 0;
    mhn_client_mac(mac);
    get(id, record(s, own) + RECORD_ID, ID_BYTES);
    get(gear, s + SAVE_GEAR, GEAR_BYTES);
    if (q && any(id, ID_BYTES) && lobby_unit(unit(own))) {
        const uint32_t net = net_man();
        int changed = put(record(s, own) + GEAR_AT, gear, GEAR_BYTES);
        changed |= into_members(mac, id, gear);
        if (net && same(net + JOIN_RECORD + RECORD_ID, id, ID_BYTES)) changed |= put(net + JOIN_RECORD + GEAR_AT, gear, GEAR_BYTES);
        if (changed) printf("hall: the own equipment is up to date again\n");
        flags |= F_GEAR;
        if (memcmp(said, id, ID_BYTES) || memcmp(said + ID_BYTES, gear, GEAR_BYTES)) say = 1;
    }
    if (flags != last_flags) say = 1;
    if (say && sock > 0) {
        static const uint8_t everyone[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
        frames = 0;
        last_flags = flags;
        memset(out, 0, sizeof out);
        mhn_put32(out, MAGIC);
        out[4] = (uint8_t)flags;
        if (flags & F_GEAR) {
            memcpy(out + 5, id, ID_BYTES);
            memcpy(out + 5 + ID_BYTES, gear, GEAR_BYTES);
            memcpy(said, id, ID_BYTES);
            memcpy(said + ID_BYTES, gear, GEAR_BYTES);
        }
        mhn_pdp_send(sock, everyone, PORT, out, sizeof out);
    }

    for (int i = 0; i < MHN_MAX_MEMBERS; i++)
        if (g_others[i].used && g_others[i].gear_known) apply(&g_others[i], s, own, q);
    redraw(s, own, q);
}

/* ---- the recompiled code's calls ---- */

unsigned mhfu_hall_box(unsigned farm) {
    const uint32_t s = save();
    if (!farm || !s || !mhfu_hall_on()) return farm;
    const uint32_t me = unit(psp_read8(s + SAVE_HUNTER));
    if (!me || psp_read16(me + UNIT_STAGE) != STAGE_HALL) return farm;      /* the farm's box */
    return g_allowed ? 0 : farm;
}

/* The hall closes for an online quest: its members take what their models were loaded with. */
void mhfu_hall_depart(unsigned town) {
    const uint32_t s = save(), net = net_man();
    if (!s || !net || !ram(town) || !mhfu_adhoc_in_group()) return;
    const uint32_t own = psp_read8(s + SAVE_HUNTER), count = psp_read8(net + QUEST_COUNT);
    if (getenv("MHFU_HALL_DEBUG")) printf("hall: town %08X\n", town);
    for (uint32_t m = 0; m < MEMBERS && m < count; m++) {
        const uint32_t at = net + QUEST_LIST + m * MEMBER_BYTES, rec = at + MEMBER_RECORD;
        uint8_t mac[6], gear[GEAR_BYTES], was[4];
        get(mac, at, 6);
        uint32_t n = 0;
        while (n < MEMBERS && !same(town + TOWN_MACS + n * 8, mac, 6)) n++;
        if (n == MEMBERS || !g_drawn[n].on || !same(rec + RECORD_ID, g_drawn[n].id, ID_BYTES)) continue;
        int changed = 0;
        if (n == own) {
            get(gear, s + SAVE_GEAR, GEAR_BYTES);
            changed = put(rec + GEAR_AT, gear, GEAR_BYTES);
        } else for (uint32_t p = 4; p < GEAR_BYTES; p += 12) {
            get(was, rec + GEAR_AT + p, 4);  /* there, its kind and number: another piece? */
            if (memcmp(was, g_drawn[n].gear + p, 4)) changed |= put(rec + GEAR_AT + p, g_drawn[n].gear + p, 12);
        }
        printf("hall: to the quest: hunter %u, weapon kind %u number %u%s\n", n, psp_read8(rec + GEAR_AT + 5),
               psp_read16(rec + GEAR_AT + 6), changed ? ", as the hall drew them" : "");
    }
    release();
}

#endif
