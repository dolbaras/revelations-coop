/* Offline tests of the puppet logic (native/puppet1.c): sender dedup / redundancy, receiver order / loss / duplicates / reorder / jitter, dead-man, holds, epochs,
 * sequence wrap, position correction, STATE fill. No game, no session, no network: a simulated link with a virtual clock. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../native/puppet1.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static unsigned rng_s = 12345;
static unsigned rnd(void) { rng_s = rng_s * 1664525u + 1013904223u; return rng_s >> 8; }
static int chance(int percent) { return (int)(rnd() % 100) < percent; }

/* ---- sink: records every push ---- */
typedef struct {
    int n;
    cp_pad_rec rec[20000];
    uint32_t seq[20000];
    int bad_order;     /* output counter not strictly rising */
    uint32_t last_seq;
} Sink;
static int sink_push(void *u, const cp_pad_rec *r, uint32_t seq, uint32_t ts)
{
    Sink *s = u;
    (void)ts;
    if (s->n && (int32_t)(seq - s->last_seq) <= 0) s->bad_order++;
    s->last_seq = seq;
    if (s->n < 20000) s->rec[s->n] = *r, s->seq[s->n] = seq, s->n++;
    return 1;
}
static int is_neutral(const cp_pad_rec *r) { cp_pad_rec z; memset(&z, 0, sizeof z); return !memcmp(r, &z, sizeof z); }

/* ---- fake unit ---- */
typedef struct { float pos[3], yaw; int exists, tps; float last_tp[3]; } Unit;
static int u_get(void *u, float pos[3], float *yaw) { Unit *x = u; if (!x->exists) return 0; memcpy(pos, x->pos, 12); *yaw = x->yaw; return 1; }
static int u_tp(void *u, const float pos[3], float yaw) { Unit *x = u; memcpy(x->pos, pos, 12); memcpy(x->last_tp, pos, 12); x->yaw = yaw; x->tps++; return 1; }

/* ---- simulated link ---- */
typedef struct { uint32_t due; cp_pad pkt; } Flight;
typedef struct { Flight f[512]; int n; } Link;
static void link_send(Link *l, uint32_t now, const cp_pad *p, int loss, int dup, int reorder, int base, int jitter)
{
    if (chance(loss)) return;
    int copies = 1 + (chance(dup) ? 1 : 0);
    for (int c = 0; c < copies; c++) {
        if (l->n >= 512) return;
        int d = base + (jitter ? (int)(rnd() % (unsigned)(jitter + 1)) : 0);
        if (chance(reorder)) d += 40 + (int)(rnd() % 60);
        l->f[l->n].due = now + (uint32_t)d, l->f[l->n].pkt = *p, l->n++;
    }
}
static void link_deliver(Link *l, uint32_t now, p1_rx *rx, unsigned epoch)
{
    for (int i = 0; i < l->n;) {
        if ((int32_t)(now - l->f[i].due) >= 0) {
            p1_rx_packet(rx, now, &l->f[i].pkt, epoch);
            l->f[i] = l->f[--l->n];
        } else
            i++;
    }
}

/* a pad whose every numbered record is unique: lx carries a counter (above the dedup tolerance) */
static void make_pad(cp_pad_rec *r, int counter, uint32_t t)
{
    memset(r, 0, sizeof *r);
    r->lx = (int16_t)(1000 + counter * 2);
    r->ly = (int16_t)((t / 700) % 2 ? 20000 : -20000);
    r->buttons = (uint16_t)(((t / 300) % 2) ? 0x1000 : 0);
    r->rt = (uint8_t)(((t / 500) % 3) * 100);
}

static void test_sender(void)
{
    printf("-- sender: dedup, rate limit, redundancy, keepalive, flags, restart\n");
    p1_tx t;
    p1_tx_cfg c;
    p1_tx_defaults(&c);
    p1_tx_init(&t, &c);
    cp_pad out;
    cp_pad_rec idle, a;
    memset(&idle, 0, sizeof idle);
    a = idle;
    CHECK(c.redundancy == 3 && c.keepalive_ms == 50 && c.min_interval_ms == 15 && c.stick_eps == 192);
    CHECK(p1_tx_step(&t, 0, &idle, 0, &out) && out.count == 1 && out.seq == 1);
    CHECK(!p1_tx_step(&t, 16, &idle, 0, &out) && !p1_tx_step(&t, 33, &idle, 0, &out));   /* idle: nothing until the keepalive */
    CHECK(p1_tx_step(&t, 50, &idle, 0, &out) && out.seq == 1 && out.count == 1 && t.keepalives == 1);   /* keepalive repeats seq 1 */
    CHECK(!p1_tx_step(&t, 60, &idle, 0, &out));
    a.buttons = 0x1000;
    CHECK(p1_tx_step(&t, 66, &a, 0, &out) && out.seq == 2 && out.count == 2 && out.rec[0].buttons == 0x1000 && out.rec[1].buttons == 0 && out.dt[1] == 66);
    a.buttons = 0;
    CHECK(!p1_tx_step(&t, 70, &a, 0, &out) || out.seq == 2);   /* a change inside 15 ms of the last numbered record waits (or the keepalive) */
    CHECK(p1_tx_step(&t, 82, &a, 0, &out) && out.seq == 3 && out.count == 3 && out.rec[0].buttons == 0 && out.rec[1].buttons == 0x1000);
    /* sticks: a small wobble is the same record, a return to rest is not */
    cp_pad_rec s = a;
    s.lx = 20000;
    CHECK(p1_tx_step(&t, 100, &s, 0, &out) && out.seq == 4);
    s.lx = 20100;
    CHECK(!p1_tx_step(&t, 120, &s, 0, &out));
    s.lx = 20300;   /* 300 from the numbered 20000: over the tolerance */
    CHECK(p1_tx_step(&t, 140, &s, 0, &out) && out.seq == 5);
    s.lx = 0;
    CHECK(p1_tx_step(&t, 160, &s, 0, &out) && out.seq == 6 && out.rec[0].lx == 0);
    s.lx = 100;   /* from rest: leaving zero is always a change */
    CHECK(p1_tx_step(&t, 180, &s, 0, &out) && out.seq == 7);
    /* a hold flag change goes out at once and keeps the seq */
    CHECK(p1_tx_step(&t, 181, &s, CP_SF_PAUSED, &out) && out.seq == 7 && (out.flags & CP_SF_PAUSED));
    CHECK(!p1_tx_step(&t, 182, &s, CP_SF_PAUSED, &out));
    /* a button edge wins over the rate limit only after the interval */
    cp_pad_rec b = s;
    b.buttons = 4;
    CHECK(!p1_tx_step(&t, 190, &b, CP_SF_PAUSED, &out) || out.seq == 7);
    CHECK(p1_tx_step(&t, 200, &b, CP_SF_PAUSED, &out) && out.seq == 8);
    /* wrap of the 16-bit sequence */
    t.seq = 65535;
    b.buttons = 8;
    CHECK(p1_tx_step(&t, 300, &b, 0, &out) && out.seq == 0);
    /* redundancy 1 */
    p1_tx t2;
    c.redundancy = 1;
    p1_tx_init(&t2, &c);
    p1_tx_step(&t2, 0, &idle, 0, &out);
    CHECK(p1_tx_step(&t2, 20, &b, 0, &out) && out.count == 1);
    c.redundancy = 9;
    p1_tx_init(&t2, &c);
    CHECK(t2.cfg.redundancy == CP_PAD_MAX_REC);
    /* restart */
    p1_tx_restart(&t);
    CHECK(p1_tx_step(&t, 400, &b, 0, &out) && out.seq == 1 && out.count == 1);
    /* the packet fits the wire */
    cp_msg m;
    uint8_t buf[CP_MAX_PACKET];
    m.type = CP_PAD, m.u.pad = out;
    CHECK(cp_encode(&m, buf, sizeof buf) > 0);
}

/* fix024 (report #1, variant A): keyboard / mouse senders send WORLD-frame records; the receiver turns them into the puppet's stick against its own camera */
static float g_cam_yaw; static int g_have_cam;
static int cam_yaw_cb(void *u, float *yaw) { (void)u; if (!g_have_cam) return 0; *yaw = g_cam_yaw; return 1; }
static void test_world_frame(void)
{
    /* conversion: round trips at many yaws and directions; the length is kept */
    for (int a = -180; a <= 180; a += 15)
        for (int d = 0; d < 360; d += 30) {
            float yaw = (float)a * 3.14159265f / 180.0f;
            int lx = (int)lrintf(20000.0f * sinf((float)d * 3.14159265f / 180.0f)), ly = (int)lrintf(20000.0f * cosf((float)d * 3.14159265f / 180.0f));
            float wx, wz;
            int16_t bx, by;
            p1_world_from_stick(lx, ly, yaw, &wx, &wz);
            CHECK(fabsf(sqrtf(wx * wx + wz * wz) - 20000.0f) < 2.0f);
            p1_stick_from_world(wx, wz, yaw, &bx, &by);
            CHECK(abs(bx - lx) <= 1 && abs(by - ly) <= 1);
        }
    /* stick up = the camera's forward: yaw 0 looks along +z, yaw 90 deg along +x */
    float wx, wz;
    p1_world_from_stick(0, 30000, 0.0f, &wx, &wz);
    CHECK(fabsf(wx) < 1.0f && fabsf(wz - 30000.0f) < 1.0f);
    p1_world_from_stick(0, 30000, 1.5707963f, &wx, &wz);
    CHECK(fabsf(wx - 30000.0f) < 1.0f && fabsf(wz) < 1.0f);
    /* the same world move seen by a receiver camera turned by 90 deg: the stick turns the other way */
    int16_t lx, ly;
    p1_stick_from_world(0.0f, 30000.0f, 1.5707963f, &lx, &ly);
    CHECK(ly == 0 && abs(lx) == 30000);
    p1_stick_from_world(1e6f, 0.0f, 0.0f, &lx, &ly);   /* clamped to the stick's range */
    CHECK(abs(lx) <= 32767 && abs(ly) <= 32767 && (abs(lx) >= 32766 || abs(ly) >= 32766));

    /* the wire: a pad-frame packet is byte for byte protocol 3 (no frame byte); a world-frame one has one byte more and decodes back */
    p1_tx t;
    p1_tx_init(&t, NULL);
    cp_pad out;
    cp_pad_rec r;
    memset(&r, 0, sizeof r);
    r.lx = 1234, r.ly = -2345, r.buttons = 0x1000;
    CHECK(p1_tx_step(&t, 0, &r, 0, &out) && out.frame == CP_PAD_FRAME_PAD);
    cp_msg m, d;
    uint8_t buf[CP_MAX_PACKET];
    m.type = CP_PAD, m.u.pad = out;
    size_t n0 = cp_encode(&m, buf, sizeof buf);
    CHECK(n0 == 12 + 1 + 2 + 2 + 2);   /* type pid epoch flags seq t count | mask buttons lx ly */
    CHECK(cp_decode(buf, n0, &d) && d.type == CP_PAD && d.u.pad.frame == CP_PAD_FRAME_PAD && d.u.pad.rec[0].lx == 1234);
    p1_tx_set_frame(&t, CP_PAD_FRAME_WORLD);
    CHECK(t.n == 0);
    r.lx = 21000, r.ly = 7000;
    CHECK(p1_tx_step(&t, 5, &r, 0, &out) && out.frame == CP_PAD_FRAME_WORLD && out.count == 1);
    m.u.pad = out;
    size_t n1 = cp_encode(&m, buf, sizeof buf);
    CHECK(n1 == n0 + 1);
    CHECK(cp_decode(buf, n1, &d) && d.u.pad.frame == CP_PAD_FRAME_WORLD && d.u.pad.rec[0].lx == 21000 && d.u.pad.rec[0].ly == 7000);
    p1_tx_set_frame(&t, CP_PAD_FRAME_WORLD);   /* the same frame again: the history stays */
    CHECK(t.n == 1);

    /* the receiver: world records become the stick for the puppet's camera; no camera = no move (buttons kept) */
    static Sink sk;
    memset(&sk, 0, sizeof sk);
    p1_sink sink = {sink_push, &sk, cam_yaw_cb};
    p1_rx rx;
    p1_rx_init(&rx, NULL, sink);
    g_have_cam = 1, g_cam_yaw = 1.5707963f;   /* the puppet's camera looks along +x */
    cp_pad pk;
    memset(&pk, 0, sizeof pk);
    pk.epoch = 1, pk.seq = 1, pk.t_ms = 100, pk.count = 1, pk.frame = CP_PAD_FRAME_WORLD;
    pk.rec[0].lx = 30000, pk.rec[0].ly = 0, pk.rec[0].buttons = 0x0200, pk.rec[0].rt = 255, pk.rec[0].rx = 999;   /* the sender moves along world +x, fires */
    p1_rx_packet(&rx, 100, &pk, 1);
    p1_rx_tick(&rx, 101, 1, 0);
    CHECK(sk.n >= 1);
    cp_pad_rec *o = &sk.rec[sk.n - 1];
    CHECK(o->ly == 30000 && o->lx == 0 && o->rx == 0 && o->ry == 0 && o->buttons == 0x0200 && o->rt == 255);   /* along the camera's forward */
    CHECK(rx.st.world_recs >= 1 && rx.st.world_nocam == 0);
    g_have_cam = 0;
    pk.seq = 2, pk.t_ms = 120;
    p1_rx_packet(&rx, 120, &pk, 1);
    p1_rx_tick(&rx, 121, 1, 0);
    o = &sk.rec[sk.n - 1];
    CHECK(o->lx == 0 && o->ly == 0 && o->buttons == 0x0200 && rx.st.world_nocam >= 1);
    /* a gamepad sender's records pass unchanged (the frame byte absent) */
    g_have_cam = 1;
    pk.seq = 3, pk.t_ms = 140, pk.frame = CP_PAD_FRAME_PAD, pk.rec[0].rx = 999;
    p1_rx_packet(&rx, 140, &pk, 1);
    p1_rx_tick(&rx, 141, 1, 0);
    o = &sk.rec[sk.n - 1];
    CHECK(o->lx == 30000 && o->ly == 0 && o->rx == 999);
    /* 0.3.0: the sender's vertical aim rides along in a world-frame record */
    pk.seq = 4, pk.t_ms = 160, pk.frame = CP_PAD_FRAME_WORLD, pk.rec[0].rx = 0, pk.rec[0].ry = 18500;
    p1_rx_packet(&rx, 160, &pk, 1);
    p1_rx_tick(&rx, 161, 1, 0);
    o = &sk.rec[sk.n - 1];
    CHECK(o->ry == 18500 && o->rx == 0);

    /* the frame learner: a puppet whose stick is read in a frame 132 deg off the seed converges, walking with the commands (f24kbm2) */
    {
        float truth = -2.3038f, est = 0.0f;   /* -132 deg; the seed = a camera yaw of 0 */
        int ok_after = -1;
        for (int step = 0; step < 400; step++) {
            float a = (float)(step % 7) * 0.9f;                 /* the guest's world direction changes now and then */
            float wx = 30000.0f * sinf(a), wz = 30000.0f * cosf(a);
            int16_t lx, ly;
            p1_stick_from_world(wx, wz, est, &lx, &ly);        /* the receiver's stick with the current estimate */
            float px, pz;
            p1_world_from_stick(lx, ly, truth, &px, &pz);     /* the engine reads that stick in the true frame */
            float n = sqrtf(px * px + pz * pz);
            est = p1_frame_update(est, wx, wz, px / n * 2.0f, pz / n * 2.0f, 0.08f, 1.0f);
            float e = est - truth;
            while (e > 3.14159265f) e -= 6.2831853f;
            while (e < -3.14159265f) e += 6.2831853f;
            if (ok_after < 0 && fabsf(e) < 0.05f) ok_after = step;
        }
        float e = est - truth;
        while (e > 3.14159265f) e -= 6.2831853f;
        while (e < -3.14159265f) e += 6.2831853f;
        CHECK(fabsf(e) < 0.02f);
        CHECK(ok_after >= 0 && ok_after < 120);   /* within ~2 s of walking at 60 passes / s */
        /* no walk, no command, a tiny step: unchanged */
        CHECK(p1_frame_update(0.7f, 0, 0, 2, 0, 0.08f, 1.0f) == 0.7f);
        CHECK(p1_frame_update(0.7f, 100, 0, 0.2f, 0, 0.08f, 1.0f) == 0.7f);
        /* the world record is remembered for the learner */
        CHECK(rx.last_wx == 30000.0f && rx.last_wz == 0.0f);
    }
}

/* The main simulation. */
typedef struct {
    int loss, dup, reorder, base, jitter, seconds;
    int sent_recs, got_recs, order_bad, lost_edges, edges;
    double min_deliver;
} Prof;

static void run_profile(const char *name, int loss, int dup, int reorder, int base, int jitter, double min_deliver)
{
    printf("-- link %s: loss %d%% dup %d%% reorder %d%% delay %d+%d ms\n", name, loss, dup, reorder, base, jitter);
    rng_s = 777 + (unsigned)loss;
    p1_tx tx;
    p1_tx_cfg tc;
    p1_tx_defaults(&tc);
    tc.stick_eps = 0;   /* every frame is a new record: the loss accounting below is then meaningful */
    p1_tx_init(&tx, &tc);
    Sink sink;
    memset(&sink, 0, sizeof sink);
    p1_sink sk = {sink_push, &sink};
    p1_rx rx;
    p1_rx_init(&rx, NULL, sk);
    Link link;
    memset(&link, 0, sizeof link);
    unsigned epoch = 1;
    int counter = 0;
    cp_pad_rec cur;
    uint32_t sent_marks = 0;
    uint32_t now = 1000;
    int unneutral_stall = 0;
    for (uint32_t t = 0; t < 40000; t++, now++) {
        if (t % 16 == 0) {
            counter++;
            make_pad(&cur, counter, t);
            cp_pad p;
            int before = (int)tx.records;
            if (p1_tx_step(&tx, now, &cur, 0, &p)) {
                p.epoch = (uint8_t)epoch;
                link_send(&link, now, &p, loss, dup, reorder, base, jitter);
                if ((int)tx.records > before) sent_marks++;
            }
        }
        link_deliver(&link, now, &rx, epoch);
        if (t % 16 == 8) p1_rx_tick(&rx, now, epoch, 0);
        if (rx.link == P1_LINK_STALLED || rx.mode == P1_MODE_NEUTRAL) unneutral_stall++;
    }
    /* every pushed record is non-decreasing in its counter (lx), the output counter strictly rises */
    int dec = 0, nonneutral = 0, last_lx = -1;
    for (int i = 0; i < sink.n; i++) {
        if (is_neutral(&sink.rec[i])) continue;
        nonneutral++;
        if (sink.rec[i].lx < last_lx) dec++;
        last_lx = sink.rec[i].lx;
    }
    double deliver = (double)rx.st.records / (double)tx.records;
    printf("   sent records %u, received %u (%.1f %%), pushed %d, repeats %u late %u lost %u, stalled frames %d, latency +%.0f max +%u\n", tx.records, rx.st.records, deliver * 100.0, sink.n, rx.st.keepalive_or_dup,
           rx.st.late, rx.st.lost, unneutral_stall, (double)rx.lat_ewma, rx.lat_max);
    CHECK(sink.bad_order == 0);
    CHECK(dec == 0);   /* in order: an old record never overwrites a newer one */
    CHECK(deliver >= min_deliver);
    CHECK(deliver <= 1.0001);   /* each record applied at most once: duplicates do not count twice */
    CHECK(rx.st.records + rx.st.lost >= tx.records - 12 && rx.st.records + rx.st.lost <= tx.records + 4);   /* lost + received accounts for the sent ones */
    CHECK(rx.st.pushed == (uint32_t)sink.n && rx.st.rejected == 0);
    CHECK(nonneutral > 0);
    if (loss == 0) CHECK(rx.st.stalls == 0 && rx.st.losts == 0);
    (void)sent_marks;
}

static void test_deadman_and_holds(void)
{
    printf("-- dead-man, stall, holds (pause, loading, dead, cutscene), epoch, wrap\n");
    p1_tx tx;
    p1_tx_init(&tx, NULL);
    Sink sink;
    memset(&sink, 0, sizeof sink);
    p1_sink sk = {sink_push, &sink};
    p1_rx rx;
    p1_rx_init(&rx, NULL, sk);
    uint32_t now = 5000;
    unsigned epoch = 3;
    cp_pad_rec cur;
    memset(&cur, 0, sizeof cur);
    cur.lx = 20000;
    cur.buttons = 0x2000;
    uint16_t flags = 0;
    cp_pad p;
    int n_before;
    /* idle link: nothing pushed, no neutral spam */
    for (int i = 0; i < 20; i++, now += 16) p1_rx_tick(&rx, now, epoch, 0);
    CHECK(sink.n == 0 && rx.link == P1_LINK_IDLE);
    /* live for 2 s */
    int c = 0;
    for (int i = 0; i < 125; i++, now += 16) {
        cur.rx = (int16_t)(1000 + 400 * (c++ % 40));
        if (p1_tx_step(&tx, now, &cur, flags, &p)) p.epoch = (uint8_t)epoch, p1_rx_packet(&rx, now, &p, epoch);
        p1_rx_tick(&rx, now, epoch, 0);
    }
    CHECK(rx.link == P1_LINK_LIVE && rx.mode == P1_MODE_RUN && rx.st.stalls == 0);
    CHECK(sink.n > 20 && !is_neutral(&sink.rec[sink.n - 1]) && sink.rec[sink.n - 1].buttons == 0x2000);
    /* a held stick (an unchanged pad): the sender only repeats its newest record, the sink still gets it again every keepalive (the capture module's own timeout must not zero it) */
    n_before = sink.n;
    for (int i = 0; i < 60; i++, now += 16) {
        if (p1_tx_step(&tx, now, &cur, flags, &p)) p.epoch = (uint8_t)epoch, p1_rx_packet(&rx, now, &p, epoch);
        p1_rx_tick(&rx, now, epoch, 0);
    }
    CHECK(sink.n - n_before >= 15 && sink.n - n_before <= 22);   /* ~ one per 50 ms over 960 ms */
    for (int i = n_before; i < sink.n; i++) CHECK(!memcmp(&sink.rec[i], &sink.rec[n_before], sizeof sink.rec[i]) && !is_neutral(&sink.rec[i]));
    /* the cable is pulled: after 400 ms a neutral record, then every 500 ms; after 10 s LOST */
    n_before = sink.n;
    uint32_t cut = now;
    int saw_neutral_at = -1;
    while (now - cut < 9500) {
        now += 16;
        p1_rx_tick(&rx, now, epoch, 0);
        if (saw_neutral_at < 0 && sink.n > n_before) saw_neutral_at = (int)(now - cut);
    }
    CHECK(saw_neutral_at >= 400 && saw_neutral_at <= 450);
    CHECK(rx.link == P1_LINK_STALLED && rx.mode == P1_MODE_NEUTRAL && is_neutral(&sink.rec[sink.n - 1]));
    CHECK(sink.n - n_before >= 17 && sink.n - n_before <= 21);   /* about one neutral per 500 ms over 9.5 s: repeated, not every frame */
    while (now - cut < 10600) now += 16, p1_rx_tick(&rx, now, epoch, 0);
    CHECK(rx.link == P1_LINK_LOST && rx.st.losts == 1);
    /* return: the buttons come back and one teleport is due (resume) */
    rx.need_tp = 0;
    cur.buttons = 0x4000;
    CHECK(p1_tx_step(&tx, now, &cur, flags, &p));
    p.epoch = (uint8_t)epoch, p1_rx_packet(&rx, now, &p, epoch);
    p1_rx_tick(&rx, now, epoch, 0);
    CHECK(rx.link == P1_LINK_LIVE && rx.mode == P1_MODE_RUN && rx.need_tp && rx.st.resumes == 1);
    CHECK(sink.rec[sink.n - 1].buttons == 0x4000);
    /* pause of the sender: neutral at once, held records are dropped, no dead-man, return = the newest record + teleport */
    flags = CP_SF_PAUSED;
    now += 16;
    cur.buttons = 0x1000;
    p1_tx_step(&tx, now, &cur, flags, &p);
    p.epoch = (uint8_t)epoch, p1_rx_packet(&rx, now, &p, epoch);
    p1_rx_tick(&rx, now, epoch, 0);
    CHECK(rx.mode == P1_MODE_NEUTRAL && is_neutral(&sink.rec[sink.n - 1]));
    n_before = sink.n;
    uint32_t stalls0 = rx.st.stalls;
    for (int i = 0; i < 400; i++, now += 16) {   /* 6.4 s paused with keepalives */
        cur.lx = (int16_t)(2000 + 300 * (i % 30));   /* the sender's stick moves while it is paused (menu cursor): must not move the puppet */
        if (p1_tx_step(&tx, now, &cur, flags, &p)) p.epoch = (uint8_t)epoch, p1_rx_packet(&rx, now, &p, epoch);
        p1_rx_tick(&rx, now, epoch, 0);
    }
    CHECK(rx.link == P1_LINK_LIVE && rx.mode == P1_MODE_NEUTRAL && rx.st.stalls == stalls0);
    for (int i = n_before; i < sink.n; i++) CHECK(is_neutral(&sink.rec[i]));
    CHECK(sink.n - n_before <= 14);
    CHECK(rx.st.held_dropped > 0);
    rx.need_tp = 0;
    flags = 0;
    cur.buttons = 0x0100;
    now += 16;
    p1_tx_step(&tx, now, &cur, flags, &p);
    p.epoch = (uint8_t)epoch, p1_rx_packet(&rx, now, &p, epoch);
    p1_rx_tick(&rx, now, epoch, 0);
    CHECK(rx.mode == P1_MODE_RUN && rx.need_tp && sink.rec[sink.n - 1].buttons == 0x0100);
    /* this PC loads (local flag): neutral, and back */
    p1_rx_tick(&rx, now + 16, epoch, CP_SF_LOADING);
    CHECK(rx.mode == P1_MODE_NEUTRAL && is_neutral(&sink.rec[sink.n - 1]));
    now += 32;
    p1_tx_step(&tx, now, &cur, flags, &p);
    p.epoch = (uint8_t)epoch, p1_rx_packet(&rx, now, &p, epoch);
    p1_rx_tick(&rx, now, epoch, 0);
    CHECK(rx.mode == P1_MODE_RUN);
    /* dead sender: neutral while the flag lasts */
    flags = CP_SF_DEAD;
    now += 16;
    p1_tx_step(&tx, now, &cur, flags, &p);
    p.epoch = (uint8_t)epoch, p1_rx_packet(&rx, now, &p, epoch);
    p1_rx_tick(&rx, now, epoch, 0);
    CHECK(rx.mode == P1_MODE_NEUTRAL && (rx.hold_flags & CP_SF_DEAD));
    /* cutscene: silent (one neutral on entry, nothing afterwards) */
    flags = CP_SF_CUTSCENE;
    now += 16;
    p1_tx_step(&tx, now, &cur, flags, &p);
    p.epoch = (uint8_t)epoch, p1_rx_packet(&rx, now, &p, epoch);
    p1_rx_tick(&rx, now, epoch, 0);
    CHECK(rx.mode == P1_MODE_SILENT && is_neutral(&sink.rec[sink.n - 1]));
    n_before = sink.n;
    for (int i = 0; i < 300; i++, now += 16) {
        if (p1_tx_step(&tx, now, &cur, flags, &p)) p.epoch = (uint8_t)epoch, p1_rx_packet(&rx, now, &p, epoch);
        p1_rx_tick(&rx, now, epoch, 0);
    }
    CHECK(sink.n == n_before && rx.mode == P1_MODE_SILENT);
    flags = 0;
    rx.need_tp = 0;
    now += 16;
    p1_tx_step(&tx, now, &cur, flags, &p);
    p.epoch = (uint8_t)epoch, p1_rx_packet(&rx, now, &p, epoch);
    p1_rx_tick(&rx, now, epoch, 0);
    CHECK(rx.mode == P1_MODE_RUN && rx.need_tp);

    /* epochs: a packet of another level instance is dropped, a new epoch restarts the sequence */
    uint32_t wrong = rx.st.wrong_epoch;
    cp_pad old = p;
    old.epoch = 2;
    p1_rx_packet(&rx, now, &old, epoch);
    CHECK(rx.st.wrong_epoch == wrong + 1);
    epoch = 4;
    p1_tx_restart(&tx);
    now += 16;
    cur.buttons = 0x0001;
    CHECK(p1_tx_step(&tx, now, &cur, 0, &p) && p.seq == 1);
    p.epoch = 4;
    n_before = sink.n;
    p.epoch = (uint8_t)epoch, p1_rx_packet(&rx, now, &p, epoch);
    p1_rx_tick(&rx, now, epoch, 0);
    CHECK(sink.n > n_before && sink.rec[sink.n - 1].buttons == 0x0001 && rx.need_tp);
    /* a packet from the new epoch arrives before our own epoch changed: dropped, not applied to the old one */
    CHECK(sink.bad_order == 0);
}

/* rel037: a second co-op session in the same game run starts at epoch 1 again and the sender numbers its pad records from 0 again: the receiver must take them (lab 2026-12-23: all of them were counted late) */
static void test_new_numbering(void)
{
    printf("-- the sender's numbering starts again in the same epoch number\n");
    p1_tx tx;
    p1_tx_init(&tx, NULL);
    Sink sink;
    memset(&sink, 0, sizeof sink);
    p1_sink sk = {sink_push, &sink};
    p1_rx rx;
    p1_rx_init(&rx, NULL, sk);
    cp_pad_rec cur;
    cp_pad p;
    uint32_t now = 100;
    for (int i = 0; i < 2000; i++, now += 16) {
        make_pad(&cur, i, now);
        if (p1_tx_step(&tx, now, &cur, 0, &p)) p.epoch = 1, p1_rx_packet(&rx, now, &p, 1);
        p1_rx_tick(&rx, now, 1, 0);
    }
    uint32_t rec0 = rx.st.records;
    CHECK(rec0 > 100);
    /* the other side left and came back: a fresh sender; this receiver was not told */
    p1_tx_restart(&tx);
    now += 5000;
    for (int i = 0; i < 300; i++, now += 16) {
        make_pad(&cur, i, now);
        if (p1_tx_step(&tx, now, &cur, 0, &p)) p.epoch = 1, p1_rx_packet(&rx, now, &p, 1);
        p1_rx_tick(&rx, now, 1, 0);
    }
    CHECK(rx.st.records > rec0 + 20);   /* the old receiver: not one */
    /* this side was told (the roles were bound again): the first packet is taken at once */
    rec0 = rx.st.records;
    p1_tx_restart(&tx);
    p1_rx_restart(&rx);
    now += 16;
    memset(&cur, 0, sizeof cur), cur.buttons = 0x1000;
    CHECK(p1_tx_step(&tx, now, &cur, 0, &p));
    p.epoch = 1, p1_rx_packet(&rx, now, &p, 1);
    p1_rx_tick(&rx, now, 1, 0);
    CHECK(rx.st.records == rec0 + 1 && sink.rec[sink.n - 1].buttons == 0x1000 && rx.need_tp);
    /* an old packet that only arrives late (reordering) is still dropped */
    cp_pad old = p;
    for (int i = 0; i < 40; i++, now += 16) {
        make_pad(&cur, i, now);
        if (p1_tx_step(&tx, now, &cur, 0, &p)) p.epoch = 1, p1_rx_packet(&rx, now, &p, 1);
    }
    uint32_t late0 = rx.st.late, rec1 = rx.st.records;
    p1_rx_packet(&rx, now, &old, 1);
    CHECK(rx.st.late == late0 + 1 && rx.st.records == rec1);
    now += 3000;   /* even after seconds without a new record: an old packet carries an old sender time */
    p1_rx_packet(&rx, now, &old, 1);
    CHECK(rx.st.late == late0 + 2 && rx.st.records == rec1);
}

static void test_wrap(void)
{
    printf("-- sequence wrap over 65535 with losses\n");
    rng_s = 99;
    p1_tx tx;
    p1_tx_init(&tx, NULL);
    tx.seq = 65500;
    Sink sink;
    memset(&sink, 0, sizeof sink);
    p1_sink sk = {sink_push, &sink};
    p1_rx rx;
    p1_rx_init(&rx, NULL, sk);
    cp_pad_rec cur;
    cp_pad p;
    uint32_t now = 100;
    int order_bad = 0, last = -1;
    for (int i = 0; i < 400; i++, now += 16) {
        memset(&cur, 0, sizeof cur);
        cur.lx = (int16_t)(1000 + i * 3), cur.buttons = (uint16_t)(i & 1 ? 0x10 : 0);
        if (p1_tx_step(&tx, now, &cur, 0, &p) && !chance(30)) p1_rx_packet(&rx, now, &p, 0);
        p1_rx_tick(&rx, now, 0, 0);
    }
    for (int i = 0; i < sink.n; i++) {
        if (is_neutral(&sink.rec[i])) continue;
        if (sink.rec[i].lx < last) order_bad++;
        last = sink.rec[i].lx;
    }
    CHECK(tx.seq < 1000 && order_bad == 0 && rx.st.records > 250);   /* passed 65535 -> small numbers */
}

/* rel037: the whole correction on a model of the two machines. The sender walks legs with stops; his position goes out every 50 ms and is shown 100 ms late with 8 ms of link; the pad record goes out on
 * change. The puppet replays the pad (speed and heading a little off, as in the game). Stock: the error is left inside the soft band. Smooth: measured at matched times and closed. */
typedef struct { float x, z; p1_trail tr; uint32_t now; int nudges; } SUnit;
static int su_get(void *u, float pos[3], float *yaw) { SUnit *s = u; pos[0] = s->x, pos[1] = 5.0f, pos[2] = s->z, *yaw = 0; return 1; }
static int su_tp(void *u, const float pos[3], float yaw) { SUnit *s = u; (void)yaw; s->x = pos[0], s->z = pos[2], p1_trail_reset(&s->tr); return 1; }
static int su_past(void *u, int ms, float xz[2]) { SUnit *s = u; return p1_trail_at(&s->tr, s->now - (uint32_t)ms, xz); }
static void su_nudge(void *u, float dx, float dz) { SUnit *s = u; s->x += dx, s->z += dz, p1_trail_shift(&s->tr, dx, dz); s->nudges++; }
typedef struct { float rest_err_end, rest_err_max, move_err_mean; unsigned tps, soft, nudges; } SimRes;
static SimRes sim_run(int smooth, float speed_factor, float head_err_deg, int seconds)
{
    static float hx[40000], hz[40000];   /* sender history per ms / 16 */
    Sink sk;
    memset(&sk, 0, sizeof sk);
    p1_rx r;
    p1_rx_init(&r, NULL, (p1_sink){sink_push, &sk});
    p1_corr_cfg c;
    p1_corr_defaults(&c);
    c.glide = smooth;
    SUnit u;
    memset(&u, 0, sizeof u);
    u.x = 1000, u.z = 1000;
    float sx = 1000, sz = 1000, ux = 0, uz = 0, pvx = 0, pvz = 0;
    uint16_t seq = 0;
    SimRes res = {0, 0, 0, 0, 0, 0};
    double msum = 0;
    int mn = 0, step = 0;
    p1_unit_ops ops = {&u, su_get, su_tp, su_past, su_nudge};
    for (uint32_t t = 16; t < (uint32_t)seconds * 1000u; t += 16, step++) {
        uint32_t phase = (t / 1000u) % 10u, leg = (t / 10000u) % 4u;
        float nx = 0, nz = 0;
        if (phase < 6) nx = leg == 0 ? 1.0f : leg == 2 ? -1.0f : 0.0f, nz = leg == 1 ? 1.0f : leg == 3 ? -1.0f : 0.0f;   /* 6 s walk, 4 s rest */
        sx += nx * 200.0f * 0.016f, sz += nz * 200.0f * 0.016f;
        hx[step % 40000] = sx, hz[step % 40000] = sz;
        /* the pad record: the direction, 8 ms late (the next pass) */
        cp_pad pk;
        memset(&pk, 0, sizeof pk);
        pk.count = 1, pk.seq = ++seq, pk.epoch = 1, pk.t_ms = t;
        pk.rec[0].lx = (int16_t)(pvx * 30000), pk.rec[0].ly = (int16_t)(pvz * 30000);
        pvx = nx, pvz = nz;
        p1_rx_packet(&r, t, &pk, 1);
        p1_rx_tick(&r, t, 1, 0);
        /* the puppet moves by the record applied, a little faster and a little turned */
        {
            const cp_pad_rec *rec = &sk.rec[sk.n > 0 ? sk.n - 1 : 0];
            float a = head_err_deg * 0.01745329f, mx = (float)rec->lx / 30000.0f, mz = (float)rec->ly / 30000.0f;
            ux = mx * cosf(a) - mz * sinf(a), uz = mx * sinf(a) + mz * cosf(a);
            u.x += ux * 200.0f * speed_factor * 0.016f, u.z += uz * 200.0f * speed_factor * 0.016f;
        }
        if (sk.n > 19000) sk.n = 0;
        /* the sample of the sender as it was 112 ms ago (7 passes) */
        int back = step >= 7 ? step - 7 : 0;
        float tp[3] = {hx[back % 40000], 5.0f, hz[back % 40000]};
        p1_rx_state(&r, t, 1, tp, 0, 0, t, 1);
        r.need_tp = 0;
        u.now = t;
        p1_trail_push(&u.tr, t, u.x, u.z);
        p1_corr_result cr;
        p1_correct(&r, t, &c, &ops, &cr);
        float e = sqrtf((sx - u.x) * (sx - u.x) + (sz - u.z) * (sz - u.z));
        if (phase >= 9) {   /* the last second of a rest */
            if (e > res.rest_err_max) res.rest_err_max = e;
            res.rest_err_end = e;
        }
        if (phase >= 1 && phase < 6) msum += sqrtf((hx[(step >= 6 ? step - 6 : 0) % 40000] - u.x) * (hx[(step >= 6 ? step - 6 : 0) % 40000] - u.x) + (hz[(step >= 6 ? step - 6 : 0) % 40000] - u.z) * (hz[(step >= 6 ? step - 6 : 0) % 40000] - u.z)), mn++;
    }
    res.move_err_mean = mn ? (float)(msum / mn) : 0;
    res.tps = r.st.tp_total, res.soft = r.st.soft_ticks, res.nudges = r.st.nudges;
    return res;
}
static void test_smooth_correction(void)
{
    printf("-- rel037: stock against the smooth correction on a model of the two machines\n");
    for (int k = 0; k < 3; k++) {
        float sf = k == 0 ? 1.0f : k == 1 ? 1.02f : 0.97f, he = k == 0 ? 3.0f : k == 1 ? -4.0f : 6.0f;
        SimRes a = sim_run(0, sf, he, 600), b = sim_run(1, sf, he, 600);
        printf("   speed x%.2f heading %+.0f deg, 600 s: stock rest error max %.1f (teleports %u, soft ticks %u) | smooth rest error max %.1f (teleports %u, shifts %u) | moving %.1f / %.1f\n", (double)sf, (double)he, (double)a.rest_err_max,
               a.tps, a.soft, (double)b.rest_err_max, b.tps, b.nudges, (double)a.move_err_mean, (double)b.move_err_mean);
        CHECK(k == 2 || a.rest_err_max > 20.0f);   /* (the third case: stock teleports it away each leg) */
        CHECK(b.rest_err_max <= 8.0f && b.tps == 0);
        CHECK(b.move_err_mean < a.move_err_mean);
    }
}

static void test_correction(void)
{
    printf("-- position correction\n");
    Sink sink;
    memset(&sink, 0, sizeof sink);
    p1_sink sk = {sink_push, &sink};
    p1_rx rx;
    p1_rx_init(&rx, NULL, sk);
    Unit u;
    memset(&u, 0, sizeof u);
    u.exists = 1, u.pos[0] = 100, u.pos[1] = 5, u.pos[2] = 100;
    p1_unit_ops ops = {&u, u_get, u_tp};
    p1_corr_cfg cc;
    p1_corr_defaults(&cc);
    p1_corr_result res;
    float tgt[3] = {100, 5, 100};
    cp_pad p;
    memset(&p, 0, sizeof p);
    p.count = 1, p.seq = 1;
    uint32_t now = 1000;
    p.epoch = 1, p1_rx_packet(&rx, now, &p, 1);
    p1_rx_tick(&rx, now, 1, 0);
    /* the level just started (need_tp): no sample yet -> wait */
    CHECK(p1_correct(&rx, now, &cc, &ops, &res) == P1_C_WAIT);
    p1_rx_state(&rx, now, 1, tgt, 0.5f, 0, now, 1);
    CHECK(p1_correct(&rx, now, &cc, &ops, &res) == P1_C_NONE && !rx.need_tp && u.tps == 0);   /* already there: no jump */
    /* inside the band: nothing */
    tgt[0] = 120;
    now += 100;
    p1_rx_state(&rx, now, 1, tgt, 0, 0, now, 1);
    p.epoch = 1, p1_rx_packet(&rx, now, &p, 1);
    p1_rx_tick(&rx, now, 1, 0);
    CHECK(p1_correct(&rx, now, &cc, &ops, &res) == P1_C_NONE && u.tps == 0);
    /* soft band: advice only, then a teleport after soft_ms */
    tgt[0] = 100 + 90;
    now += 100;
    p1_rx_state(&rx, now, 1, tgt, 0, 0, now, 1);
    p.epoch = 1, p1_rx_packet(&rx, now, &p, 1);
    p1_rx_tick(&rx, now, 1, 0);
    CHECK(p1_correct(&rx, now, &cc, &ops, &res) == P1_C_SOFT && res.dir[0] > 0.99f && res.strength > 0.2f && res.strength < 0.5f && u.tps == 0);
    int soft = 0, tped = 0;
    for (int i = 0; i < 40; i++) {
        now += 50;
        p1_rx_state(&rx, now, 1, tgt, 0, 0, now, 1);
        p.epoch = 1, p1_rx_packet(&rx, now, &p, 1);
        p1_rx_tick(&rx, now, 1, 0);
        int a = p1_correct(&rx, now, &cc, &ops, &res);
        soft += a == P1_C_SOFT;
        if (a == P1_C_TP) { tped = 1; CHECK(res.reason == P1_R_SOFT_TIMEOUT); break; }
    }
    CHECK(tped && soft >= 20 && soft <= 35 && u.tps == 1 && u.pos[0] == 190);
    /* rel036: the glide step is time based, exponential, capped, never past the target */
    {
        p1_corr_cfg g;
        p1_corr_defaults(&g);
        CHECK(g.glide == 1);   /* rel037: on by default (two-PC proof: mm1pair-20261224-013745-m37h) */
        CHECK(p1_glide_step(0.0f, 16, &g) == 0.0f && p1_glide_step(100.0f, 0, &g) == 0.0f);
        float a = p1_glide_step(100.0f, 16, &g), b = p1_glide_step(100.0f, 32, &g);
        CHECK(a > 2.0f && a < 2.5f && b > a * 1.8f && b < a * 2.1f);   /* the cap 150 u/s * 16 ms = 2.4: two passes of 16 ms ~ one of 32 ms */
        CHECK(p1_glide_step(100.0f, 100, &g) <= 15.1f);   /* the cap 150 u/s * 0.1 s */
        CHECK(p1_glide_step(100.0f, 5000, &g) == p1_glide_step(100.0f, 100, &g));   /* a stall is one 100 ms step */
        CHECK(p1_glide_step(1.0f, 100, &g) <= 1.0f);
        /* a 190 unit error shrinks below 20 within ~1.2 s of 16 ms passes and never overshoots */
        float err = 90.0f;
        int ms = 0;
        while (err > 20.0f && ms < 3000) err -= p1_glide_step(err, 16, &g), ms += 16;
        CHECK(err > 0.0f && ms < 1500);   /* about 0.5 s at the cap, then the exponential tail */
        /* time based: the same error needs about the same time with 8 ms passes */
        float e2 = 90.0f;
        int ms2 = 0;
        while (e2 > 20.0f && ms2 < 3000) e2 -= p1_glide_step(e2, 8, &g), ms2 += 8;
        CHECK(abs(ms2 - ms) < 80);
    }
    /* rel037: the trail - interpolation, the newest, too old, the shift */
    {
        p1_trail tr;
        float xz[2];
        p1_trail_reset(&tr);
        CHECK(!p1_trail_at(&tr, 100, xz));
        for (int i = 0; i < 100; i++) p1_trail_push(&tr, 1000u + 16u * (unsigned)i, 10.0f * (float)i, -5.0f * (float)i);
        CHECK(p1_trail_at(&tr, 1000u + 16u * 90u + 8u, xz) && fabsf(xz[0] - 905.0f) < 0.01f && fabsf(xz[1] + 452.5f) < 0.01f);
        CHECK(p1_trail_at(&tr, 999999u, xz) && xz[0] == 990.0f);
        CHECK(!p1_trail_at(&tr, 1000u + 16u * 10u, xz));   /* older than the 64 kept entries */
        p1_trail_push(&tr, 1000u + 16u * 99u, 1000.0f, 0.0f);   /* the same tick: replaced */
        CHECK(p1_trail_at(&tr, 1000u + 16u * 99u, xz) && xz[0] == 1000.0f);
        p1_trail_shift(&tr, 2.0f, 3.0f);
        CHECK(p1_trail_at(&tr, 1000u + 16u * 90u, xz) && fabsf(xz[0] - 902.0f) < 0.01f && fabsf(xz[1] + 447.0f) < 0.01f);
        p1_trail_push(&tr, 500u, 1.0f, 1.0f);   /* the clock went back: a new history */
        CHECK(tr.n == 1);
    }
    test_smooth_correction();
    /* hard error: teleport; the rate limit holds a second one back; a jump overrides after 250 ms */
    tgt[0] = 190 + 250;
    now += 1000;
    p1_rx_state(&rx, now, 1, tgt, 1.0f, 0, now, 1);
    p.epoch = 1, p1_rx_packet(&rx, now, &p, 1);
    p1_rx_tick(&rx, now, 1, 0);
    CHECK(p1_correct(&rx, now, &cc, &ops, &res) == P1_C_TP && res.reason == P1_R_HARD && u.tps == 2 && u.yaw == 1.0f);
    u.pos[0] -= 300;
    now += 100;
    p1_rx_state(&rx, now, 1, tgt, 1.0f, 0, now, 1);
    p.epoch = 1, p1_rx_packet(&rx, now, &p, 1);
    p1_rx_tick(&rx, now, 1, 0);
    CHECK(p1_correct(&rx, now, &cc, &ops, &res) == P1_C_WAIT && u.tps == 2);   /* hard inside the 750 ms limit */
    u.pos[0] -= 400;                                                            /* now 700 away: a jump */
    now += 200;
    p1_rx_state(&rx, now, 1, tgt, 1.0f, 0, now, 1);
    p.epoch = 1, p1_rx_packet(&rx, now, &p, 1);
    p1_rx_tick(&rx, now, 1, 0);
    CHECK(p1_correct(&rx, now, &cc, &ops, &res) == P1_C_TP && res.reason == P1_R_JUMP && u.tps == 3);
    /* height error alone */
    u.pos[1] += 200;
    now += 900;
    p1_rx_state(&rx, now, 1, tgt, 1.0f, 0, now, 1);
    p.epoch = 1, p1_rx_packet(&rx, now, &p, 1);
    p1_rx_tick(&rx, now, 1, 0);
    CHECK(p1_correct(&rx, now, &cc, &ops, &res) == P1_C_TP && res.reason == P1_R_HARD && u.pos[1] == 5);
    /* the sender's TELEPORT flag: one teleport per distinct sample stamp, even for a small error */
    tgt[0] += 60;
    now += 300;
    p1_rx_state(&rx, now, 1, tgt, 1.0f, CP_SF_TELEPORT, now, 1);
    p.epoch = 1, p1_rx_packet(&rx, now, &p, 1);
    p1_rx_tick(&rx, now, 1, 0);
    CHECK(p1_correct(&rx, now, &cc, &ops, &res) == P1_C_TP && res.reason == P1_R_FLAG);
    int tps = u.tps;
    now += 20;
    p1_rx_state(&rx, now, 1, tgt, 1.0f, CP_SF_TELEPORT, now - 20, 1);   /* the same flagged sample again */
    p1_rx_tick(&rx, now, 1, 0);
    CHECK(p1_correct(&rx, now, &cc, &ops, &res) == P1_C_NONE && u.tps == tps);
    /* a hold: no correction, wait; the position is not touched while paused */
    p.flags = CP_SF_PAUSED;
    u.pos[0] -= 400;
    now += 1000;
    float before = u.pos[0];
    p1_rx_state(&rx, now, 1, tgt, 1.0f, CP_SF_PAUSED, now, 1);
    p.epoch = 1, p1_rx_packet(&rx, now, &p, 1);
    p1_rx_tick(&rx, now, 1, 0);
    CHECK(p1_correct(&rx, now, &cc, &ops, &res) == P1_C_NONE && u.pos[0] == before);
    /* the resume teleport after the hold: wanted but the first fresh sample must be unflagged; then it goes through */
    p.flags = 0;
    now += 20;
    p1_rx_state(&rx, now, 1, tgt, 1.0f, 0, now, 1);
    p.epoch = 1, p1_rx_packet(&rx, now, &p, 1);
    p1_rx_tick(&rx, now, 1, 0);
    CHECK(rx.need_tp);
    CHECK(p1_correct(&rx, now, &cc, &ops, &res) == P1_C_TP && res.reason == P1_R_RESUME && u.pos[0] == tgt[0]);
    /* no unit (loading), a stale sample, a sample at (0,0,0): wait, never write */
    int t0 = u.tps;
    rx.need_tp = 1;
    u.exists = 0;
    now += 1000;
    p1_rx_state(&rx, now, 1, tgt, 1.0f, 0, now, 1);
    p.epoch = 1, p1_rx_packet(&rx, now, &p, 1);
    p1_rx_tick(&rx, now, 1, 0);
    CHECK(p1_correct(&rx, now, &cc, &ops, &res) == P1_C_WAIT);
    u.exists = 1;
    CHECK(p1_correct(&rx, now + 2000, &cc, &ops, &res) == P1_C_WAIT);   /* the sample is 2 s old */
    float zero[3] = {0, 0, 0};
    p1_rx_state(&rx, now, 1, zero, 0, 0, now, 1);
    CHECK(p1_correct(&rx, now, &cc, &ops, &res) == P1_C_WAIT);
    p1_rx_state(&rx, now, 1, tgt, 0, 0, now, 1);
    float sv = u.pos[0];
    u.pos[0] = u.pos[1] = u.pos[2] = 0;
    CHECK(p1_correct(&rx, now, &cc, &ops, &res) == P1_C_WAIT);   /* our own unit not placed yet */
    u.pos[0] = sv;
    CHECK(u.tps == t0);
    /* the sample belongs to another epoch */
    p1_rx_state(&rx, now, 1, tgt, 0, 0, now, 7);
    CHECK(p1_correct(&rx, now, &cc, &ops, &res) == P1_C_WAIT);
    /* no ops at all */
    CHECK(p1_correct(&rx, now, &cc, NULL, &res) == P1_C_WAIT);

    /* solo without `net pad state`: no target at all -> never a teleport, whatever the unit does (live: Parker walks and is put back by the scene, tp counter 0) */
    {
        Sink s2;
        memset(&s2, 0, sizeof s2);
        p1_sink sk2 = {sink_push, &s2};
        p1_rx r2;
        p1_rx_init(&r2, NULL, sk2);
        Unit u2;
        memset(&u2, 0, sizeof u2);
        u2.exists = 1, u2.pos[0] = -247.7f, u2.pos[1] = -200, u2.pos[2] = 18165.9f;
        p1_unit_ops ops2 = {&u2, u_get, u_tp};
        uint32_t t2 = 5000;
        for (int i = 0; i < 600; i++, t2 += 16) {
            cp_pad pk2;
            memset(&pk2, 0, sizeof pk2);
            pk2.count = 1, pk2.seq = (uint16_t)(i + 1), pk2.epoch = 1, pk2.rec[0].ly = 20000;
            p1_rx_packet(&r2, t2, &pk2, 1);
            p1_rx_state(&r2, t2, 0, NULL, 0, 0, 0, 1);   /* what puppet_game does without a sample */
            p1_rx_tick(&r2, t2, 1, 0);
            u2.pos[0] += (float)(i % 7) * 3.0f - 9.0f;   /* the unit wanders, also by more than the thresholds */
            p1_correct(&r2, t2, &cc, &ops2, &res);
        }
        CHECK(u2.tps == 0 && r2.st.tp_total == 0 && r2.st.pushed > 0);
    }
}

static void test_state_fill(void)
{
    printf("-- STATE of this PC's character (Revelations 1 reading)\n");
    p1_snapshot s;
    memset(&s, 0, sizeof s);
    s.valid = 1, s.pos[0] = 10, s.pos[1] = 2, s.pos[2] = -5, s.yaw = 1.25f, s.hp = 350.4f, s.hpmax = 1000, s.upper_id = 5, s.mode = 3, s.pstate = 0x40000088u, s.ctrl = 0x1234, s.weapon = 2, s.aiming = 1;
    cp_state st;
    float prev[3] = {10, 2, -5};
    CHECK(p1_state_fill(&st, &s, CP_SF_PAUSED, 255, prev));
    CHECK(st.pos[0] == 10 && st.yaw == 1.25f && st.hp == 350 && st.hpmax == 1000 && st.action == 0x0305u && st.weapon == 2 && st.pstate == 0x40000088u && st.ctrl == 0x1234);
    CHECK((st.flags & CP_SF_AIMING) && (st.flags & CP_SF_FIRING) && (st.flags & CP_SF_PAUSED) && !(st.flags & CP_SF_DEAD) && !(st.flags & CP_SF_TELEPORT));
    CHECK(st.aim == 0 && st.aimv[0] == 0 && st.elev == 0);
    prev[0] = -2000;
    s.unit_flags = 1, s.weapon = -1, s.hp = 0;
    CHECK(p1_state_fill(&st, &s, 0, 0, prev) && (st.flags & CP_SF_DEAD) && (st.flags & CP_SF_TELEPORT) && st.weapon == 0xF);
    s.valid = 0;
    CHECK(!p1_state_fill(&st, &s, 0, 0, NULL));
    /* encodes to the 60 bytes of the protocol */
    s.valid = 1;
    cp_msg m;
    memset(&m, 0, sizeof m);
    m.type = CP_STATE;
    p1_state_fill(&m.u.state, &s, 0, 0, NULL);
    uint8_t b[CP_MAX_PACKET];
    CHECK(cp_encode(&m, b, sizeof b) == 60);
}

/* rel028c: the facing yaw in the STATE, the heading command and its closed loop, the command in a world-frame record */
static int cam0(void *u, float *yaw) { (void)u; *yaw = 0.0f; return 1; }
static void test_heading(void)
{
    float e = 0;
    /* 0.3.0: the stick Y that gives a processed rot Y (live table 12000 -> 0.018, 16000 -> 0.142, 20000 -> 0.385, 24000 -> 0.748, 28000 -> 1.0) */
    CHECK(p1_ry_from_rot(0.0f) == 0 && p1_ry_from_rot(0.003f) == 0 && p1_ry_from_rot(NAN) == 0);
    CHECK(abs(p1_ry_from_rot(0.385f) - 20000) <= 2 && abs(p1_ry_from_rot(0.748f) - 24000) <= 2 && abs(p1_ry_from_rot(1.0f) - 28000) <= 2 && abs(p1_ry_from_rot(2.0f) - 28000) <= 2);
    CHECK(p1_ry_from_rot(-0.142f) == -p1_ry_from_rot(0.142f) && abs(p1_ry_from_rot(0.142f) - 16000) <= 2);
    { int ok = 1; int16_t last = 0; for (int i = 1; i <= 100; i++) { int16_t v = p1_ry_from_rot(i / 100.0f); if (v < last || v < 11800) ok = 0; last = v; } CHECK(ok); }   /* monotonic, never inside the dead zone */
    CHECK(p1_heading_cmd(10.0f, 11.0f, &e) == 0 && fabsf(e - 1.0f) < 0.01f);               /* inside the dead band */
    CHECK(p1_heading_cmd(10.0f, 40.0f, &e) < -P1_HEAD_MIN && fabsf(e - 30.0f) < 0.01f);     /* target above: a negative stick (+rx lowers the yaw, measured live) */
    CHECK(p1_heading_cmd(40.0f, 10.0f, &e) > P1_HEAD_MIN && fabsf(e + 30.0f) < 0.01f);
    CHECK(p1_heading_cmd(170.0f, -170.0f, &e) < 0 && fabsf(e - 20.0f) < 0.01f);            /* across +-180: 20 degrees up, not 340 down */
    CHECK(p1_heading_cmd(-170.0f, 170.0f, &e) > 0 && fabsf(e + 20.0f) < 0.01f);
    CHECK(p1_heading_cmd(0.0f, 180.0f, &e) >= -P1_HEAD_MAX && p1_heading_cmd(0.0f, 180.0f, &e) <= -P1_HEAD_MIN);
    CHECK(abs(p1_heading_cmd(0.0f, 4.0f, &e)) == P1_HEAD_MIN + (int)P1_HEAD_SLOPE);         /* just outside the dead band: the minimum plus the slope */
    /* the loop on a model of the unit: 0.0033 degrees per second per stick unit (22000 -> -73 deg/s), a command every 50 ms, a 100 ms latency of the reading */
    for (int start = -170; start <= 170; start += 85) {
        float yaw = (float)start, tgt = 33.0f, seen[3] = {(float)start, (float)start, (float)start};
        int maxflip = 0, last = 0;
        for (int t = 0; t < 160; t++) {   /* 8 s */
            int16_t cmd = p1_heading_cmd(seen[2], tgt, &e);
            {   /* the model: nothing below the engine's dead zone (7849), then a bending curve: 22000 -> 70 deg/s (live), ~10000 -> about 1 deg/s */
                float c = fabsf((float)cmd), k = c <= 7849.0f ? 0.0f : powf((c - 7849.0f) / (22000.0f - 7849.0f), 1.5f) * 70.0f * 0.05f;
                yaw = p1_wrap_deg(yaw - (cmd > 0 ? k : -k));
            }
            seen[2] = seen[1], seen[1] = seen[0], seen[0] = yaw;
            if (cmd && last && ((cmd > 0) != (last > 0))) maxflip++;
            if (cmd) last = cmd;
        }
        CHECK(fabsf(p1_wrap_deg(yaw - tgt)) < 4.0f);
        CHECK(maxflip <= 3);
    }
    /* the STATE carries the facing and an old sender's zeros mean "none" */
    p1_snapshot s;
    memset(&s, 0, sizeof s);
    s.valid = 1, s.face_valid = 1, s.face_yaw = -127.5f, s.pitch = 12.25f;
    cp_msg m;
    memset(&m, 0, sizeof m);
    m.type = CP_STATE;
    CHECK(p1_state_fill(&m.u.state, &s, 0, 0, NULL));
    uint8_t b[CP_MAX_PACKET];
    cp_msg d;
    CHECK(cp_encode(&m, b, sizeof b) == 60 && cp_decode(b, 60, &d));
    float fy = 0;
    CHECK(p1_face_from_state(&d.u.state, &fy) && fabsf(fy + 127.5f) < 0.05f && d.u.state.elev == 1225);
    s.face_valid = 0;
    CHECK(p1_state_fill(&m.u.state, &s, 0, 0, NULL) && !p1_face_from_state(&m.u.state, &fy));
    /* a world-frame record carries the heading command in rx; a pad-frame record is left alone */
    for (int fr = 0; fr < 2; fr++) {
        static Sink sk;
        memset(&sk, 0, sizeof sk);
        p1_rx r;
        p1_rx_init(&r, NULL, (p1_sink){sink_push, &sk, cam0});
        r.rot_rx = -12345;
        cp_pad pk;
        memset(&pk, 0, sizeof pk);
        pk.pid = 1, pk.epoch = 1, pk.seq = 1, pk.t_ms = 100, pk.count = 1, pk.frame = (uint8_t)fr, pk.rec[0].lx = 0, pk.rec[0].ly = 20000, pk.rec[0].rx = 777;
        p1_rx_packet(&r, 100, &pk, 1);
        p1_rx_tick(&r, 100, 1, 0);
        CHECK(sk.n >= 1);
        CHECK(sk.n >= 1 && sk.rec[sk.n - 1].rx == -12345);   /* rel029a: a pad-frame sender whose right stick is neutral gets the loop's command too (item 10) */
    }
    /* rel029a (item 10): a pad-frame sender who is turning (his right stick well outside the dead zone) is replayed as he turned; the loop only fills the neutral stick */
    {
        static Sink sk;
        memset(&sk, 0, sizeof sk);
        p1_rx r;
        p1_rx_init(&r, NULL, (p1_sink){sink_push, &sk, cam0});
        r.rot_rx = -12345;
        cp_pad pk;
        memset(&pk, 0, sizeof pk);
        pk.pid = 1, pk.epoch = 1, pk.seq = 1, pk.t_ms = 100, pk.count = 1, pk.frame = CP_PAD_FRAME_PAD, pk.rec[0].ly = 20000, pk.rec[0].rx = 15000;
        p1_rx_packet(&r, 100, &pk, 1);
        p1_rx_tick(&r, 100, 1, 0);
        CHECK(sk.n >= 1 && sk.rec[sk.n - 1].rx == 15000 && r.st.pad_heading == 0);
        r.rot_rx = 0;
        pk.seq = 2, pk.rec[0].rx = 777;
        p1_rx_packet(&r, 200, &pk, 1);
        p1_rx_tick(&r, 200, 1, 0);
        CHECK(sk.n >= 1 && sk.rec[sk.n - 1].rx == 777);   /* no command: the stick is passed as it is */
        CHECK(p1_heading_cmd_dead(0.0f, 6.0f, P1_HEAD_PAD_DEAD, &(float){0}) == 0 && p1_heading_cmd_dead(0.0f, 9.0f, P1_HEAD_PAD_DEAD, &(float){0}) != 0);
    }
    p1_rx rr;
    p1_rx_init(&rr, NULL, (p1_sink){0, 0, 0});
    rr.rot_rx = 99;
    p1_rx_face(&rr, 0, 0);
    CHECK(!rr.face_valid && rr.rot_rx == 0);
}

int main(void)
{
    test_sender();
    test_heading();
    test_world_frame();
    run_profile("clean", 0, 0, 0, 20, 0, 0.999);
    run_profile("lan", 0, 0, 0, 5, 8, 0.999);
    run_profile("loss5", 5, 5, 5, 40, 15, 0.995);
    run_profile("loss25", 25, 10, 10, 50, 30, 0.95);
    run_profile("harsh", 40, 20, 20, 80, 60, 0.80);
    test_deadman_and_holds();
    test_wrap();
    test_new_numbering();
    test_correction();
    test_state_fill();
    /* round 2: keep0 - automatic: on for solo or without a real pad on user 0, off as soon as a real pad is there (plugged in after the bind) */
    CHECK(p1_keep0_want(-1, 0, 0) == 1 && p1_keep0_want(-1, 0, 1) == 0);   /* network, keyboard player -> stand-in; a pad plugged in -> off */
    CHECK(p1_keep0_want(-1, 1, 1) == 1 && p1_keep0_want(-1, 1, 0) == 1);   /* solo: always */
    CHECK(p1_keep0_want(0, 0, 0) == 0 && p1_keep0_want(0, 1, 0) == 0 && p1_keep0_want(1, 0, 1) == 1);   /* the console's never / always */
    printf("%s: %d checks, %d failed\n", fails ? "FAILED" : "OK", checks, fails);
    return fails ? 1 : 0;
}
