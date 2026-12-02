/*
 * d2pn1.h - rel029a (issue #3, B-net): the two-person door (uDoor2pBase: the 2-1 cave shutter, gates) over the network. Pure (no Windows, no engine): the wire, the sender's
 * change detection and the receiver's decisions; d2pnet_game.inc runs them, tests/test_d2pn1.c drives them.
 *
 * FACTS (live 2026-12-02, pair run r29p2 + notes/rel029a.md): every PC runs the whole door itself. The own human's A (command callback 0x67AEF0: door+0xF40 = 2) puts HIM into
 * cDoor2pBaseWaitState_PL and the door goes to phase 2 -> 4; the partner is a human unit here (the puppet): the door waits for HIS wait state, which writes the per-slot wait data
 * (door+0xFF0 / 0xFF1) and unlocks the both-ready test (0x637330: both set, the side bytes EQUAL). The puppet never enters it (no pad press is read by a state that is not running), so
 * both PCs wait for ever: each PC's door only ever sees its own human.
 * THE RULE: the PC whose own human waits at a door tells the partner (door key4, waiting 0/1, the wait state's side and flag bytes), repeated every D2N_REPEAT_MS while it waits (a
 * lost word heals); the receiver, when its own human waits at the same door too (phase 2..4, the own slot's wait byte set) and its puppet does not, puts the puppet into the same wait
 * state by the engine's own request (capture.c capture_d2p_join: ChangeState 0x49C950 with the side byte of the door's wait state). Both are then in it on both PCs, both-ready holds
 * on both, and each PC plays the opening with its own door (the stock open state carries both humans on to the next stage). A cancel needs no word: the partner's B is replayed on
 * the puppet's pad and the wait state's own cancel runs.
 */
#ifndef D2PN1_H
#define D2PN1_H

#include <stdint.h>
#include <string.h>

#define D2N_VER 1
#define D2N_LEN 20          /* ver u8, waiting u8, side u8, flag u8, key4 u32 x4 */
#define D2N_MAX 24
#define D2N_REPEAT_MS 1500u /* a waiting human is announced again after this long */
#define D2N_FRESH_MS 4000u  /* a word older than this does not count any more (the partner's PC stopped repeating: it left the wait or the link broke) */

typedef struct { uint8_t waiting, side, flag; uint32_t k4[4]; } d2n_msg;

static inline unsigned d2n_enc(uint8_t *b, const d2n_msg *m)
{
    b[0] = D2N_VER, b[1] = m->waiting ? 1 : 0, b[2] = m->side, b[3] = m->flag;
    memcpy(b + 4, m->k4, 16);
    return D2N_LEN;
}
static inline int d2n_dec(const uint8_t *b, unsigned len, d2n_msg *m)
{
    if (!b || len != D2N_LEN || b[0] != D2N_VER || b[1] > 1) return 0;
    m->waiting = b[1], m->side = b[2], m->flag = b[3];
    memcpy(m->k4, b + 4, 16);
    return 1;
}

typedef struct {
    uint32_t k4[4];
    uint8_t used, sent, sent_valid, pw, pw_side, pw_flag;
    uint32_t sent_t, pw_t;
} d2n_ent;
typedef struct {
    d2n_ent e[D2N_MAX];
    unsigned sent, rx, bad, joins, full;
} d2n_t;

static inline void d2n_reset(d2n_t *t) { memset(t, 0, sizeof *t); }
static inline d2n_ent *d2n_find(d2n_t *t, const uint32_t k4[4], int create)
{
    d2n_ent *fr = 0;
    for (unsigned i = 0; i < D2N_MAX; i++) {
        if (t->e[i].used && !memcmp(t->e[i].k4, k4, 16)) return &t->e[i];
        if (!t->e[i].used && !fr) fr = &t->e[i];
    }
    if (!create) return 0;
    if (!fr) {
        t->full++;
        return 0;
    }
    memset(fr, 0, sizeof *fr);
    fr->used = 1, memcpy(fr->k4, k4, 16);
    return fr;
}

/* the sender: this PC's own human's wait at a door (0 / 1). 1 = send `out` (a change, or a repeat while waiting). The first sight of a door that nobody waits at says nothing. */
static inline int d2n_tx_step(d2n_t *t, const uint32_t k4[4], int waiting, uint8_t side, uint8_t flag, uint32_t now, d2n_msg *out)
{
    d2n_ent *e = d2n_find(t, k4, waiting != 0);
    if (!e) return 0;
    int send = 0;
    if (!e->sent_valid) send = waiting != 0;
    else if ((e->sent != 0) != (waiting != 0)) send = 1;
    else if (waiting && (int32_t)(now - e->sent_t) >= (int32_t)D2N_REPEAT_MS) send = 1;
    if (!send) return 0;
    e->sent = waiting ? 1 : 0, e->sent_valid = 1, e->sent_t = now;
    memset(out, 0, sizeof *out);
    out->waiting = (uint8_t)(waiting ? 1 : 0), out->side = side, out->flag = flag, memcpy(out->k4, k4, 16);
    t->sent++;
    return 1;
}

static inline void d2n_rx(d2n_t *t, const d2n_msg *m, uint32_t now)
{
    d2n_ent *e = d2n_find(t, m->k4, 1);
    t->rx++;
    if (!e) return;
    e->pw = m->waiting, e->pw_side = m->side, e->pw_flag = m->flag, e->pw_t = now;
}

static inline int d2n_partner_waits(d2n_t *t, const uint32_t k4[4], uint32_t now)
{
    d2n_ent *e = d2n_find(t, k4, 0);
    return e && e->pw && (int32_t)(now - e->pw_t) < (int32_t)D2N_FRESH_MS;
}

/* the receiver's decision: join the puppet when the partner waits, this PC's own human waits at the door (phase 2..4) and the puppet does not */
static inline int d2n_should_join(int partner_waits, unsigned phase, int own_waits, int puppet_waits)
{
    return partner_waits && own_waits && !puppet_waits && phase >= 2u && phase <= 4u;
}

#endif
