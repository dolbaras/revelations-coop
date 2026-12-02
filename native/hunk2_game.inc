/*
 * hunk2_game.inc - included by world1_game.c after bag1_game.inc: HUNK for the second human in the story's SOLO PARTS (rel028d, queue items 13 / 13b).
 *
 * Where the story switches the partner off in the middle of a section (FsmSetEnablePartner(0): 1-3, 3-2, 4-1, 10-1, 10-2; notes\rel028d.md), the second human has nothing to play.
 * 0.2.0's Hunk in 2-2 is a class swap at the SECTION START (hunk1.h); here Hunk is made in the middle of the section, as an extra human unit:
 *   1. his resources are requested (the preload's two calls FUN_008A2CA0 / FUN_008A2C30 with his DTI, resource manager [0x11E00FC]) and waited for;
 *   2. the unit is created by the body of the engine's own level start (FUN_0042A730, per slot): DTI create, setKind, slot field, group 10 of sUnit, the arrangement entry (FUN_00467120);
 *   3. while the story's partner is off, Hunk takes slot field 1 (capture.c then binds him to the second pad by that field) and the switched-off partner is given slot field 2;
 *      Hunk stands next to the lead; when the story switches the partner on again, the slot fields are swapped back and Hunk is parked (no update, no draw, slot field 3).
 * The story's partner actions (FsmSetEnablePartner and its siblings) pick "the first player unit whose slot field is not the own slot": Hunk is hidden from that pick inside their hooks
 * (hk2_hide_begin / end: +0xF3C bit 7 for the length of the stock action).
 * Lab: `world hunk [status | prep | make | on | off | go | stop]`.
 */
#define HK2_UNIT_PTR 0x11E0184u      /* sUnit: [..] = the unit manager (groups at +0x20 + 0x18 * group) */
#define HK2_ARR_PTR 0x11695C4u       /* sArrange */
#define HK2_DTI_OF 0x8E1190u         /* cdecl(class id) -> DTI */
#define HK2_RES_EXISTS 0x8A2D60u     /* thiscall(sResource; dti) ret 4 -> al */
#define HK2_RES_A 0x8A2CA0u          /* thiscall(sResource; dti, 2) ret 8 -> handle (the preload's [+0x80 + 4 slot]) */
#define HK2_RES_B 0x8A2C30u          /* thiscall(sResource; dti, 2) ret 8 -> handle (the preload's [+0x78 + 4 slot]) */
#define HK2_SUNIT_PRE 0x8CB0E0u      /* thiscall(sUnit; unit) */
#define HK2_SUNIT_ADD 0x9B51D0u      /* thiscall(sUnit; group, unit, 0, 0) ret 0x10 */
#define HK2_SUNIT_FLAG 0x9B4F00u     /* thiscall(sUnit; unit, bit) ret 8 */
#define HK2_ARR_REG 0x467120u        /* thiscall(sArrange; unit, -1, -1, -1, 0, -1, -1) ret 0x1C */
#define HK2_SLOT_ACTIVE 1u
#define HK2_SLOT_PARTNER_OUT 2u
#define HK2_SLOT_PARKED 3u
typedef uint32_t (__attribute__((cdecl)) *hk2_c1_fn)(uint32_t);
typedef uint32_t (TC *hk2_t0_fn)(void *self);
typedef uint32_t (TC *hk2_t1_fn)(void *self, uint32_t a);
typedef uint32_t (TC *hk2_t2_fn)(void *self, uint32_t a, uint32_t b);
typedef uint32_t (TC *hk2_t4_fn)(void *self, uint32_t a, uint32_t b, uint32_t c, uint32_t d);
typedef uint32_t (TC *hk2_t7_fn)(void *self, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e, uint32_t f, uint32_t g);

enum { HK2_IDLE = 0, HK2_LOADING, HK2_READY, HK2_MADE, HK2_ACTIVE };
static struct {
    int want;                       /* (evaluated every pass) a solo part is on and Hunk is wanted */
    int st;
    uint32_t res[2];                /* the two resource handles (references held, see hk2_request) */
    uint32_t unit;                  /* the Hunk unit while it is in the player list */
    uint32_t partner;               /* the story's partner unit that gave up slot field 1 */
    uint32_t t_req, t_try;
    unsigned makes, ons, offs, fails;
    int enabled;                    /* switch `world hunk enable 0|1` (default on) */
    int sig_ok;                     /* -1 not checked */
    int autotrig;                   /* the partner's switch-off by the story wants Hunk by itself (default on; `world hunk auto 0|1`) */
    int force;                      /* LAB `world hunk go`: Hunk is wanted whatever the story does */
    int broken;                     /* creation failed three times: no Hunk, the split falls back to the whole view + strip */
    int said;                       /* the story's partner action just ran: 1 off, 0 on, -1 nothing (s1_unit hook word) */
    int hidden;                     /* Hunk's draw bit is cleared for a cutscene */
    int net;                        /* Hunk in a network session too (`world hunk net 0|1`) */
    uint32_t clear_since;           /* the partner's update + draw bits have both been clear since (gameplay view, both humans placed): a level that STARTS with the partner off (a Continue inside the solo part) */
    uint32_t clear_unit;
    uint32_t lead_ptr;              /* the lead's unit of the level instance seen last */
    s1_unit s1;                     /* is the story's partner (slot field 1 / 2) switched off? */
    uint32_t p22_area;              /* rel029a: the section the barrier says has just started in an offline split game (2-2 = 0x91020200: Parker waits in the dining room until the reunion) */
    uint32_t p22_off;               /* rel029a: Parker's unit while WE keep him switched off (the solo part of 2-2) */
    int p22_since_seen;             /* the reunion demo ran in this level instance */
    uint32_t pkind;                 /* rel029a: the kind (+0xE30) the switched-off partner had after its release, 0 = nothing to put back */
} hk2 = {0, HK2_IDLE, {0, 0}, 0, 0, 0, 0, 0, 0, 0, 0, 1, -1, 1, 0, 0, -1, 0, 1, 0, 0, 0};

static int hk2_active(void) { return hk2.st == HK2_ACTIVE && hk2.unit; }

static int hk2_sig_check(void)
{
    static const struct { uint32_t a; uint8_t b[8]; } sig[] = {
        {HK2_DTI_OF, {0x8B, 0x4C, 0x24, 0x04, 0x8B, 0xC1, 0x25, 0xFF}}, {HK2_RES_EXISTS, {0x8B, 0x44, 0x24, 0x04, 0x53, 0x56, 0x6A, 0x00}},
        {HK2_RES_A, {0x81, 0xEC, 0x08, 0x01, 0x00, 0x00, 0x8B, 0x84}}, {HK2_RES_B, {0x8B, 0x44, 0x24, 0x04, 0x56, 0x6A, 0x00, 0x8B}},
        {HK2_SUNIT_PRE, {0x56, 0x57, 0x8B, 0x7C, 0x24, 0x0C, 0x8B, 0xF1}}, {HK2_SUNIT_ADD, {0x56, 0x8B, 0x74, 0x24, 0x0C, 0x57, 0x8B, 0xF9}},
        {HK2_SUNIT_FLAG, {0x83, 0xEC, 0x0C, 0x56, 0x8B, 0x74, 0x24, 0x14}}, {HK2_ARR_REG, {0x55, 0x57, 0x8B, 0xF9, 0x85, 0xFF, 0x74, 0x05}},
    };
    if (hk2.sig_ok >= 0) return hk2.sig_ok;
    hk2.sig_ok = 1;
    for (unsigned i = 0; i < sizeof sig / sizeof sig[0]; i++)
        for (unsigned k = 0; k < 8; k++)
            if (rd8(sig[i].a + k) != sig[i].b[k]) {
                hk2.sig_ok = 0;
                wlog("hunk2: the engine function %08x differs from the supported build (byte %u): no Hunk in the solo parts", (unsigned)sig[i].a, k);
                return 0;
            }
    return 1;
}

/* the sPlayer list holds this unit */
static int hk2_listed(uint32_t unit)
{
    uint32_t sp = rd32(WH_SPLAYER_PTR);
    if (!unit || !sp) return 0;
    uint32_t head = rd32(sp + 0x30), endp = rd32(sp + 0x34);
    for (int guard = 0; head && head != endp && guard < 40; guard++, head = rd32(head + 8))
        if (rd32(head + 0x10) == unit) return 1;
    return 0;
}

/* the resources of the class, once (the handles are kept: the engine unloads a resource nobody holds; a loaded flag that goes back to 0 = requested again) */
static int hk2_request(void)
{
    uint32_t sres = rd32(BG_SRES);
    if (!sres || !hk2_sig_check()) return 0;
    ops_enter();
    uint32_t dti = ((hk2_c1_fn)(uintptr_t)HK2_DTI_OF)(HK_CLASS_HUNK);
    int ok = dti != 0 && dti != 0xCDCDCDCDu && (((hk2_t1_fn)(uintptr_t)HK2_RES_EXISTS)((void *)(uintptr_t)sres, dti) & 0xFFu) != 0;
    if (ok) {   /* always asked again (idempotent: the manager hands out the loaded resource and counts one more reference; an old handle is never trusted across a level) */
        hk2.res[0] = ((hk2_t2_fn)(uintptr_t)HK2_RES_A)((void *)(uintptr_t)sres, dti, 2);
        hk2.res[1] = ((hk2_t2_fn)(uintptr_t)HK2_RES_B)((void *)(uintptr_t)sres, dti, 2);
    }

    ops_leave();
    if (!ok) wlog("hunk2: Hunk's resource archive (class %08x, dti %08x) is not there: no Hunk", (unsigned)HK_CLASS_HUNK, (unsigned)dti);
    hk2.t_req = GetTickCount();
    return ok;
}
/* 0 = not yet, 1 = both loaded */
static int hk2_loaded(void)
{
    for (int i = 0; i < 2; i++)
        if (!hk2.res[i] || hk2.res[i] < 0x10000u || !(rd8(hk2.res[i] + 0x50) & 1)) return 0;
    return 1;
}

/* the slot loop body of FUN_0042A730 for one extra human: nothing of the pair is touched */
static uint32_t hk2_create(void)
{
    uint32_t sunit = rd32(HK2_UNIT_PTR), sarr = rd32(HK2_ARR_PTR);
    if (!sunit || !sarr || !hk2_sig_check()) return 0;
    uint32_t unit = 0;
    ops_enter();
    uint32_t dti = ((hk2_c1_fn)(uintptr_t)HK2_DTI_OF)(HK_CLASS_HUNK);
    if (dti && dti != 0xCDCDCDCDu) {
        uint32_t vt = rd32(dti), mk = vt ? rd32(vt + 4) : 0;
        unit = mk ? ((hk2_t0_fn)(uintptr_t)mk)((void *)(uintptr_t)dti) : 0;
    }
    if (unit > 0x10000u) {
        uint32_t uvt = rd32(unit), sk = uvt ? rd32(uvt + 0xF0) : 0;
        if (sk) ((hk2_t1_fn)(uintptr_t)sk)((void *)(uintptr_t)unit, 2);   /* the AI partner's kind; capture makes him the second pad's human */
        wr32(unit + 0xE2C, HK2_SLOT_PARKED);
        wr32(unit + 0xE7C, 0);   /* FUN_006C9FC0(0) */
        wr32(unit + 0xE1C, rd32(unit + 0xE1C) | 0x80);
        ((hk2_t1_fn)(uintptr_t)HK2_SUNIT_PRE)((void *)(uintptr_t)sunit, unit);
        ((hk2_t4_fn)(uintptr_t)HK2_SUNIT_ADD)((void *)(uintptr_t)sunit, 10, unit, 0, 0);
        wr32(unit + 0xC, rd32(unit + 0xC) & 0xFFFFFBFFu);
        uint32_t mo = rd32(unit + 0xE88);
        if (mo) wr8(mo + 0xB8, 0);
        ((hk2_t2_fn)(uintptr_t)HK2_SUNIT_FLAG)((void *)(uintptr_t)sunit, unit, 0x11);
        ((hk2_t2_fn)(uintptr_t)HK2_SUNIT_FLAG)((void *)(uintptr_t)sunit, unit, 0x19);
        ((hk2_t7_fn)(uintptr_t)HK2_ARR_REG)((void *)(uintptr_t)sarr, unit, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0, 0xFFFFFFFFu, 0xFFFFFFFFu);
    }
    ops_leave();
    wlog("hunk2: created Hunk unit %08x (dti %08x): slot field %u, flags %08x, kind %u, in the player list: %s", (unsigned)unit, (unsigned)dti, unit ? rd32(unit + 0xE2C) : 0, unit ? rd32(unit + 0xC) : 0,
         unit ? rd32(unit + WH_U_KIND) : 0, hk2_listed(unit) ? "yes" : "NO");
    return unit > 0x10000u ? unit : 0;
}

/* the story's partner actions must not pick Hunk (first player unit whose slot field is not the own slot): +0xF3C bit 7 is the pick's exclusion for the length of the call */
static int hk2_hide_begin(void)
{
    if (!hk2.unit || !hk2_listed(hk2.unit)) return 0;
    uint32_t f = rd32(hk2.unit + 0xF3C);
    if (f & 0x80u) return 0;
    wr32(hk2.unit + 0xF3C, f | 0x80u);
    return 1;
}
static void hk2_hide_end(int on)
{
    if (on && hk2.unit && hk2_listed(hk2.unit)) wr32(hk2.unit + 0xF3C, rd32(hk2.unit + 0xF3C) & ~0x80u);
}

static void hk2_deactivate(const char *why);
static void hk2_pass(uint32_t now);
/* rel029a (item 11, the pistol hanging in the air): the weapon units of a parked Hunk. The stock FsmSetEnablePartner(0) switches the partner's weapon units off together with him (live 2026-12-02 r29p5:
 * the switched-off Parker's pistol has update + draw bits 0xC00 clear, flags 000f407a); the parking here cleared only Hunk's own bits (000f4052) and his CURRENT weapon unit stayed update + draw ON
 * (800f4c7a): a pistol of a body that is not there. Hidden at the park, put back at the activation. */
static uint32_t hk2_wp[16], hk2_wp_fl[16];
static int hk2_wp_n;
static void hk2_weapons_hide(uint32_t hu)
{
    uint32_t pack = rd32(hu + 0xFE8u);
    hk2_wp_n = 0;
    if (!pack) return;
    for (int i = 0; i < 16; i++) {
        uint32_t wp = rd32(pack + 4u + 4u * (uint32_t)i), fl;
        if (wp < 0x10000u || rd32(wp + 0x30u) != hu) continue;
        int dup = 0;
        for (int k = 0; k < hk2_wp_n; k++)
            if (hk2_wp[k] == wp) dup = 1;
        fl = rd32(wp + 0xCu);
        if (dup || !(fl & 0xC00u) || hk2_wp_n >= 16) continue;
        hk2_wp[hk2_wp_n] = wp, hk2_wp_fl[hk2_wp_n++] = fl;
        wr32(wp + 0xCu, fl & ~0xC00u);
    }
    if (hk2_wp_n) wlog("hunk2: the parked Hunk's %d weapon unit(s) (first %08x, flags %08x) are switched off with him (the stock does it for the story's switched-off partner)", hk2_wp_n, (unsigned)hk2_wp[0], (unsigned)hk2_wp_fl[0]);
}
static void hk2_weapons_show(uint32_t hu)
{
    for (int k = 0; k < hk2_wp_n; k++) {
        uint32_t wp = hk2_wp[k];
        if (rd32(wp + 0x30u) == hu) wr32(wp + 0xCu, rd32(wp + 0xCu) | (hk2_wp_fl[k] & 0xC00u));
    }
    if (hk2_wp_n) wlog("hunk2: Hunk's %d weapon unit(s) are back in play with him", hk2_wp_n);
    hk2_wp_n = 0;
}
/* the story's FsmSetEnablePartner(on) is about to run (hook_enpart, a network session or `world apply`): on = the partner is back: the slot fields go back BEFORE the stock action picks him */
static void hk2_story_partner(int on)
{
    if (on == 1) hk2_deactivate("the story switches the partner on");
}
/* ... and has run: the partner is off now (flags) or on: evaluated at once, so that Hunk stands there in the same frame (no pass with the solo state) */
static void hk2_story_partner_after(int on)
{
    if (on < 0) return;
    hk2.said = on ? 0 : 1;
    hk2_pass(GetTickCount());
}

static void said_p22_log(uint32_t pu)
{
    wlog("hunk2: 2-2 solo part (Parker waits in the dining room until the reunion): Parker (unit %08x) is switched off like the story's FsmSetEnablePartner(0) does", (unsigned)pu);
}

static void hk2_unit_place(uint32_t u, uint32_t near_unit)

{
    float pp[3] = {rdf(near_unit + WH_U_POS) + 70.0f, rdf(near_unit + WH_U_POS + 4), rdf(near_unit + WH_U_POS + 8) + 70.0f}, zero = 0;
    uint32_t mo = rd32(u + 0xE88);
    if (mo) wr8(mo + 0x2B4, 1);   /* the move object's teleport byte */
    wr(u + WH_U_POS, pp, 12);
    wr(u + 0x4C, &zero, 4);
    if (mo) wrf(mo + 0x2B8, 0.0f);
}

/* Hunk takes slot field 1; the story's partner (switched off) slot field 2 */
static int hk2_activate(void)
{
    uint32_t lead = 0, partner = 0;
    wh_player_by_slot(&MEM, 0, &lead);
    wh_player_by_slot(&MEM, 1, &partner);
    if (!lead || !partner || partner == hk2.unit || !hk2.unit || !hk2_listed(hk2.unit)) return 0;
    hk2.partner = partner;
    wr32(partner + 0xE2C, HK2_SLOT_PARTNER_OUT);
    capture_release_unit(partner);   /* rel029a: a taken-over (kind 1) partner that is switched off blocks the action manager while Hunk's pad is read (Hunk could not open doors): back to the AI partner it was */
    hk2.pkind = 0;
    if (rd32(partner + 0xE30) != 2u) {   /* a network guest's partner is a human unit (kind 1) the capture gives back as kind 1: the action manager still stops for it, make it the AI partner it is while it is off */
        hk2.pkind = rd32(partner + 0xE30);
        wr32(partner + 0xE30, 2u);
    }
    wr32(hk2.unit + 0xE2C, HK2_SLOT_ACTIVE);
    wr32(hk2.unit + 0xC, rd32(hk2.unit + 0xC) | 0xC00u);
    hk2_weapons_show(hk2.unit);   /* rel029a item 11 */
    hk2_unit_place(hk2.unit, lead);
    hk2.st = HK2_ACTIVE, hk2.ons++;
    wlog("hunk2: ACTIVE: Hunk (unit %08x, flags %08x, kind %u) holds slot field 1 next to the lead (unit %08x); the story's partner (unit %08x, flags %08x) now has slot field 2", (unsigned)hk2.unit,
         (unsigned)rd32(hk2.unit + 0xC), rd32(hk2.unit + WH_U_KIND), (unsigned)lead, (unsigned)partner, (unsigned)rd32(partner + 0xC));
    return 1;
}

/* the partner is back: slot fields back, Hunk parked (not updated, not drawn) */
static void hk2_deactivate(const char *why)
{
    if (hk2.st != HK2_ACTIVE) return;
    uint32_t hu = hk2.unit, pa = hk2.partner;
    if (hu && hk2_listed(hu)) {
        wr32(hu + 0xE2C, HK2_SLOT_PARKED);
        wr32(hu + 0xC, rd32(hu + 0xC) & ~0xC00u);
        hk2_weapons_hide(hu);   /* rel029a item 11 */
        capture_release_unit(hu);   /* rel029a: the parked Hunk must not stay a taken-over (kind 1) unit that blocks the action manager for the lead ("the last door Jill cannot open" after the rejoin) */
    }
    if (pa && hk2_listed(pa) && hk2.pkind) wr32(pa + 0xE30, hk2.pkind);
    hk2.pkind = 0;
    if (pa && hk2_listed(pa)) wr32(pa + 0xE2C, HK2_SLOT_ACTIVE);
    hk2.st = HK2_MADE, hk2.offs++, hk2.hidden = 0;

    wlog("hunk2: Hunk parked (%s): slot fields back (partner unit %08x = 1, Hunk unit %08x = 3)", why, (unsigned)pa, (unsigned)hu);
}

static int hk2_gameplay_view(void)
{
    uint32_t root = rd32(SOLO_CAMROOT), vp0 = root ? rd32(root + 0x34) : 0, m0 = root ? rd32(root + 0xCE0) : 0, m1 = root ? rd32(root + 0xCE4) : 0;
    return vp0 && (vp0 == m0 || vp0 == m1);
}
/* where Hunk is given: an offline split game (two humans on this PC) and a network session (`world hunk net 0` = off; lab pair n28d1 1-3: both PCs, the story's own call on both) */

static int hk2_gate(void) { return net1_session_active() ? hk2.net : menu_split_armed(); }
/* split.c: 1 = the solo part has a second human coming (Hunk), the split screen stays up (no whole view, no strip) */
/* REV1_LAB_HUNK=0 (the switch of the 2-2 Hunk) also switches this one off: read once */
static int hk2_env_off(void)
{
    static int off = -1;
    if (off < 0) {
        const char *v = getenv("REV1_LAB_HUNK");
        off = v && v[0] == '0';
        if (off) wlog("hunk2: REV1_LAB_HUNK=0: no Hunk in the solo parts either");
    }
    return off;
}
int hunk2_covers(void) { return hk2.enabled && hk2.autotrig && !hk2.broken && !hk2_env_off() && hk2_sig_check() && hk2_gate(); }

/* ---- rel029a: the Guest Cabin (2-2, 91020200). In the stock game Parker waits (ThinkOff) in the dining room, a stage of his own 4300 units away, while Jill explores the cabin alone; the story's
 * `gouryuu` zone then starts the reunion demo demo\d0\22_048_0 (22_04_event_s103_ep n22 -> n9) which places Parker (the unit the story registers by his DTI, PcsMainSetCharacter) and sets scenario flag
 * 8739 (n2). 0.2.0 wrote the persisted HUNK class into slot 1 for the whole section: there was NO Parker unit at all, the reunion had nobody to meet (issue #3: "Parker does not appear in the dining
 * room", softlock). Now, in an offline split game, the second human is Hunk only for the solo part: Parker stays a real unit, switched off like the story's FsmSetEnablePartner(0) does (update + draw bits),
 * which wakes the mid-section Hunk of rel028d (the partner is off); the reunion demo (or scenario flag 8739) switches Parker on again and Hunk is parked: the second human is Parker from the demo on. */
#define HK2_AREA_22 0x91020200u
#define HK2_FLAG_REUNION 8739u
#define HK2_FLAGGET 0x721E30u
static int hk2_flag(uint32_t id)   /* the scenario flag, also without the story hooks (an offline split game installs none); -1 = unknown */
{
    int v = flag_get(id);
    if (v >= 0) return v;
    uint32_t mgr = rd32(WH_FLAGMGR_PTR);
    static const uint8_t sig[8] = {0x56, 0x8B, 0xF1, 0x57, 0x85, 0xF6, 0x74, 0x05};
    if (!mgr) return -1;
    for (unsigned k = 0; k < 8; k++)
        if (rd8(HK2_FLAGGET + k) != sig[k]) return -1;
    return (int)(((flagget_fn)(uintptr_t)HK2_FLAGGET)((void *)(uintptr_t)mgr, id) & 0xFF);
}
extern int split_demo_running(const char *sub);
static volatile uint32_t hk2_sect_area, hk2_sect_new;   /* written by the barrier thread without a lock, read by the pass */
void world_hunk_section(unsigned area)   /* rolebarrier1_game.c sect_start: the section of an offline split game that just started (0 = not an offline split game / back at the title) */
{
    hk2_sect_area = area;
    hk2_sect_new = 1;
    wlog("hunk2: section %08x started in %s", (unsigned)area, area ? "an offline split game" : "a session / not a split game");
}
/* is Parker's solo part of 2-2 on (offline split game)? */
static int hk2_p22_solo(void)
{
    if (hk2.p22_area != HK2_AREA_22 || net1_session_active() || !menu_split_armed() || !hk2.enabled || hk2.broken || hk2_env_off() || !hk2_sig_check()) return 0;
    if (split_demo_running("22_048_0")) hk2.p22_since_seen = 1;
    if (hk2.p22_since_seen) return 0;
    int f = hk2_flag(HK2_FLAG_REUNION);
    return f == 0;   /* unknown (-1) = not touched: the old 0.2.8 behaviour cannot be told apart, so no Hunk */
}

/* once per pass (model lock held), from world_frame; also right after the story's partner action */
static void hk2_pass(uint32_t now)
{
    if (hk2.st >= HK2_MADE && (!hk2.unit || !hk2_listed(hk2.unit))) {   /* the level went away: units are new */
        wlog("hunk2: the Hunk unit %08x is gone (level change): state reset", (unsigned)hk2.unit);
        hk2.st = HK2_IDLE, hk2.unit = 0, hk2.partner = 0, hk2.hidden = 0;
    }
    if (hk2.st == HK2_ACTIVE && (!hk2.partner || !hk2_listed(hk2.partner))) hk2_deactivate("the partner unit is gone");
    {   /* a new level instance (the lead unit is new): a request / handles of the old one are not trusted */
        uint32_t l0 = 0;
        wh_player_by_slot(&MEM, 0, &l0);
        if (l0 && l0 != hk2.lead_ptr) {
            if (hk2.st == HK2_LOADING || hk2.st == HK2_READY) hk2.st = HK2_IDLE;
            hk2.lead_ptr = l0;
        }
    }
    /* the story's partner: slot field 1 (Parker), or the unit that gave the field up while Hunk holds it */
    uint32_t partner = 0;
    if (hk2.st == HK2_ACTIVE) partner = hk2.partner;
    else wh_player_by_slot(&MEM, 1, &partner);
    if (partner == hk2.unit) partner = 0;
    if (hk2_sect_new) {
        hk2_sect_new = 0;
        if (hk2.p22_area != hk2_sect_area) hk2.p22_area = hk2_sect_area, hk2.p22_since_seen = 0, hk2.p22_off = 0;
    }
    {   /* rel029a: 2-2: Parker is "away" until the reunion: his bits are cleared like FsmSetEnablePartner(0) does, set again when the reunion starts */
        int solo22 = hk2_p22_solo();
        uint32_t pu = partner;
        if (solo22 && pu && !hk2.p22_off && hk2_gameplay_view()) {
            uint32_t l0 = 0;
            wh_player_by_slot(&MEM, 0, &l0);
            if (l0 && bg_unit_placed(l0) && bg_unit_placed(pu)) {
                wr32(pu + 0xC, rd32(pu + 0xC) & ~S1_UNIT_ON);
                hk2.p22_off = pu;
                hk2.said = 1, said_p22_log(pu);
            }
        } else if (!solo22 && hk2.p22_off) {
            uint32_t po = hk2.p22_off;
            hk2.p22_off = 0;
            if (hk2_listed(po)) {
                wr32(po + 0xC, rd32(po + 0xC) | S1_UNIT_ON);
                wlog("hunk2: 2-2: the reunion has started: Parker (unit %08x) is switched on again (flags %08x), Hunk steps out", (unsigned)po, (unsigned)rd32(po + 0xC));
                hk2.said = 0;
            }
        }
        if (hk2.p22_off && !hk2_listed(hk2.p22_off)) hk2.p22_off = 0;
    }
    int said = hk2.said;
    hk2.said = -1;
    if (s1_unit_step(&hk2.s1, partner, partner ? rd32(partner + 0xC) : 0, said, now) && hk2.s1.off)
        wlog("hunk2: the story's partner (unit %08x) is switched off: a solo part (Hunk %s)", (unsigned)partner, hk2.autotrig && hk2.enabled && !hk2.broken && hk2_gate() ? "will be made" : "is not given here");
    /* a partner that was never seen on (the level started with the story's switch-off already done: a Continue inside the solo part) is off after 1.5 s of both bits clear in gameplay */
    int off = hk2.s1.off;
    if (partner && !off) {
        uint32_t f = rd32(partner + 0xC), lead0 = 0;
        wh_player_by_slot(&MEM, 0, &lead0);
        if ((f & S1_UNIT_ON) == 0 && lead0 && bg_unit_placed(lead0) && bg_unit_placed(partner) && hk2_gameplay_view()) {
            if (hk2.clear_unit != partner) hk2.clear_unit = partner, hk2.clear_since = now ? now : 1;
            else if ((int32_t)(now - hk2.clear_since) >= 1500) off = 1;
        } else hk2.clear_unit = 0;
    } else hk2.clear_unit = 0;
    if (hk2.st == HK2_ACTIVE && partner && (rd32(partner + 0xC) & S1_UNIT_ON) == 0) off = 1;   /* once Hunk is in, a cutscene does not end the part: only the story's switch-on does */
    hk2.want = hk2.enabled && !hk2.broken && !hk2_env_off() && (hk2.force || (hk2.autotrig && off && hk2_gate()));



    if (!hk2.want) {
        if (hk2.st == HK2_ACTIVE) hk2_deactivate(hk2.s1.off ? "no longer wanted" : "the story's partner is back");
        return;
    }
    uint32_t lead = 0;
    wh_player_by_slot(&MEM, 0, &lead);
    if (!lead || !bg_unit_placed(lead)) return;
    if (hk2.st == HK2_ACTIVE && hk2.partner && hk2_listed(hk2.partner) && rd32(hk2.partner + 0xE30) != 2u) {   /* rel029a: the story gives the switched-off partner kind 1 back (ThinkOff end of a scene, setKind caller 0x770AEF, seen after the first door of 1-3): the action manager would stop for Hunk again */
        static int said_kind;
        if (said_kind++ < 6) wlog("hunk2: the story set kind %u on the switched-off partner (unit %08x): kind 2 again", (unsigned)rd32(hk2.partner + 0xE30), (unsigned)hk2.partner);
        wr32(hk2.partner + 0xE30, 2u);
    }
    if (hk2.st == HK2_ACTIVE) {   /* a cutscene shows no extra man: the draw bit is off for its length */
        int gv = hk2_gameplay_view();
        if (!gv && !hk2.hidden) wr32(hk2.unit + 0xC, rd32(hk2.unit + 0xC) & ~0x800u), hk2.hidden = 1;
        else if (gv && hk2.hidden) wr32(hk2.unit + 0xC, rd32(hk2.unit + 0xC) | 0x800u), hk2.hidden = 0;
        return;
    }
    if (hk2.st == HK2_IDLE || hk2.st == HK2_LOADING) {
        if (hk2.st == HK2_IDLE || (int32_t)(now - hk2.t_try) > 2000) {
            hk2.t_try = now;
            if (!hk2_request()) { if (++hk2.fails >= 3) hk2.broken = 1; return; }
            hk2.st = HK2_LOADING;
        }
        if (hk2_loaded()) hk2.st = HK2_READY, wlog("hunk2: Hunk's resources are loaded (%u ms): handles %08x %08x", (unsigned)(now - hk2.t_req), (unsigned)hk2.res[0], (unsigned)hk2.res[1]);
        else return;
    }
    if (hk2.st == HK2_READY) {
        uint32_t u = hk2_create();
        if (!u) { if (++hk2.fails >= 3) hk2.broken = 1, wlog("hunk2: creation failed 3 times: no Hunk (the split falls back to the whole view)"); hk2.st = HK2_IDLE; return; }
        hk2.unit = u, hk2.st = HK2_MADE, hk2.makes++;
    }
    if (hk2.st == HK2_MADE && hk2_gameplay_view()) hk2_activate();
}

static void hk2_status(char *out, int size)
{
    static const char *const nm[] = {"idle", "loading", "ready", "made (parked)", "ACTIVE"};
    uint32_t u = hk2.unit;
    snprintf(out, (size_t)size, "hunk2: %s, want %d (force %d, story's partner %s), enabled %d auto %d gate %d broken %d, signatures %s; handles %08x/%08x (flags %02x/%02x); Hunk unit %08x (slot field %u, flags %08x, kind %u, hp %.0f), partner unit %08x (slot field %u, flags %08x); makes %u on %u off %u fails %u",
             nm[hk2.st], hk2.want, hk2.force, hk2.s1.off ? "OFF" : "in play", hk2.enabled, hk2.autotrig, hk2_gate(), hk2.broken, hk2.sig_ok < 0 ? "?" : hk2.sig_ok ? "ok" : "DIFFER", (unsigned)hk2.res[0], (unsigned)hk2.res[1],
             hk2.res[0] ? rd8(hk2.res[0] + 0x50) : 0, hk2.res[1] ? rd8(hk2.res[1] + 0x50) : 0, (unsigned)u,
             u ? rd32(u + 0xE2C) : 0, u ? (unsigned)rd32(u + 0xC) : 0, u ? rd32(u + WH_U_KIND) : 0, u ? rdf(u + 0xE38) : 0.0f, (unsigned)hk2.partner, hk2.partner ? rd32(hk2.partner + 0xE2C) : 0,
             hk2.partner ? (unsigned)rd32(hk2.partner + 0xC) : 0, hk2.makes, hk2.ons, hk2.offs, hk2.fails);
}

/* console: world hunk [status | go | stop | enable 0|1 | auto 0|1] (LAB) */
static void hk2_cmd(const char *a2, const char *a3, char *out, int size)
{
    if (!strcmp(a2, "go")) hk2.force = 1, hk2.t_try = 0, hk2.broken = 0, hk2.fails = 0;
    else if (!strcmp(a2, "stop")) hk2.force = 0;
    else if (!strcmp(a2, "enable") && (a3[0] == '0' || a3[0] == '1')) hk2.enabled = a3[0] == '1';
    else if (!strcmp(a2, "auto") && (a3[0] == '0' || a3[0] == '1')) hk2.autotrig = a3[0] == '1';
    else if (!strcmp(a2, "net") && (a3[0] == '0' || a3[0] == '1')) hk2.net = a3[0] == '1';
    else if (!strcmp(a2, "p22")) world_hunk_section((unsigned)strtoul(a3[0] ? a3 : "0", NULL, 16));   /* LAB: as if an offline split game had started this section (91020200 = the 2-2 solo part of Hunk) */
    else if (!strcmp(a2, "resets1")) memset(&hk2.s1, 0, sizeof hk2.s1), hk2.clear_unit = 0;   /* LAB: forget that the partner was ever seen on (a level that starts with him off) */


    hk2_status(out, size);
}
