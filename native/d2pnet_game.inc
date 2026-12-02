/*
 * d2pnet_game.inc - included by world1_game.c after lid1_game.inc: rel029a B-net (d2pn1.h), the two-person door over the network.
 *   both PCs, logic thread, model lock: every 100 ms the uDoor2pBase objects of the list (capture_is_door2p) are read (capture_d2p_info: runner phase, the per-slot wait bytes,
 *   the wait state's side byte, the door's flag byte); this PC's own human's wait (door+0xFF0 + own slot) is announced to the partner (ext CP_W1_D2P, repeated while it lasts);
 *   when the partner waits too and this PC's own human waits at the same door, the partner's puppet is put into the same wait state by the engine's own request
 *   (capture_d2p_join). The door of each PC then sees both wait states and opens by itself.
 * `world set d2p 0|1` (default 1), `world d2p` = status (the doors, who waits, what was sent / received / joined).
 */
#include "d2pn1.h"

static volatile int f_d2p = 1;
static d2n_t D2N;
static uint32_t d2n_last_ms;
static struct { unsigned passes, doors, joins, join_refused, lines; } D2S;

static void d2pn_pass(uint32_t now)
{
    if (!f_d2p || (int32_t)(now - d2n_last_ms) < 100) return;
    d2n_last_ms = now;
    uint32_t sa = sarrange();
    if (!sa) return;
    D2S.passes++;
    unsigned n = wh_list_count(&MEM, sa, WH_LIST_OBJECTS), doors = 0;
    for (unsigned i = 0; i < n; i++) {
        wh_entry e;
        if (!wh_list_at(&MEM, sa, WH_LIST_OBJECTS, i, &e) || !e.unit || !capture_is_door2p(e.unit)) continue;
        unsigned ph = 0, side = 0, flag = 0;
        int w[2] = {0, 0};
        if (!capture_d2p_info(e.unit, &ph, &w[0], &w[1], &side, &flag)) continue;
        doors++;
        int own = (int)g_own, own_waits = w[own], puppet_waits = w[1 - own];
        d2n_msg m;
        if (d2n_tx_step(&D2N, e.k, own_waits, (uint8_t)side, (uint8_t)flag, now, &m)) {
            uint8_t buf[D2N_LEN];
            d2n_enc(buf, &m);
            int ok = w1_send_ext(&N.w, CP_W1_D2P, buf, D2N_LEN);
            if (D2S.lines++ < 200)
                wlog("d2p: door %08x key %08x/%08x/%u/%u phase %u: this PC's own human %s (side %u, flag %u): %s to the partner (#%u)", (unsigned)e.unit, (unsigned)e.k[0], (unsigned)e.k[1],
                     (unsigned)e.k[2], (unsigned)e.k[3], ph, m.waiting ? "waits" : "does not wait any more", side, flag, ok ? "told" : "NOT told", D2N.sent);
        }
        if (d2n_should_join(d2n_partner_waits(&D2N, e.k, now), ph, own_waits, puppet_waits)) {
            int ok = capture_d2p_join(e.unit, 1 - own);
            if (ok) D2N.joins++, D2S.joins++;
            else D2S.join_refused++;
            if (D2S.lines++ < 200)
                wlog("d2p: door %08x phase %u: the partner waits at his PC's door and this PC's own human waits too: the puppet (slot %d) %s the wait state", (unsigned)e.unit, ph, 1 - own,
                     ok ? "is put into" : "could not be put into");
        }
    }
    D2S.doors = doors;
}

/* a word of the partner (op_ext, the logic thread of the same frame) */
static void d2pn_rx(const uint8_t *b, unsigned len)
{
    d2n_msg m;
    if (!d2n_dec(b, len, &m)) {
        D2N.bad++;
        return;
    }
    if (!f_d2p) return;
    d2n_rx(&D2N, &m, cs_now(bound_cs));
    if (D2S.lines++ < 200)
        wlog("d2p: the partner %s at door %08x/%08x/%u/%u (side %u, flag %u)", m.waiting ? "waits" : "does not wait any more", (unsigned)m.k4[0], (unsigned)m.k4[1], (unsigned)m.k4[2], (unsigned)m.k4[3],
             (unsigned)m.side, (unsigned)m.flag);
}

static void d2pn_reset(void) { d2n_reset(&D2N); }

static void d2pn_status(char *out, int size)
{
    int o = snprintf(out, (size_t)size, "world d2p (d2pn1.h, two-person doors): d2p %d | passes %u, doors now %u | sent %u, received %u (bad %u), joins %u (refused %u, model %u)", f_d2p, D2S.passes, D2S.doors, D2N.sent, D2N.rx,
                     D2N.bad, D2S.joins, D2S.join_refused, D2N.joins);
    uint32_t sa = sarrange();
    unsigned n = sa ? wh_list_count(&MEM, sa, WH_LIST_OBJECTS) : 0, shown = 0;
    for (unsigned i = 0; i < n && o > 0 && o < size - 220 && shown < 8; i++) {
        wh_entry e;
        if (!wh_list_at(&MEM, sa, WH_LIST_OBJECTS, i, &e) || !e.unit || !capture_is_door2p(e.unit)) continue;
        unsigned ph = 0, side = 0, flag = 0;
        int w[2] = {0, 0};
        if (!capture_d2p_info(e.unit, &ph, &w[0], &w[1], &side, &flag)) continue;
        o += snprintf(out + o, (size_t)(size - o), "\n  door %08x key %08x/%08x/%u/%u phase %u waits %d %d side %u flag %u partner waits %d", (unsigned)e.unit, (unsigned)e.k[0], (unsigned)e.k[1], (unsigned)e.k[2],
                      (unsigned)e.k[3], ph, w[0], w[1], side, flag, d2n_partner_waits(&D2N, e.k, cs_now(bound_cs)));
        shown++;
    }
}
