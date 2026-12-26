/* MHFU-Android -- a player far from the hub joins and leaves ad hoc groups.
 *
 *     mhfu_groupcheck [one-way delay, ms]
 *
 * A hub and one client in this process, with a proxy between them that holds
 * every byte back: what a phone on Wi-Fi sees, and the hub's own device never
 * does. Prints PASS or FAIL. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "net/client.h"
#include "net/hub.h"
#include "net/sys.h"

#define MAX_HELD 256
typedef struct { uint64_t at; int n; char d[4096]; } held;
typedef struct { net_sock from, to; held q[MAX_HELD]; } way;

static int g_delay = 60;
static net_sock g_listen;
static uint16_t g_hub_port;

static void carry(void *arg) {
    way *w = (way *)arg;
    unsigned head = 0, tail = 0;
    for (;;) {
        uint8_t ready;
        if (tail - head < MAX_HELD && net_poll(&w->from, 1, &ready, 1) > 0) {
            held *h = &w->q[tail % MAX_HELD];
            h->n = net_recv(w->from, h->d, sizeof h->d);
            if (h->n <= 0) return;
            h->at = net_now_ms() + (uint64_t)g_delay;
            tail++;
        }
        while (head != tail && w->q[head % MAX_HELD].at <= net_now_ms()) {
            held *h = &w->q[head++ % MAX_HELD];
            if (net_send_all(w->to, h->d, (size_t)h->n) != 0) return;
        }
    }
}

static void proxy(void *arg) {
    (void)arg;
    net_sock a = net_tcp_accept(g_listen, NULL, 0), b = net_tcp_connect("127.0.0.1", g_hub_port, 1000);
    way *up = (way *)calloc(1, sizeof *up), *down = (way *)calloc(1, sizeof *down);
    if (!up || !down) exit(1);
    up->from = down->to = a;
    up->to = down->from = b;
    net_thread_start(carry, up);
    net_thread_start(carry, down);
}

/* The next event, or 0 after `ms`. */
static int event(int ms) {
    const uint64_t until = net_now_ms() + (uint64_t)ms;
    int ev, err;
    while (net_now_ms() < until) {
        if (mhn_ctl_next_event(&ev, &err)) return ev;
        net_sleep_ms(1);
    }
    return 0;
}

#define CHECK(cond, what) do { if (!(cond)) { printf("FAIL: %s\n", what); return 1; } printf("ok: %s\n", what); } while (0)

int main(int argc, char **argv) {
    if (argc > 1) g_delay = atoi(argv[1]);
    const int trip = 2 * g_delay + 500;
    const uint8_t mac[6] = { 0x02, 0, 0, 0, 0, 9 };
    char code[MHN_CODE_LEN], group[MHN_GROUP_LEN];
    uint8_t bssid[6];
    uint16_t port = 0;
    net_sys_init();
    mhn_hub *hub = mhn_hub_new(0, 0, 0);
    CHECK(hub && mhn_hub_make_room(hub, code, "", "Host") == 0 && mhn_hub_start_thread(hub) == 0, "hub up");
    g_hub_port = mhn_hub_port(hub);
    g_listen = net_tcp_listen(&port);
    net_thread_start(proxy, NULL);
    CHECK(mhn_client_start("127.0.0.1", port, 0, code, mac, "Far", "") == MHN_OK, "in the room, from afar");

    mhn_ctl_connect("HALL0001");
    CHECK(event(trip) == MHN_EV_CONNECT, "a group joined");
    mhn_ctl_disconnect();
    CHECK(event(trip) == MHN_EV_DISCONNECT, "and left");

    mhn_ctl_connect("HALL0002");
    mhn_ctl_disconnect();
    CHECK(event(trip) == MHN_EV_DISCONNECT, "left before the hub answered: the game hears it left");
    CHECK(event(trip) == 0 && !mhn_ctl_group(group, bssid), "the late answer does not put it back in");

    mhn_ctl_connect("HALL0003");
    mhn_ctl_disconnect();
    mhn_ctl_connect("HALL0004");
    CHECK(event(trip) == MHN_EV_DISCONNECT && event(trip) == MHN_EV_CONNECT && event(trip) == 0,
          "left one and joined another at once: one of each");
    CHECK(mhn_ctl_group(group, bssid) && !memcmp(group, "HALL0004", MHN_GROUP_LEN), "it is in the second one");
    printf("PASS\n");
    return 0;
}
