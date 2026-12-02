/* test_d2pn1.c - rel029a B-net: the two-person door over the network (native/d2pn1.h): wire, sender change detection, receiver freshness, the join rule, and two PCs on a model of the door */
#include <stdio.h>
#include <string.h>
#include "../native/d2pn1.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

/* a model of one PC's door: own human waits after his press (phase 2 -> 4 at once, the partner is a human), the puppet's wait byte is set by the join */
typedef struct { unsigned phase; int w[2]; int own; d2n_t net; } pc_t;

int main(void)
{
    uint32_t k[4] = {1, 2, 3, 4}, k2[4] = {1, 2, 3, 5};
    d2n_msg m, d;
    uint8_t b[D2N_LEN];
    memset(&m, 0, sizeof m);
    m.waiting = 1, m.side = 1, m.flag = 1, memcpy(m.k4, k, 16);
    CHECK(d2n_enc(b, &m) == D2N_LEN && d2n_dec(b, D2N_LEN, &d) && d.waiting == 1 && d.side == 1 && d.flag == 1 && !memcmp(d.k4, k, 16));
    CHECK(!d2n_dec(b, D2N_LEN - 1, &d) && !d2n_dec(NULL, D2N_LEN, &d));
    b[0] = 9;
    CHECK(!d2n_dec(b, D2N_LEN, &d));
    b[0] = D2N_VER, b[1] = 2;
    CHECK(!d2n_dec(b, D2N_LEN, &d));

    d2n_t t;
    d2n_reset(&t);
    CHECK(!d2n_tx_step(&t, k, 0, 0, 0, 100, &m));                 /* a door nobody waits at says nothing */
    CHECK(d2n_tx_step(&t, k, 1, 1, 1, 200, &m) && m.waiting == 1);/* the wait starts: told */
    CHECK(!d2n_tx_step(&t, k, 1, 1, 1, 300, &m));                 /* nothing new */
    CHECK(!d2n_tx_step(&t, k, 1, 1, 1, 200 + D2N_REPEAT_MS - 1, &m));
    CHECK(d2n_tx_step(&t, k, 1, 1, 1, 200 + D2N_REPEAT_MS, &m));  /* repeated while it lasts */
    CHECK(d2n_tx_step(&t, k, 0, 1, 1, 1900, &m) && m.waiting == 0);/* the wait ended: told once */
    CHECK(!d2n_tx_step(&t, k, 0, 1, 1, 2000, &m) && !d2n_tx_step(&t, k, 0, 1, 1, 9000, &m));
    CHECK(d2n_tx_step(&t, k2, 1, 0, 0, 10000, &m) && !memcmp(m.k4, k2, 16));   /* another door is its own entry */

    d2n_reset(&t);
    CHECK(!d2n_partner_waits(&t, k, 100));
    m.waiting = 1, memcpy(m.k4, k, 16);
    d2n_rx(&t, &m, 1000);
    CHECK(d2n_partner_waits(&t, k, 1000) && d2n_partner_waits(&t, k, 1000 + D2N_FRESH_MS - 1) && !d2n_partner_waits(&t, k, 1000 + D2N_FRESH_MS));   /* stale = not waiting */
    CHECK(!d2n_partner_waits(&t, k2, 1000));
    m.waiting = 0;
    d2n_rx(&t, &m, 1500);
    CHECK(!d2n_partner_waits(&t, k, 1500));

    CHECK(d2n_should_join(1, 4, 1, 0) && d2n_should_join(1, 2, 1, 0) && d2n_should_join(1, 3, 1, 0));
    CHECK(!d2n_should_join(0, 4, 1, 0) && !d2n_should_join(1, 4, 0, 0) && !d2n_should_join(1, 4, 1, 1) && !d2n_should_join(1, 1, 1, 0) && !d2n_should_join(1, 5, 1, 0));

    /* two PCs: host (own 0) and guest (own 1); both PCs press at different times, over a line that loses the first word */
    pc_t H, G;
    memset(&H, 0, sizeof H), memset(&G, 0, sizeof G);
    H.own = 0, G.own = 1, H.phase = G.phase = 1;
    unsigned now = 1000;
    int lost_first = 1, opened_h = 0, opened_g = 0;
    for (int step = 0; step < 100; step++, now += 100) {
        if (step == 5) H.w[0] = 1, H.phase = 4;   /* host presses at step 5 */
        if (step == 30) G.w[1] = 1, G.phase = 4;  /* guest presses at step 30 */
        pc_t *p[2] = {&H, &G};
        for (int i = 0; i < 2; i++) {
            pc_t *me = p[i], *oth = p[1 - i];
            d2n_msg out;
            if (d2n_tx_step(&me->net, k, me->w[me->own], 1, 1, now, &out)) {
                if (lost_first) lost_first = 0;      /* the line drops the very first word */
                else d2n_rx(&oth->net, &out, now);
            }
        }
        for (int i = 0; i < 2; i++) {
            pc_t *me = p[i];
            if (d2n_should_join(d2n_partner_waits(&me->net, k, now), me->phase, me->w[me->own], me->w[1 - me->own])) me->w[1 - me->own] = 1, me->net.joins++;
            if (me->w[0] && me->w[1] && me->phase == 4) {
                if (i == 0) opened_h = 1;
                else opened_g = 1;
            }
        }
        if (opened_h && opened_g) break;
    }
    CHECK(opened_h && opened_g);   /* both doors reach both-ready after the repeat healed the lost word */
    CHECK(H.net.joins == 1 && G.net.joins == 1);
    printf(fails ? "FAILED: %d of %d checks\n" : "OK: %d checks, 0 failed\n", fails ? fails : checks, checks);
    return fails != 0;
}
