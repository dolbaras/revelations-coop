/*
 * p2carry1_game.inc - included by world1_game.c after d2pnet_game.inc: rel029a item 6 (issue #3, "player 2's resources reset at every new episode").
 *   FACTS: the stock level start gives the first human the bag this PC's game holds for the player (the save's main bag: ammo and herbs carry on) and the other human the level's PARTNER SET
 *   (a fixed start kit per section: the stock game's AI partner). In an offline split game the second human is a real player: what he found and kept was lost at every section change.
 *   RULE (an offline split game only; a network game has two PCs with their own bags): while the second human plays (slot field 1, kind 1, alive, not Hunk, in a gameplay view) his reserve ammo
 *   (pack+0x40, 12 counts) and his herbs (pack+0xC8) are noted once a second. At the next SECTION CHANGE (the barrier's sect_start gives the new area; the same area again = a restart from a
 *   checkpoint, nothing is carried) and 3 s after the stock start has placed him, each count is raised to the noted one when the stock kit gave less (never lowered: the stock kit stays the
 *   minimum). Ammo through the pack's own vf11 (the bytes are checked as in bag1), herbs written directly. Guns, clips, grenades and custom parts are NOT carried (character guns differ per episode).
 *   A new game (area 91010100) and the title forget the note. `world set p2carry 0|1` (default 1), `world p2carry` = status, `world p2carry sec <hex area>` (LAB: as if that section started).
 */
#define P2C_SETTLE_MS 3000u

static volatile int f_p2carry = 1;
static struct {
    int have;                     /* a note exists */
    uint32_t ammo[BK_AMMO], herb;
    uint32_t cur_area, note_area; /* the running section / the section the note was taken in */
    uint32_t note_unit;           /* the unit it was read from */
    int pending;                  /* a section change happened: apply to the new unit when settled */
    uint32_t placed_ms, note_ms;
    unsigned notes, applies, sets_total, skipped;
} P2C;
static volatile uint32_t p2c_sect_area, p2c_sect_new;   /* written by the barrier thread without a lock, read by the pass */

void world_p2carry_section(unsigned area)   /* rolebarrier1_game.c sect_start: any section start on this PC (the raw area hash) */
{
    p2c_sect_area = area;
    p2c_sect_new = 1;
    bg_sect_serial++;   /* bare_pass (bag1_game.inc) looks at the humans' bags again */
}

static int p2c_gate(void) { return f_p2carry && !net1_session_active() && menu_split_armed(); }

static int p2c_pack(uint32_t u, uint32_t *pk)
{
    uint32_t p = u ? rd32(u + WH_U_BAG) : 0;
    if (p < 0x10000u || rd32(p) != BG_PACK_VT) return 0;
    *pk = p;
    return 1;
}

static void p2carry_pass(uint32_t now)
{
    if (p2c_sect_new) {   /* a section start on this PC */
        uint32_t area = p2c_sect_area;
        p2c_sect_new = 0;
        if ((area >> 24) != 0x91u) {   /* an episode title card / a cut area: nothing changes (the episodes are exactly where the carry is wanted); the real title drops the note below */
        } else if (area == 0x91010100u && P2C.cur_area != area) {   /* a new game */
            wlog("p2carry: section %08x is the first one of the game: nothing to carry", (unsigned)area);
            memset(&P2C, 0, sizeof P2C);
            P2C.cur_area = area;
        } else {
            area &= 0xFFFFFF00u;
            if (P2C.have && P2C.cur_area && area != P2C.cur_area) {
                P2C.pending = 1, P2C.placed_ms = 0;
                wlog("p2carry: section change %08x -> %08x: the second human's noted resources (ammo %u %u %u %u, herbs %u) wait for the new level", (unsigned)P2C.cur_area, (unsigned)area, (unsigned)P2C.ammo[0],
                     (unsigned)P2C.ammo[1], (unsigned)P2C.ammo[2], (unsigned)P2C.ammo[3], (unsigned)P2C.herb);
            }
            P2C.cur_area = area;
        }
    }
    static uint32_t last;
    if ((int32_t)(now - last) < 500) return;
    last = now;
    if (P2C.cur_area && rolebarrier_title_area()) {   /* back at the title: the next game (a Continue of another save, a new game) starts from the stock kits */
        wlog("p2carry: back at the title: the note of the second human's resources is dropped");
        memset(&P2C, 0, sizeof P2C);
        return;
    }
    if (!p2c_gate()) return;
    uint32_t root = rd32(SOLO_CAMROOT), vp0 = root ? rd32(root + 0x34) : 0, m0 = root ? rd32(root + 0xCE0) : 0, m1 = root ? rd32(root + 0xCE4) : 0;
    if (!vp0 || (vp0 != m0 && vp0 != m1)) return;   /* a cutscene / loading */
    uint32_t u = 0, pk = 0;
    if (!wh_player_by_slot(&MEM, 1, &u) || !u || rd32(u + WH_U_KIND) != 1 || wh_unit_class(&MEM, u) == HK_CLASS_HUNK || hk2_active() || !bg_unit_placed(u) || !p2c_pack(u, &pk)) {
        if (P2C.pending) P2C.placed_ms = 0;
        return;
    }
    if (rdf(u + 0xE38) <= 0.0f || (rd32(u + 0xE1C) & 1u)) return;   /* dead / down: the bag is the checkpoint's, not what he kept */
    if (P2C.pending) {
        if (u == P2C.note_unit) return;   /* still the old level's unit */
        if (!P2C.placed_ms) P2C.placed_ms = now ? now : 1;
        if (!bg_settled(P2C.placed_ms, now)) return;
        uint32_t vt = rd32(pk), af = vt == BG_PACK_VT ? rd32(vt + 4u * 11u) : 0;
        int ammo_ok = af == BG_PACK_AMMO_SET;
        for (unsigned i = 0; ammo_ok && i < sizeof bg_ammo_sig; i++) ammo_ok = rd8(af + i) == bg_ammo_sig[i];
        int sets = 0;
        uint32_t before[BK_AMMO], bh = rd32(pk + 0xC8);
        for (int i = 0; i < BK_AMMO; i++) {
            before[i] = rd32(pk + 0x40u + 4u * (unsigned)i);
            if (ammo_ok && P2C.ammo[i] > before[i] && P2C.ammo[i] < 1000u) ((bg_ammo_fn)(uintptr_t)af)((void *)(uintptr_t)pk, (unsigned)i, P2C.ammo[i]), sets++;
        }
        if (P2C.herb > bh && P2C.herb <= 99u) wr32(pk + 0xC8, P2C.herb), sets++;
        P2C.pending = 0, P2C.applies++, P2C.sets_total += (unsigned)sets, P2C.have = 0;   /* the note is replaced by the new level's own readings below */
        wlog("p2carry: the second human (unit %08x) of the new section: stock kit ammo %u %u %u %u, herbs %u; carried ammo %u %u %u %u, herbs %u -> %d count(s) raised (ammo %s): now ammo %u %u %u %u, herbs %u", (unsigned)u,
             (unsigned)before[0], (unsigned)before[1], (unsigned)before[2], (unsigned)before[3], (unsigned)bh, (unsigned)P2C.ammo[0], (unsigned)P2C.ammo[1], (unsigned)P2C.ammo[2], (unsigned)P2C.ammo[3],
             (unsigned)P2C.herb, sets, ammo_ok ? "stock vf11" : "NOT set: the pack's vf11 differs", (unsigned)rd32(pk + 0x40), (unsigned)rd32(pk + 0x44), (unsigned)rd32(pk + 0x48), (unsigned)rd32(pk + 0x4C),
             (unsigned)rd32(pk + 0xC8));
        return;
    }
    if (!P2C.cur_area) return;   /* the running section is not known yet (no sect_start seen) */
    for (int i = 0; i < BK_AMMO; i++) P2C.ammo[i] = rd32(pk + 0x40u + 4u * (unsigned)i);
    P2C.herb = rd32(pk + 0xC8), P2C.have = 1, P2C.note_area = P2C.cur_area, P2C.note_unit = u, P2C.note_ms = now, P2C.notes++;
}

static void p2carry_status(char *out, int size, const char *a2, const char *a3)
{
    unsigned a = 0;
    if (!strcmp(a2, "sec") && sscanf(a3, "%x", &a) == 1) world_p2carry_section(a);
    snprintf(out, (size_t)size,
             "world p2carry (p2carry1_game.inc, rel029a item 6): p2carry %d, gate %d (offline split game) | running section %08x | note %s (section %08x, unit %08x): ammo %u %u %u %u %u %u, herbs %u | pending %d, "
             "placed %s | notes %u, applies %u (counts raised %u)",
             f_p2carry, p2c_gate(), (unsigned)P2C.cur_area, P2C.have ? "yes" : "none", (unsigned)P2C.note_area, (unsigned)P2C.note_unit, (unsigned)P2C.ammo[0], (unsigned)P2C.ammo[1], (unsigned)P2C.ammo[2],
             (unsigned)P2C.ammo[3], (unsigned)P2C.ammo[4], (unsigned)P2C.ammo[5], (unsigned)P2C.herb, P2C.pending, P2C.placed_ms ? "yes" : "no", P2C.notes, P2C.applies, P2C.sets_total);
}
