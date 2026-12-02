/* sndlis1_game.inc - rel029a item 8: the second human's sounds in the split screen (included by split.c; uses its rd32 / rdf / wr / unit helpers).
 *
 * Report (issue #3): the volume of the second human's sounds drops when he is far from the first human. CAUSE (static, rerev.exe 1573b79e; live numbers in notes/rel029a.md):
 *   - sSoundManager::update (vf 6, 0x8C4210) builds ONE listener each frame from `[[0x11E00B8] + 0x34]` = camera manager 0 (the first / own human's view) and passes it to
 *     sSound::setListeners (0xA08920) which writes it into every listener slot named in the mask `[sSound+0x449D4]` (always 1 = slot 0): sSound = `[0x11E0A34]`, slot i at
 *     sSound+0x447A0 + i*0x90 (0xA01980: setListener(this, 16-float matrix, index), index < 4).
 *   - every positioned voice (sSound voice i at sSound+0x50 + i*0x7B0, count `[sSound+0x44718]`) is turned into per-speaker gains by 0x9FE240: for each listener in the voice's own
 *     mask `[voice+0x130]` (0 = the global mask) it calls 0xD4C630 (distance curve + panning against THAT listener) and SUMS the gains. A source at the second human's feet that
 *     is 20 m from the first human's camera is therefore out of range: it is attenuated to nothing, in both halves.
 * FIX: the engine already supports four listeners and a listener mask per voice. While the split shows both halves
 *   1. listener slot 1 = camera manager 1's matrix (the second human's view), written each pass with the engine's own setter 0xA01980. The matrix is built exactly like the stock
 *      update does it (view matrix = inverse of the camera's world matrix, translation moved by the manager's near plane): the same code is run on manager 0 and compared with
 *      slot 0 (LAB `split snd` prints the largest difference: it must be 0);
 *   2. every positioned voice (mode 1 point / mode 2 attached) is mixed against BOTH listeners in the same frame and keeps the LOUDER one (mask 0x100 | 1 or 2; the 0x100 marks
 *      it as ours; 5 % hysteresis): never quieter than the stock single listener, and a sound at the second human's feet is as loud as the first human's listener would make it
 *      from there. The listener of the NEARER human was tried first and measured to be wrong for some voices (the per-listener output depends on the camera's position and facing:
 *      see the rule block below). Hooks: the 3D pass 0x9FE240 (6 bytes `55 8B EC 83 E4 F0`) only marks, the voice mix 0xA05F10 (5 bytes `A1 34 0A 1E 01`) chooses; both byte-checked
 *      and redirected once when the split first runs.
 * Whole view (cutscene, menu), the end of the split, `split snd 0`: the marked masks are cleared again (stock: one listener). Voices with mode 0 (music, interface, voices over a
 * movie) are not touched. Console: `split snd [0|1]` = status, the matrix check, the voices (LAB). */
#define SND_PTR 0x11E0A34u
#define SND_V0 0x50u
#define SND_VSTRIDE 0x7B0u
#define SND_NV 0x44718u
#define SND_LIS 0x447A0u
#define SND_LSTRIDE 0x90u
#define SND_3D 0x9FE240u
#define SND_SETL 0xA01980u
#define SND_K 0x109AA50u
#define SND_MARK 0x100u

static int snd_on = 1, snd_state;   /* snd_state: 0 not hooked, 1 hooked, -1 refused */
static unsigned snd_u0, snd_u1;     /* the humans of listener 0 (own) and listener 1 (the other one) while the split shows both halves, else 0 */
static void *snd_tramp;
static unsigned n_snd_l1, n_snd_l1_bad, n_snd_p0, n_snd_p1, n_snd_clear;
static float snd_l1[16];
static int snd_l1_ok;
static float snd_diff0 = -1.f;   /* the biggest difference of the replayed listener 0 to the engine's slot 0 (LAB check) */

static unsigned snd_sys(void) { return rd32(SND_PTR); }

/* the stock listener matrix of a camera manager (the code of 0x8C4210 up to the call, replayed); 0 when the camera has no matrix */
static int snd_matrix(unsigned mgr, float out[16])
{
    unsigned vt = mgr ? rd32(mgr) : 0, fn = vt ? rd32(vt + 0x48) : 0;
    if (!fn)
        return 0;
    float buf[24] = {0};
    const float *a = ((const float *(TC *)(void *, void *))(size_t)fn)((void *)(size_t)mgr, buf);
    float m[16], k[4];
    if (!a || !r1_safe_read(a, m, sizeof m) || !r1_safe_read((void *)(size_t)SND_K, k, sizeof k))
        return 0;
    float c = rdf(mgr + 0x34);
    out[0] = m[0], out[1] = m[4], out[2] = m[8], out[3] = 0.f;
    out[4] = m[1], out[5] = m[5], out[6] = m[9], out[7] = 0.f;
    out[8] = m[2], out[9] = m[6], out[10] = m[10], out[11] = 0.f;
    float t0 = -(m[13] * m[1] + m[12] * m[0] + m[14] * m[2]);
    float t1 = -(m[13] * m[5] + m[12] * m[4] + m[14] * m[6]);
    float t2 = -(m[13] * m[9] + m[12] * m[8] + m[14] * m[10]);
    out[12] = k[0] * (m[1] + m[0]) - c * m[2] + t0;
    out[13] = k[1] * (m[5] + m[4]) - c * m[6] + t1;
    out[14] = k[2] * (m[9] + m[8]) - c * m[10] + t2;
    out[15] = 1.0f;
    return 1;
}

static int snd_voice_pos(unsigned v, float p[3])
{
    unsigned mode = rd32(v + 0xBC);
    if (mode == 1)
        return r1_safe_read((void *)(size_t)(v + 0x50), p, 12) ? 1 : 0;
    if (mode == 2) {
        unsigned obj = rd32(v + 0x80), idx = rd32(v + 0x84), vt = obj ? rd32(obj) : 0, fn = vt ? rd32(vt + 0x50) : 0;
        if (!fn)
            return 0;
        const float *m = ((const float *(TC *)(void *, unsigned))(size_t)fn)((void *)(size_t)obj, idx);
        float t[3];
        if (!m || !r1_safe_read(m + 12, t, 12))
            return 0;
        memcpy(p, t, 12);
        return 1;
    }
    return 0;
}

/* THE HOT PATH (a hook of 0x9FE240 runs for every one of ~128 voices several times per frame): no ReadProcessMemory (one system call per read: it cost the N100 enough
 * frame time to disturb the lab runs of DLL 31); the voice and its attached object are the engine's own, which the stock code reads right after us; the humans' positions
 * are copied once per pass by snd_frame. */
static float snd_c0[3], snd_c1[3];
static inline unsigned ld32(unsigned a) { return *(volatile unsigned *)(size_t)a; }
static inline float ldf(unsigned a) { return *(volatile float *)(size_t)a; }
static int snd_voice_pos_fast(unsigned v, float p[3])
{
    unsigned mode = ld32(v + 0xBC);
    if (mode == 1) {
        p[0] = ldf(v + 0x50), p[1] = ldf(v + 0x54), p[2] = ldf(v + 0x58);
        return 1;
    }
    if (mode == 2) {
        unsigned obj = ld32(v + 0x80), idx = ld32(v + 0x84), vt = obj ? ld32(obj) : 0, fn = vt ? ld32(vt + 0x50) : 0;
        if (!fn)
            return 0;
        const float *m = ((const float *(TC *)(void *, unsigned))(size_t)fn)((void *)(size_t)obj, idx);
        if (!m)
            return 0;
        p[0] = m[12], p[1] = m[13], p[2] = m[14];
        return 1;
    }
    return 0;
}
static float snd_dist_c(const float *p, const float *c)
{
    float a = p[0] - c[0], b = p[1] - c[1], d = p[2] - c[2];
    return sqrtf(a * a + b * b + d * d);
}

static float snd_dist(const float *p, unsigned unit)
{
    float a = p[0] - rdf(unit + 0x40), b = p[1] - rdf(unit + 0x44), c = p[2] - rdf(unit + 0x48);
    return sqrtf(a * a + b * b + c * c);
}

static void snd_clear_marks(const char *why)
{
    unsigned s = snd_sys(), n = s ? rd32(s + SND_NV) : 0, cleared = 0;
    if (!s || n > 256)
        return;
    for (unsigned i = 0; i < n; i++) {
        unsigned v = s + SND_V0 + i * SND_VSTRIDE, m = rd32(v + 0x130);
        if (m & SND_MARK)
            wr32(v + 0x130, 0), cleared++;
    }
    if (cleared) {
        n_snd_clear += cleared;
        r1_log("split sound: %u voice mask(s) back to the stock listener (%s)", cleared, why);
    }
}

/* THE RULE (final, DLL 33): every positioned voice is mixed against BOTH listeners in the same frame and keeps the LOUDER one (5 % hysteresis) = never quieter than the stock
 * single listener. The first rule of this module (the listener of the NEARER human) was measured to be wrong for some voices: the engine's per-listener outputs depend on the
 * camera's position and its facing, not on the human's distance (live, DLL 32: a world sound 1729 units from P1 / 1506 from P2 mixed at 1.0 with the stock listener and 0.25 with
 * P2's; DLL 30: the reverse, 0.16 and 1.0 for another sound). The mix hook (0xA05F10 = the per-voice final mix, called right after the 3D pass 0x9FE240 for each voice; it is the
 * function that runs the per-listener loops of 0x9FEB70 / 0x9FF300 / 0x9FF690 / 0x9FFAE0) runs the stock mix twice (mask 0x101 = listener 0 alone, 0x102 = listener 1 alone), sums
 * the voice's outputs (the 6 speaker volumes +0x144, the scalar +0x114, the gain table +0x1E0 (96 floats) and the 3D-parameter table +0x480 (36 floats)) after each and leaves the
 * voice in the state of the louder one (a third run only when listener 0 wins, so the last run is always the winner). A voice of the 3D pass (0x9FE240) is only MARKED there
 * (mask 0x101 = the stock listener, which the 3D pass has always used). Risk, honestly: the mix is run 2 or 3 times per marked voice and frame (the doppler state of 0x9FE240 is not
 * touched: it is not part of the mix); the cost is measured by the regression slots, not by a profiler.
 * LAB `split snd probe 1`: the table of the last decisions (stock / listener 1 outputs and the winner) is kept for `split snd`. */
#define SND_PROBE_N 128
#define SND_MIX 0xA05F10u
static int snd_probe;
static int snd_rule;   /* 0 = a voice clearly nearer to the second human uses his listener (default); 1 = LAB: both listeners mixed, the louder kept (needs the mix hook) */
static void *snd_tramp_mix;
typedef struct { float spk, vol, tab, par; } snd_out;   /* the 6 speaker volumes +0x144, the scalar +0x114, the gain table +0x1E0 (96), the 3D-parameter table +0x480 (36) */
static struct { snd_out a, b; float d0, d1; int pick; unsigned stamp; } snd_pr[SND_PROBE_N];

static float snd_fsum(unsigned a, int n)   /* (a plain read of the voice object: the engine's own memory) */
{
    const volatile float *g = (const volatile float *)(size_t)a;
    float s = 0.f;
    for (int k = 0; k < n; k++) {
        float x = fabsf(g[k]);
        s += x < 1e6f ? x : 0.f;
    }
    return s;
}
static snd_out snd_read_out(unsigned v)
{
    snd_out o = {snd_fsum(v + 0x144, 6), snd_fsum(v + 0x114, 1), snd_fsum(v + 0x1E0, 96), snd_fsum(v + 0x480, 36)};
    return o;
}
static float snd_out_total(const snd_out *o) { return o->spk + o->vol + o->tab + o->par; }

typedef void (FC * snd_fn_t)(unsigned);

/* the 3D pass: the voice is marked as ours (mask 0x101 = listener 0 explicitly = what it always used); the choice is made in the mix */
static void FC wrap_snd3d(unsigned v)
{
    if (snd_on && snd_u1 && snd_l1_ok) {
        unsigned mode = ld32(v + 0xBC), cur = ld32(v + 0x130);
        if ((mode == 1 || mode == 2) && (cur == 0 || (cur & SND_MARK))) {
            unsigned want = SND_MARK | 1u;
            float p[3];
            if (snd_probe && snd_tramp_mix) {
                want = SND_MARK | 3u;   /* LAB probe: the 3D pass fills the per-listener data (distances) of BOTH listeners, so that the mix can be run against either (a valid A / B) */
            } else if (snd_rule == 0 && snd_voice_pos_fast(v, p)) {
                /* default rule: the second human's listener only for a voice CLEARLY nearer to him (more than 40 % nearer; 25 % hysteresis): between the two humans the
                 * stock listener stays (the live A / B numbers: with similar distances either listener can be the louder one; for a sound at his feet only his is) */
                float d0 = snd_dist_c(p, snd_c0), d1 = snd_dist_c(p, snd_c1);
                int l1 = (cur & 2) ? !(d1 > d0 * 0.75f) : (d1 < d0 * 0.6f);
                want = SND_MARK | (l1 ? 2u : 1u);
                if (l1)
                    n_snd_p1++;
                else
                    n_snd_p0++;
            } else if (snd_rule == 1 && cur)
                want = cur;   /* (the mix hook decides) */
            if (snd_probe && snd_tramp_mix && snd_rule == 1 && cur)
                want = SND_MARK | 3u;
            if (cur != want)
                *(volatile unsigned *)(size_t)(v + 0x130) = want;
        }
    }
    ((snd_fn_t)(size_t)snd_tramp)(v);
}

static void FC wrap_snd_mix(unsigned v)
{
    unsigned cur = ld32(v + 0x130);
    volatile unsigned *mk = (volatile unsigned *)(size_t)(v + 0x130);
    if (snd_on && snd_u1 && snd_l1_ok && (cur & SND_MARK) && (cur & 3) && (snd_rule == 1 || snd_probe)) {
        snd_fn_t mix = (snd_fn_t)(size_t)snd_tramp_mix;
        *mk = SND_MARK | 1u;
        mix(v);
        snd_out a = snd_read_out(v);
        *mk = SND_MARK | 2u;
        mix(v);
        snd_out b = snd_read_out(v);
        float ta = snd_out_total(&a), tb = snd_out_total(&b);
        int l1 = snd_rule == 1 ? ((cur & 3) == 2 ? (tb >= ta * 0.95f) : (tb > ta * 1.05f)) : 0;   /* (rule 1: listener 1 stays while it is not clearly quieter; rule 0 with the probe: only measures, the voice is left on the stock listener) */
        if (!l1) {
            *mk = SND_MARK | 1u;
            mix(v);   /* the last run is the winner's */
        }
        *mk = SND_MARK | (l1 ? 2u : (snd_probe ? 3u : 1u));
        if (snd_rule == 1) {
            if (l1)
                n_snd_p1++;
            else
                n_snd_p0++;
        }
        if (snd_probe) {
            unsigned s = snd_sys(), idx = s ? (v - s - SND_V0) / SND_VSTRIDE : SND_PROBE_N;
            if (idx < SND_PROBE_N && (ta > snd_out_total(&snd_pr[idx].a) || tb > snd_out_total(&snd_pr[idx].b))) {
                float p[3] = {0, 0, 0};
                int ok = snd_voice_pos_fast(v, p);
                snd_pr[idx].a = a, snd_pr[idx].b = b, snd_pr[idx].d0 = ok ? snd_dist_c(p, snd_c0) : -1.f, snd_pr[idx].d1 = ok ? snd_dist_c(p, snd_c1) : -1.f;
                snd_pr[idx].pick = l1, snd_pr[idx].stamp = GetTickCount();
            }
        }
        return;
    }
    ((snd_fn_t)(size_t)snd_tramp_mix)(v);
}

static void *snd_hook_at(unsigned target, const unsigned char *expect, int n, void *hook)
{
    unsigned char cur[8];
    if (!r1_safe_read((void *)(size_t)target, cur, (unsigned)n) || memcmp(cur, expect, (size_t)n)) {
        r1_log("split sound: the bytes at %08x are not those of the supported build: second listener NOT used", target);
        return NULL;
    }
    unsigned char *t = (unsigned char *)VirtualAlloc(NULL, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!t)
        return NULL;
    memcpy(t, cur, (size_t)n);
    t[n] = 0xE9;
    *(int *)(t + n + 1) = (int)((target + (unsigned)n) - (unsigned)(size_t)(t + n + 5));
    unsigned char patch[8];
    memset(patch, 0x90, sizeof patch);
    patch[0] = 0xE9;
    *(int *)(patch + 1) = (int)((unsigned)(size_t)hook - (target + 5));
    if (!wr(target, patch, (unsigned)n))
        return NULL;
    return t;
}

static void snd_hook(void)
{
    if (snd_state)
        return;
    static const unsigned char e3d[6] = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF0};
    void *t1 = snd_hook_at(SND_3D, e3d, 6, (void *)wrap_snd3d);
    if (!t1) {
        snd_state = -1;
        return;
    }
    snd_tramp = t1;
    snd_state = 1;
    r1_log("split sound: second listener hook in (3D pass 0x9FE240 -> %p)", (void *)wrap_snd3d);
}

/* LAB: the hook on the voice mix (0xA05F10), written only by `split snd rule 1` / `split snd probe 1` (the product rule does not need it). Returns 1 when it is in. */
static int snd_mix_hook(void)
{
    static int tried;
    static const unsigned char emix[5] = {0xA1, 0x34, 0x0A, 0x1E, 0x01};
    if (!tried) {
        tried = 1;
        snd_tramp_mix = snd_hook_at(SND_MIX, emix, 5, (void *)wrap_snd_mix);
        r1_log("split sound: lab hook on the voice mix 0xA05F10: %s", snd_tramp_mix ? "in" : "NOT written");
    }
    return snd_tramp_mix != NULL;
}

/* once per split pass (game thread): listener 1 from manager 1, the humans of the two listeners; mgr1 = 0 / u1 = 0 = whole view or no split */
static void snd_frame(unsigned mgr0, unsigned mgr1, unsigned u0, unsigned u1)
{
    static unsigned was_on;
    unsigned s = snd_sys();
    int want = snd_on && s && mgr0 && mgr1 && u0 && u1;
    if (want)
        snd_hook();
    if (want && snd_state == 1) {
        float l[16], l0[16];
        if (snd_matrix(mgr1, l)) {
            typedef unsigned char (TC * setl_fn)(void *, const float *, unsigned);
            memcpy(snd_l1, l, sizeof l);
            if (((setl_fn)(size_t)SND_SETL)((void *)(size_t)s, l, 1)) {
                snd_l1_ok = 1, n_snd_l1++;
            } else {
                snd_l1_ok = 0, n_snd_l1_bad++;
            }
        } else
            snd_l1_ok = 0;
        if (snd_matrix(mgr0, l0)) {   /* the check of the replay: slot 0 as the engine holds it */
            float e[16];
            if (r1_safe_read((void *)(size_t)(s + SND_LIS), e, sizeof e)) {
                float mx = 0;
                for (int i = 0; i < 16; i++)
                    mx = fmaxf(mx, fabsf(e[i] - l0[i]));
                snd_diff0 = mx;
            }
        }
        for (int i = 0; i < 3; i++)
            snd_c0[i] = rdf(u0 + 0x40u + 4u * (unsigned)i), snd_c1[i] = rdf(u1 + 0x40u + 4u * (unsigned)i);
        snd_u0 = u0, snd_u1 = u1;
        if (!was_on)
            r1_log("split sound: listener 1 = the second human's camera (manager %08x), voices go to the nearer human's listener", mgr1);
        was_on = 1;
    } else {
        snd_u0 = snd_u1 = 0;
        snd_l1_ok = 0;
        if (was_on)
            snd_clear_marks(snd_on ? "no split view" : "switched off");
        was_on = 0;
    }
}

static void snd_status(char *out, int size, int voices)
{
    unsigned s = snd_sys();
    int l = snprintf(out, (size_t)size, "split sound: %s, rule %d, hook %s, sSound %08x, listener 1 %s (%u written, %u refused), voices -> listener 0: %u picks / listener 1: %u picks, %u marks cleared, slot 0 replay max diff %.6f\n",
                     snd_on ? "ON (the fix)" : "OFF (stock: one listener)", snd_rule, snd_state == 1 ? "in" : snd_state < 0 ? "REFUSED" : "not written yet", s, snd_l1_ok ? "live" : "idle", n_snd_l1, n_snd_l1_bad,
                     n_snd_p0, n_snd_p1, n_snd_clear, snd_diff0);
    if (s && snd_probe && l < size) {   /* the A / B table of the probe: voices computed in the last 2 s */
        unsigned now = GetTickCount();
        for (int i = 0; i < SND_PROBE_N && l < size - 160; i++)
            if (snd_out_total(&snd_pr[i].a) > 0.f || snd_out_total(&snd_pr[i].b) > 0.f) {
                l += snprintf(out + l, (size_t)size - (size_t)l, "probe v%d: %ums ago, d0 %.0f d1 %.0f  [speakers vol table 3D] stock listener 0: %.3f %.3f %.3f %.3f | listener 1: %.3f %.3f %.3f %.3f  picked %d\n", i, now - snd_pr[i].stamp, snd_pr[i].d0, snd_pr[i].d1,
                              snd_pr[i].a.spk, snd_pr[i].a.vol, snd_pr[i].a.tab, snd_pr[i].a.par, snd_pr[i].b.spk, snd_pr[i].b.vol, snd_pr[i].b.tab, snd_pr[i].b.par, snd_pr[i].pick);
                memset(&snd_pr[i], 0, sizeof snd_pr[i]);   /* read once */
            }
    }
    if (!s || !voices || l >= size)
        return;
    unsigned n = rd32(s + SND_NV);
    l += snprintf(out + l, (size_t)size - (size_t)l, "mask(449D4) %u, %u voices; units %08x / %08x\n", rd32(s + 0x449D4u), n, snd_u0, snd_u1);
    for (unsigned i = 0; i < n && i < 128 && l < size - 200; i++) {
        unsigned v = s + SND_V0 + i * SND_VSTRIDE, mode = rd32(v + 0xBC);
        if (!mode)
            continue;
        float p[3] = {0, 0, 0}, g[96], sum = 0;
        int ok = snd_voice_pos(v, p);
        if (r1_safe_read((void *)(size_t)(v + 0x1E0), g, sizeof g))
            for (int k = 0; k < 96; k++)
                sum += fabsf(g[k]) < 1e6f ? fabsf(g[k]) : 0.f;
        if (!sum && !rd32(v + 0x130))   /* an idle voice (no gains, no mask): not listed */
            continue;
        unsigned u0 = snd_u0 ? snd_u0 : unit_by_slot(0), u1 = snd_u1 ? snd_u1 : unit_by_slot(1);
        l += snprintf(out + l, (size_t)size - (size_t)l, "v%u mode %u mask %03x state %u pos %s(%.0f,%.0f,%.0f) d0 %.0f d1 %.0f speakers %u gain sum %.3f\n", i, mode, rd32(v + 0x130), rd32(v + 0x64), ok ? "" : "? ", p[0], p[1], p[2],
                      ok && u0 ? snd_dist(p, u0) : -1.f, ok && u1 ? snd_dist(p, u1) : -1.f, rd32(v + 0xA0), sum);
    }
}
