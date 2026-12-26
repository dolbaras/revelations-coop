/*
 * capture.c - the second human of Revelations 1 (see capture.h for the model and the API).
 *
 * Findings it is built on (notes\stage3.md, proven live on build 13298487):
 *   - every pad reader of the game indexes by the CURRENT slot sGamePad+0x870 (0 in play); PadData[k] is built by FUN_0088A470 from the raw pad of the current
 *     slot, so the builder is wrapped to build PadData[k] from pad k (padfix),
 *   - everything a character does in its frame is called from the sUnit group loop through three shared uCharaBase phase dispatchers (vtable slots 8, 9, 10 =
 *     0x6CCAB0, 0x6C9C30, 0x6C9C10); wrapping them with "+0x870 = the character's pad slot" covers the character, its weapon units (owner = unit+0x30) and
 *     everything they call, without knowing which function reads which button,
 *   - the upper-body state machine (aim, fire, reload, melee, weapon change) is ticked by a uCallThink unit of its own (phase 0x6C9800, uCallThink+0x30 = the
 *     machine's owner object), wrapped the same way; the machine also has a control mode of its own ([uCallThink+0x34]: 1 human, 2 AI) that must be 1,
 *   - control type [[unit+0xE80]+0x38]+0x34 and kind unit+0xE30 are 1 for a human,
 *   - the own slot FUN_0087E1B0 decides who the engine creates as the human, whose HUD is drawn and whose doors react; the camera target is
 *     [[camroot]+0xCE0]+0x74/+0x78.
 * No Raid code is touched: the module refuses to run (and removes its hooks) while the game mode is not 0 or a Raid session is on.
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "r1.h"
#include "capture.h"
#include "capkeep1.h"
#include "kbskip1.h"
#include "aimgate1.h"
#include "interact1.h"
#include "elist1.h"

#define TC __attribute__((thiscall))
#define FC __attribute__((fastcall))

static capture_addr_t AD = {0x11E0388u, 0x1169394u, 0x1169108u, 0x1169398u, 0x11E00B8u, 0x88A470u, 0x6CCAB0u, 0x6C9C30u, 0x6C9C10u, 0x6C9800u, 0x87E1B0u, 0x116C3E4u};

void capture_test_set_addrs(const capture_addr_t *a) { AD = *a; }

/* ---- memory helpers ---- */
static unsigned rd32(unsigned a)
{
    unsigned v = 0;
    r1_safe_read((void *)a, &v, 4);
    return v;
}
static int wr(unsigned a, const void *p, unsigned n)
{
    SIZE_T got = 0;
    return WriteProcessMemory(GetCurrentProcess(), (void *)a, p, n, &got) && got == n;
}
static int wr32(unsigned a, unsigned v) { return wr(a, &v, 4); }
static int wr8(unsigned a, unsigned char v) { return wr(a, &v, 1); }
static unsigned gp(void) { return *(volatile unsigned *)AD.gamepad_ptr; }
static unsigned ctl_obj_of(unsigned unit) { return rd32(rd32(unit + 0xE80) + 0x38); }

static int is_player_class(unsigned unit)
{
    char cn[96];
    return unit > 0x10000 && classes_object_name(unit, cn, sizeof cn) && !strncmp(cn, "uPl<", 4);
}

/* ---- inline hooks (installed and removed on the game thread, whole patch written once) ---- */
typedef struct {
    unsigned target;
    int n;
    unsigned char orig[16];
    void *tramp;
    int on;
} hk_t;

static int hook_install(hk_t *h, unsigned target, const unsigned char *expect, int n, void *hook)
{
    unsigned char cur[16], patch[16];
    if (!r1_safe_read((void *)target, cur, (unsigned)n) || memcmp(cur, expect, (size_t)n) != 0) {
        r1_log("capture: bytes at %08x differ from the supported build, not patching", target);
        return 0;
    }
    if (!h->tramp) {   /* one trampoline per hook for the life of the process (removing and re-adding reuses it) */
        h->tramp = VirtualAlloc(NULL, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        if (!h->tramp)
            return 0;
        unsigned char *t = (unsigned char *)h->tramp;
        memcpy(t, cur, (size_t)n);
        t[n] = 0xE9;
        *(int *)(t + n + 1) = (int)((target + (unsigned)n) - (unsigned)(t + n + 5));
    }
    memset(patch, 0x90, sizeof patch);
    patch[0] = 0xE9;
    *(int *)(patch + 1) = (int)((unsigned)hook - (target + 5));
    DWORD old;
    if (!VirtualProtect((void *)target, (SIZE_T)n, PAGE_EXECUTE_READWRITE, &old))
        return 0;
    memcpy(h->orig, cur, (size_t)n);
    memcpy((void *)target, patch, (size_t)n);
    VirtualProtect((void *)target, (SIZE_T)n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), (void *)target, (SIZE_T)n);
    h->target = target, h->n = n, h->on = 1;
    return 1;
}

static void hook_remove(hk_t *h)
{
    if (!h->on)
        return;
    DWORD old;
    if (VirtualProtect((void *)h->target, (SIZE_T)h->n, PAGE_EXECUTE_READWRITE, &old)) {
        memcpy((void *)h->target, h->orig, (size_t)h->n);
        VirtualProtect((void *)h->target, (SIZE_T)h->n, old, &old);
        FlushInstructionCache(GetCurrentProcess(), (void *)h->target, (SIZE_T)h->n);
    }
    h->on = 0;
}

/* ---- state ---- */
#define MAXCAP 4
typedef struct {
    int active;
    unsigned unit, ctl_obj, mgr, mgr2, think_obj;   /* mgr = unit+0xE80 (lower body machine owner), mgr2 = unit+0xF6C (upper body machine), think_obj = uCallThink at unit+0xFA4 */
    int saved_ctl, saved_kind, saved_tmode;
    int pad, role;
    int flip;   /* 1 = the character was taken over (fields changed, given back on release); 0 = passive: only wrapped with its pad slot (the other character is bound) */
    unsigned swaps;
    int lost;   /* the game took him back (setKind != 1 allowed with `cap keep 0`, or the fields changed and were not written back): his blows are an AI's */
    int aim_ok; /* aimgate1.h: may he aim now (FUN_006AD740 in his own phase), AG1_UNKNOWN before that */
} capu_t;
static capu_t caps[MAXCAP];

static struct {
    volatile int en, pad;
} roles[2];
static volatile int own_req, own_on, camera_follow = 1, blocked, force_raid, cam_restore;
static volatile unsigned own_slot;
static volatile unsigned view_idx[2];           /* per character (unit slot): DAT_0116C3E4 value while its swapped sections run, 0 = leave alone (split screen) */
static volatile int ext_req;                    /* another module (split.c) needs the own-slot hook installed */
/* threads whose own-slot queries answer a scoped slot: the second HUD's update phases (a cockpit and a minimap manager may update on two worker threads at once) */
#define SCOPE_MAX 8
static volatile LONG scope_tid[SCOPE_MAX], scope_slot[SCOPE_MAX], scope_n;
static volatile int remote_timeout_ms;
static unsigned captures_total;

static hk_t hk_pd, hk_v8, hk_v9, hk_v10, hk_think, hk_own;
/* uPlayer::setKind = vtable slot 0xF0 of the player classes, 0x6A7B40 (`56 57 8b 7c 24 0c`): 0x6CD4E0 writes the control type [[unit+0xE80]+0x38]+0x34 and the kind unit+0xE30,
 * then 0x49BE80(unit+0xF6C) the upper-body mode [unit+0xFA4]+0x34 - exactly the three fields cap_take sets to 1. No direct caller (virtual only); the only other writer of
 * unit+0xE30 is the constructor (0x6CC18C `mov [esi+0xe30], 2`). wp5 (2026-11-07): the host's puppet of the client read kind 2 ctl 2 five minutes after `capture: took`,
 * the same unit: so the game called setKind(2) on it. The hook logs every such call with its caller and, while `keep_capture` (default), turns it into setKind(1). */
static hk_t hk_kind;
static void (__attribute__((thiscall)) *orig_setkind)(void *self, int v);
static volatile int keep_capture = 1;
static volatile LONG kind_calls, kind_kept, kind_allowed, field_fixes;
static volatile unsigned kind_last_caller, kind_last_unit, kind_last_tick;
static volatile int kind_last_v = -1;
/* FUN_0088CB10 (sGamePad vf6, after the pads were polled): while sGamePad+0x874 ("keyboard mode") is non-zero it MEMSETS the raw pad data of BOTH pads (sGamePad+0x198 and +0x464, 0x2C bytes each:
 * held, edges, sticks) and refills the CURRENT slot from the keyboard. Keyboard mode is set by any keyboard / mouse activity and left only when the current pad has held bits, so with it on the
 * second pad never reaches PadData (live: Pad[1] raw 0 with the remote record accepted). Optional hook (kbskip_req, default off; see kbskip1.h): the function runs as stock, the raw block of the
 * kept pads (kbskip_mask, default pad slot 1 = the partner's) is saved before it and put back after it = only that pad's wipe is undone; the keyboard still fills the current slot (menus, pause).
 * The first version skipped the whole function: no keyboard input at all (duo7: title never left; duo6-9: Esc opened the pause menu, nothing closed it). */
static hk_t hk_kb;
/* aimgate1.h: the second human's own "aim allowed" byte inside his swapped sections (default on; `cap aimgate 0` = stock, lab A/B). can_aim = FUN_006AD740, set when its bytes match. */
static volatile int aimgate_on = 1;
static unsigned char (__attribute__((thiscall)) *can_aim)(void *unit, int arg);
static volatile LONG ag_sections, ag_allowed;
static volatile int ag_last[2] = {AG1_UNKNOWN, AG1_UNKNOWN};   /* per role: the last value written */
static volatile int kbskip_req;
static volatile unsigned kbskip_mask = KB1_DEFAULT_MASK;
static kb1_stats kb_st;   /* written by the game's pad update only */
static int raid_active(void);
static void (TC *orig_padData)(void *self, unsigned slot);
static void (FC *orig_v8)(unsigned), (FC *orig_v9)(unsigned), (FC *orig_v10)(unsigned), (FC *orig_think)(unsigned);
static unsigned unit_by_slot(unsigned slot);   /* fix022: used by the interaction table pass above its definition */
static unsigned (FC *orig_own)(unsigned self);
static int hooks_on;
static int inited;

/* ---- the swap lock ----
 * FOUND LIVE 2026-11-04: the unit phases run on EIGHT threads (the sUnit group loop queues the units of threaded groups as jobs; weapons and uCallThink units of the
 * players are among them, the player units themselves are on the logic thread). sGamePad+0x870 is one global: two threads inside swapped sections, or a worker reading
 * the pad while the logic thread has a section open, see the wrong slot (a character flickered into the aim state because of the other one's trigger) and a restore
 * of a stale "old" value left the slot at 1 for good. So: every swapped section runs under one lock (re-entrant for nested hooks on the same thread), and every player
 * unit is wrapped as soon as any role is bound (passively with its default pad slot when its own role is not bound). A thread that cannot get the lock within 30 ms
 * goes on unlocked (counted) rather than risk a deadlock. */
static CRITICAL_SECTION swap_cs;
static int swap_cs_ready;
static volatile LONG lock_waits, lock_timeouts;
static unsigned slot_leaks;
static DWORD swap_tids[8];
static volatile int n_swap_tids;

static int lock_take(void)
{
    if (!swap_cs_ready)
        return 0;
    if (TryEnterCriticalSection(&swap_cs))
        return 1;
    InterlockedIncrement(&lock_waits);
    DWORD t0 = GetTickCount();
    do {
        Sleep(0);
        if (TryEnterCriticalSection(&swap_cs))
            return 1;
    } while (GetTickCount() - t0 < 30);
    InterlockedIncrement(&lock_timeouts);
    return 0;
}

static void note_thread(void)
{
    DWORD t = GetCurrentThreadId();
    int n = n_swap_tids;
    for (int i = 0; i < n && i < 8; i++)
        if (swap_tids[i] == t)
            return;
    if (n < 8) {
        swap_tids[n] = t;
        n_swap_tids = n + 1;
    }
}

/* ---- capture of a unit ---- */
static capu_t *cap_find(unsigned unit)
{
    for (int i = 0; i < MAXCAP; i++)
        if (caps[i].active && caps[i].unit == unit)
            return &caps[i];
    return NULL;
}

static capu_t *cap_take(unsigned unit, int role)
{
    unsigned co = ctl_obj_of(unit);
    if (!co)
        return NULL;
    if (swap_cs_ready)
        EnterCriticalSection(&swap_cs);
    capu_t *found = cap_find(unit);
    if (found) {
        if (swap_cs_ready)
            LeaveCriticalSection(&swap_cs);
        return found;
    }
    for (int i = 0; i < MAXCAP; i++)
        if (!caps[i].active) {
            capu_t *c = &caps[i];
            memset(c, 0, sizeof *c);
            c->unit = unit, c->ctl_obj = co, c->role = role, c->flip = roles[role].en, c->pad = roles[role].en ? roles[role].pad : 0, c->mgr = rd32(unit + 0xE80), c->mgr2 = unit + 0xF6C;
            c->think_obj = rd32(unit + 0xFA4);
            c->aim_ok = AG1_UNKNOWN;
            if (!c->flip) {   /* passive: the character is not bound, nothing of it is changed; it only runs under its default pad slot, inside the lock */
                c->active = 1;
                if (swap_cs_ready)
                    LeaveCriticalSection(&swap_cs);
                return c;
            }
            c->saved_ctl = (int)rd32(co + 0x34), c->saved_kind = (int)rd32(unit + 0xE30);
            wr32(co + 0x34, 1);
            wr32(unit + 0xE30, 1);
            /* the upper-body state machine has its own control mode in its uCallThink unit: 2 = AI partner (AI variants of the states: fire = think+0x158 bit 0),
             * 1 = human (variants that read the pad) */
            if (c->think_obj) {
                c->saved_tmode = (int)rd32(c->think_obj + 0x34);
                wr32(c->think_obj + 0x34, 1);
            }
            c->active = 1;
            captures_total++;
            r1_log("capture: took unit %08x (slot field %u): control type %d -> 1, kind %d -> 1, upper mode %d -> 1, pad slot %d", unit, rd32(unit + 0xE2C), c->saved_ctl, c->saved_kind,
                   c->saved_tmode, c->pad);
            if (swap_cs_ready)
                LeaveCriticalSection(&swap_cs);
            return c;
        }
    if (swap_cs_ready)
        LeaveCriticalSection(&swap_cs);
    return NULL;
}

/* ---- rel036: the game's per-unit list of nearby enemies (elist1.h) ----
 * The list of a unit is emptied by the engine only while the unit is kind 1; the mod gives a unit back as kind 2 (Hunk parked, the partner switched off for Hunk, the capture released) and
 * a full list stayed linked for ever: the next human that found the same enemy asserted `value->prev == 0` (list.h 0x2B3, the tester's 3-1 crash). The list is emptied by the engine's own
 * erase before the kind goes back; an insert of a node that is still linked (any other way into the same state) is skipped instead of asserted. `cap elist 0|1` and REV1_LAB_NOELIST=1
 * put the stock behaviour back (lab A/B). */
#define EL_FN_INSERT 0x6A70D0u   /* thiscall(list; pos, value) ret 8 */
#define EL_FN_ERASE 0x8AF920u    /* stdcall(&end_out, first, last): unlinks [first, last), zeroes the links, calls the node's vtable slot 1 */
static hk_t hk_eli;
static void (FC *orig_eli)(unsigned, unsigned, unsigned, unsigned);
static volatile int el_on = 1;
static volatile LONG el_skipped, el_cleared, el_cleared_nodes, el_refused;
static unsigned el_last_skip_value, el_last_skip_holder;
static int el_rd(void *ctx, uint32_t a, uint32_t *out) { (void)ctx; return r1_safe_read((const void *)(uintptr_t)a, out, 4); }

/* empties the list of the unit through the engine's erase; the structure is checked first (a list that is not what it must be is left alone); returns the number of nodes taken out */
static int el_clear_unit(unsigned unit, const char *why)
{
    static const unsigned char b_erase[] = {0x8B, 0x4C, 0x24, 0x08, 0x8B, 0x54, 0x24, 0x0C, 0x3B, 0xCA};
    unsigned char cur[sizeof b_erase];
    el1_mem m = {el_rd, NULL};
    int n;
    if (!el_on)
        return 0;
    n = el1_count(&m, unit);
    if (n <= 0)
        return 0;
    if (!r1_safe_read((const void *)(uintptr_t)EL_FN_ERASE, cur, sizeof cur) || memcmp(cur, b_erase, sizeof cur)) {
        el_refused++;
        r1_log("elist: the list erase at %08x differs from the supported build: the %d node(s) of unit %08x stay linked (%s)", EL_FN_ERASE, n, unit, why);
        return 0;
    }
    {
        unsigned out = 0;
        ((void (__stdcall *)(unsigned *, unsigned, unsigned))(uintptr_t)EL_FN_ERASE)(&out, rd32(unit + EL1_BEGIN), rd32(unit + EL1_END));
    }
    el_cleared++, el_cleared_nodes += n;
    r1_log("elist: the list of unit %08x (slot field %u, kind %u) is emptied before it is given back (%s): %d node(s) taken out, %d left", unit, rd32(unit + 0xE2Cu), rd32(unit + 0xE30u), why, n,
           el1_count(&m, unit));
    return n;
}

static void FC hook_eli(unsigned list, unsigned edx, unsigned pos, unsigned value)
{
    if (el_on && value >= 0x10000u && el1_would_assert(rd32(value + 4), rd32(value + 8))) {
        el1_mem m = {el_rd, NULL};
        unsigned holder = el1_holder(&m, value), me = list - EL1_LIST;
        LONG k = InterlockedIncrement(&el_skipped);
        el_last_skip_value = value, el_last_skip_holder = holder;
        if (k <= 20)
            r1_log("elist: INSERT SKIPPED (the engine would assert value->prev == 0): node %08x (enemy %08x) is still linked in the list of unit %08x (slot field %u, kind %u, flags %08x); the unit that "
                   "inserts is %08x (slot field %u, kind %u, flags %08x)",
                   value, rd32(value + 0x10), holder, holder ? rd32(holder + 0xE2Cu) : 0u, holder ? rd32(holder + 0xE30u) : 0u, holder ? rd32(holder + 0xC) : 0u, me, rd32(me + 0xE2Cu), rd32(me + 0xE30u),
                   rd32(me + 0xC));
        return;
    }
    orig_eli(list, edx, pos, value);
}

static void cap_release(capu_t *c)
{
    if (!c->active)
        return;
    if (c->flip && is_player_class(c->unit) && ctl_obj_of(c->unit) == c->ctl_obj) {
        wr32(c->ctl_obj + 0x34, (unsigned)c->saved_ctl);
        if (c->saved_kind != 1 && rd32(c->unit + 0xE30) == 1u)
            el_clear_unit(c->unit, "capture released");   /* rel036: the engine empties the list of a kind 1 unit only */
        wr32(c->unit + 0xE30, (unsigned)c->saved_kind);
        if (c->think_obj && rd32(c->unit + 0xFA4) == c->think_obj)
            wr32(c->think_obj + 0x34, (unsigned)c->saved_tmode);
    }
    c->active = 0;
}

static void release_all(void)
{
    for (int i = 0; i < MAXCAP; i++)
        cap_release(&caps[i]);
}

/* hot path: called for every unit of every phase of every frame while a role is bound. Plain reads of the unit's own memory first, the class name only for candidates */
static capu_t *cap_for(unsigned unit)
{
    capu_t *c = cap_find(unit);
    if (c || !(roles[0].en | roles[1].en))
        return c;
    unsigned e = *(volatile unsigned *)(unit + 0xE2C), kind = *(volatile unsigned *)(unit + 0xE30);
    if (e > 1 || (kind != 1 && kind != 2) || !is_player_class(unit))
        return NULL;
    return cap_take(unit, (int)e);
}

/* the capture whose pad slot this unit runs under: the character itself, or its weapon (owner = unit+0x30) */
static capu_t *cap_scope(unsigned unit)
{
    capu_t *c = cap_for(unit);
    if (c || !(roles[0].en | roles[1].en))
        return c;
    unsigned owner = *(volatile unsigned *)(unit + 0x30);
    return owner ? cap_find(owner) : NULL;
}

static volatile unsigned ia_view;   /* fix022: the viewport the other human's per-view units (prompts, icons) and his object events are made for (capture_set_interact) */
static int ia_event_scope_begin(capu_t *c);   /* fix022: the other human in an object's event state runs with his own-slot answer */
static void ia_event_scope_end(int prev);
static volatile DWORD th_t0[MAXCAP];   /* rel027: tick of the story's ThinkOff start per captured unit (0 = none) */
static volatile int thdiag_on;         /* rel027p LAB (`cap thdiag 0|1`): log what each swapped phase does to a captured human while the story's ThinkOff is on him */
static volatile LONG thdiag_n;
static float rdf_(unsigned a);
static int pad_is_native(int pad);   /* defined after src[] */
/* rel027t (Discord B10): the story marks the AI partner with unit+0xF44 bit 5 (0x20): the item pack then reloads him for free (FUN_005C3B20 / 5C3CB0 / 5C51E0 test it; live: Parker's reserve stayed 30
 * through 3 reloads with it, 30 -> 23 after one reload with it cleared; the other flag bits 2 / 3 / 4 did not matter). A human on a real pad pays for his ammo like the first human: cleared in his sections.
 * `cap freeammo 0|1` (default 1; 0 = stock, lab A/B). */
static volatile int freeammo_fix = 1;
static volatile LONG freeammo_n;
static void swap_call(void (FC *fn)(unsigned), unsigned unit, capu_t *c)
{
    unsigned g = gp();
    if (!g) {
        fn(unit);
        return;
    }
    if (freeammo_fix && unit == c->unit && c->flip && !c->lost && pad_is_native(c->pad)) {
        volatile unsigned *f44 = (volatile unsigned *)(c->unit + 0xF44);
        if (*f44 & 0x20u) {
            *f44 &= ~0x20u;
            if (InterlockedIncrement(&freeammo_n) <= 3)
                r1_log("capture: the free-ammo flag (unit+0xF44 bit 5) of the human on pad slot %d was set by the story: cleared, he pays for his ammo", c->pad);
        }
    }
    int locked = lock_take();
    note_thread();
    unsigned old = *(volatile unsigned *)(g + 0x870);
    *(volatile unsigned *)(g + 0x870) = (unsigned)c->pad;
    /* split screen: the view this character's per-view units (action prompts, message boxes) are made for; sCamera viewport lookups by "the current view" see the same index */
    int ev_prev = ia_event_scope_begin(c);
    unsigned vwant = AD.view_idx_ptr && (unsigned)c->role < 2 ? view_idx[c->role] : 0, vold = 0;
    if (ev_prev != -3 && ia_view && AD.view_idx_ptr)
        vwant = ia_view;   /* an object's event state: its camera calls take the viewport of the other human too */
    if (vwant) {
        vold = *(volatile unsigned *)AD.view_idx_ptr;
        *(volatile unsigned *)AD.view_idx_ptr = vwant;
    }
    /* aimgate1.h: the "aim allowed" byte is the OWN human's; a captured human who is not the own one gets his own value for his sections (his character phases on the logic
     * thread ask FUN_006AD740 about him; his weapon / state-machine sections use that answer) */
    int ag_set = 0;
    unsigned char ag_old = 0;
    if (can_aim && ag1_applies(aimgate_on, c->flip && !c->lost, rd32(c->unit + 0xE2C), capture_own_effective())) {
        int mine = unit == c->unit, bag = mine && rd32(c->unit + AG1_BAG_OFF) != 0;
        int v = ag1_value(mine, bag, bag ? can_aim((void *)c->unit, 0) : 0, &c->aim_ok);
        if (v != AG1_UNKNOWN) {
            volatile unsigned char *f = (volatile unsigned char *)(g + AG1_FLAG_OFF);
            ag_old = *f;
            *f = (unsigned char)v;
            ag_set = 1;
            InterlockedIncrement(&ag_sections);
            if (v && ag_old != (unsigned char)v)
                InterlockedIncrement(&ag_allowed);
            if ((unsigned)c->role < 2)
                ag_last[c->role] = v;
        }
    }
    int dg = thdiag_on && unit == c->unit && (th_t0[c - caps] != 0 || thdiag_on == 2) && thdiag_n < 200;
    unsigned dpre[6] = {0};
    if (dg) {
        dpre[0] = rd32(unit + 0xF3C), dpre[1] = rd32(unit + 0xE1C), dpre[2] = rd32(unit + 0x1138), dpre[3] = rd32(unit + 0x113C);
        unsigned m = rd32(unit + 0xE80);
        dpre[4] = m && rd32(m + 0x14) ? rd32(m + 0x3C) : 99;
        dpre[5] = rd32(unit + 0xF44);
    }
    fn(unit);
    if (dg) {   /* only while his pad is pushed (PadData stick != 0): a window of 12 phase calls once a second */
        static DWORD win_t;
        static int win_n;
        float ps[2] = {rdf_(g + 0x628 + (unsigned)c->pad * 0x90u + 0x28), rdf_(g + 0x628 + (unsigned)c->pad * 0x90u + 0x2C)};
        DWORD now = GetTickCount();
        unsigned pb = g + 0x3C + 0x2CCu * (unsigned)c->pad;
        int rlx = (int)rd32(pb + 0x17C), rly = (int)rd32(pb + 0x180);
        if ((ps[0] != 0.0f || ps[1] != 0.0f || rlx || rly) && now - win_t >= 1000) win_t = now, win_n = 0;
        if (win_t && now - win_t < 1000 && win_n < 12) {
            unsigned m = rd32(unit + 0xE80);
            win_n++;
            if (InterlockedIncrement(&thdiag_n) <= 200)
                r1_log("capture: THDIAG slot %u phase %s unit %08x pad %d (g+870 now %u): F3C %08x -> %08x, E1C %08x -> %08x, F44 %08x -> %08x, lower state %u -> %u, pad group (%.2f, %.2f) -> (%.2f, %.2f), PadData[%d] stick (%.2f, %.2f), Pad raw LX %d LY %d held %x (kind %u active %u assigned %u user %u), ctl %u kind %u",
                       rd32(unit + 0xE2C), fn == orig_v8 ? "v8" : fn == orig_v9 ? "v9" : fn == orig_v10 ? "v10" : "think", unit, c->pad, rd32(g + 0x870), dpre[0], rd32(unit + 0xF3C), dpre[1], rd32(unit + 0xE1C), dpre[5],
                       rd32(unit + 0xF44), dpre[4], m && rd32(m + 0x14) ? rd32(m + 0x3C) : 99u, (double)*(float *)&dpre[2], (double)*(float *)&dpre[3], (double)rdf_(unit + 0x1138), (double)rdf_(unit + 0x113C), c->pad,
                       (double)ps[0], (double)ps[1], rlx, rly, rd32(pb + 0x15C), rd32(pb + 7) & 0xFFu, rd32(pb + 4) & 0xFFu, rd32(pb + 5) & 0xFFu, rd32(pb + 0x10), rd32(c->ctl_obj + 0x34), rd32(unit + 0xE30));
        }
    }
    ia_event_scope_end(ev_prev);
    if (ag_set)
        *(volatile unsigned char *)(g + AG1_FLAG_OFF) = ag_old;
    if (vwant)
        *(volatile unsigned *)AD.view_idx_ptr = vold;
    *(volatile unsigned *)(g + 0x870) = old;
    c->swaps++;
    if (locked)
        LeaveCriticalSection(&swap_cs);
}


/* ---- fix022 (interact1.h): the SECOND human of the split screen operates the world's objects ----
 * Everything an object does for "the player" asks the OWN slot (FUN_00882D60 -> FUN_0087E1B0, answered here) and the central action-command update (sActionCommand vf6 0x412600) reads the
 * pad of the CURRENT pad slot, so the second human (own slot = the first human's, pad slot 1) never got a prompt, never had his button read and could not pick anything up. An object the
 * other human is nearest to runs its phases (the three dispatchers, the state-machine tick) in HIS context: his pad slot, his view index, the own-slot answer = his slot. The central update
 * runs in his context in the frames he presses a button of his own pad and the first human presses none. Switches (LAB): `cap ia obj|central 0|1`. */
#define IA_FN_ACT 0x412600u
static volatile int ia_req;                       /* capture_set_interact(): the split screen is on, both humans are local */
static volatile int ia_sw_obj = 1, ia_sw_central = 1;
static ia_tab ia_tabs[2];
static volatile int ia_capidx[2] = {-1, -1};      /* per table: caps[] index of the human who operates its objects */
static volatile LONG ia_cur, ia_live;             /* ia_live: the table is being maintained (the hooks look at it) */
static DWORD ia_last_scan;
static volatile LONG ia_n_scans, ia_n_obj_calls, ia_n_central, ia_n_central_other, ia_max_objs, ia_n_lock_to;
static unsigned ia_last_other_btn, ia_last_own_btn;
static hk_t hk_act;
static void (FC *orig_act)(unsigned);
static void FC ia_probe_act(unsigned self);

static float rdf_(unsigned a)
{
    float v = 0;
    r1_safe_read((void *)a, &v, 4);
    return v;
}

/* this thread answers `slot` to the own-slot query until scope_restore(); returns what to give back (-1 = no scope before, >= 0 = the slot of the scope before, -2 = no room) */
static int scope_swap(int slot)
{
    LONG me = (LONG)GetCurrentThreadId();
    for (int i = 0; i < SCOPE_MAX; i++)
        if (scope_tid[i] == me) {
            int prev = (int)scope_slot[i];
            scope_slot[i] = slot;
            return prev;
        }
    for (int i = 0; i < SCOPE_MAX; i++)
        if (InterlockedCompareExchange(&scope_tid[i], me, 0) == 0) {
            scope_slot[i] = slot;
            InterlockedIncrement(&scope_n);
            return -1;
        }
    return -2;
}
static void scope_restore(int prev)
{
    if (prev == -2)
        return;
    LONG me = (LONG)GetCurrentThreadId();
    for (int i = 0; i < SCOPE_MAX; i++)
        if (scope_tid[i] == me) {
            if (prev >= 0)
                scope_slot[i] = prev;
            else {
                scope_tid[i] = 0;
                InterlockedDecrement(&scope_n);
            }
            return;
        }
}

/* the log of what ran in the other human's context: the first phase of each object / machine (one line per unit and kind, 80 lines at most) */
static unsigned ia_seen[96];
static volatile LONG ia_nseen;
static void ia_note(const char *what, unsigned unit, capu_t *c)
{
    unsigned key = unit ^ (what[0] == 'c' ? 0x80000001u : 0u);
    LONG n = ia_nseen;
    for (LONG i = 0; i < n && i < 96; i++)
        if (ia_seen[i] == key)
            return;
    if (n >= 80)
        return;
    LONG k = InterlockedIncrement(&ia_nseen) - 1;
    if (k >= 96)
        return;
    ia_seen[k] = key;
    char cn[64] = "?";
    if (what[0] != 'c')   /* an object: its class name; the central update has none */
        classes_object_name(unit, cn, sizeof cn);
    r1_log("interact: %s of %08x (%s) at (%.0f,%.0f,%.0f) runs in the context of unit slot %d (pad slot %d)", what, unit, cn, (double)rdf_(unit + 0x40), (double)rdf_(unit + 0x44), (double)rdf_(unit + 0x48), c->role, c->pad);
}

/* the same swap as swap_call (pad slot, view index, under the swap lock) plus the own-slot answer of the human, no aim gate (it is for his own character's sections) */
static void swap_call_ia(void (FC *fn)(unsigned), unsigned unit, capu_t *c)
{
    unsigned g = gp();
    if (!g) {
        fn(unit);
        return;
    }
    ia_note(fn == orig_act || fn == ia_probe_act ? "central action-command update" : fn == orig_think ? "state-machine tick" : fn == orig_v8 ? "phase 8" : fn == orig_v9 ? "phase 9" : "phase 10", fn == orig_act || fn == ia_probe_act ? 0u : unit, c);
    int locked = lock_take();
    note_thread();
    unsigned old = *(volatile unsigned *)(g + 0x870);
    *(volatile unsigned *)(g + 0x870) = (unsigned)c->pad;
    unsigned vwant = AD.view_idx_ptr ? (ia_view ? ia_view : (unsigned)c->role < 2 ? view_idx[c->role] : 0) : 0, vold = 0;   /* the interaction's own view index first: `split view` is off by default */
    if (vwant) {
        vold = *(volatile unsigned *)AD.view_idx_ptr;
        *(volatile unsigned *)AD.view_idx_ptr = vwant;
    }
    int prev = scope_swap(c->role);
    fn(unit);
    scope_restore(prev);
    if (vwant)
        *(volatile unsigned *)AD.view_idx_ptr = vold;
    *(volatile unsigned *)(g + 0x870) = old;
    if (locked)
        LeaveCriticalSection(&swap_cs);
}

/* The other human's OWN state machine too asks the own slot while an object drives him (the door's KnobHandOn requests PlayerHandKnobState / PlayerOpeningDoorState on him, the live proof
 * sd6 20:40: the door stuck in KnobHandOnPlayerState, his machine took the request (+0x4c = 0x07aa319b) and did nothing): while a captured human who is NOT the own slot is in an object's
 * EVENT state (the current state derives from EventStateBase), or an event request for one of the objects he operates is pending, his phases run with his own-slot answer too. His other
 * states keep the first human's (the camera rule `cam = slot == own ? manager 0 : manager 1` is for them). */
static int ia_ev_cache_vt[24];
static signed char ia_ev_cache[24];
static volatile LONG ia_ev_n;
static LONG ia_n_event_calls;
static int ia_obj_is_event(unsigned obj)
{
    unsigned vt = rd32(obj);
    if (vt < 0x10000)
        return 0;
    LONG n = ia_ev_n;
    for (LONG i = 0; i < n && i < 24; i++)
        if (ia_ev_cache_vt[i] == (int)vt)
            return ia_ev_cache[i];
    char nm[320];
    classes_name(obj, nm, sizeof nm);
    int r = strstr(nm, "EventStateBase") != NULL;
    LONG k = InterlockedIncrement(&ia_ev_n) - 1;
    if (k < 24) {
        ia_ev_cache_vt[k] = (int)vt;
        ia_ev_cache[k] = (signed char)r;
        r1_log("interact: state class %s: %s an object-event state", nm, r ? "IS" : "is not");
    }
    return r;
}
static int ia_human_in_event(capu_t *c)
{
    unsigned mgr = rd32(c->unit + 0xE80);
    if (!mgr)
        return 0;
    unsigned st = rd32(mgr + 0x14);
    if (st > 0x10000 && ia_obj_is_event(st))
        return 1;
    if (rd32(mgr + 0x48) == 2) {   /* a state request is pending: for one of the objects he operates? (its serial is the request's argument) */
        unsigned serial = rd32(mgr + 0x50), ser[IA_MAX];
        LONG cur = ia_cur;
        const ia_tab *t = &ia_tabs[cur & 1];
        unsigned n = t->n < IA_MAX ? t->n : IA_MAX;
        for (unsigned i = 0; i < n; i++)
            ser[i] = rd32(t->e[i].unit + 0xE2C);
        return ia_event_scope(1, 1, n, 0, 1, serial, ser, n);
    }
    return 0;
}
static int ia_event_scope_begin(capu_t *c)
{
    if (!ia_live || !ia_sw_obj || !c->flip || c->lost || (int)c->role == capture_own_effective() || !ia_tabs[ia_cur & 1].n || !ia_human_in_event(c))
        return -3;
    InterlockedIncrement(&ia_n_event_calls);
    return scope_swap(c->role);
}
static void ia_event_scope_end(int prev)
{
    if (prev != -3)
        scope_restore(prev);
}

/* the capture of the human who operates the objects of the current table */
static capu_t *ia_other_cap(LONG cur)
{
    int i = ia_capidx[cur & 1];
    return i >= 0 && i < MAXCAP && caps[i].active && caps[i].flip && !caps[i].lost ? &caps[i] : NULL;
}
/* an object phase (unit = the object) / a state-machine tick (mgr = the uCallThink's +0x30) of an object the other human operates */
static capu_t *ia_cap_unit(unsigned unit)
{
    if (!ia_live || !ia_sw_obj)
        return NULL;
    LONG cur = ia_cur;
    const ia_tab *t = &ia_tabs[cur & 1];
    if (!t->n || ia_find(t, unit) < 0)
        return NULL;
    return ia_other_cap(cur);
}
static capu_t *ia_cap_mgr(unsigned mgr)
{
    if (!ia_live || !ia_sw_obj || !mgr)
        return NULL;
    LONG cur = ia_cur;
    const ia_tab *t = &ia_tabs[cur & 1];
    if (!t->n || ia_find_mgr(t, mgr) < 0)
        return NULL;
    return ia_other_cap(cur);
}

static unsigned pad_buttons(int slot)
{
    unsigned char g[12];
    memset(g, 0, sizeof g);
    return testmode_pad_peek(slot, g) ? (unsigned)*(unsigned short *)g : 0u;
}
static int pad_stick_active(int slot)
{
    unsigned char g[12];
    memset(g, 0, sizeof g);
    if (!testmode_pad_peek(slot, g))
        return 0;
    short lx = *(short *)(g + 4), ly = *(short *)(g + 6);
    return lx > 6000 || lx < -6000 || ly > 6000 || ly < -6000;
}

/* fix026i: WHOSE prompt may a press fire. The manager update (0x412600) reads ONE pad (the current pad slot) and gives that pad state to EVERY registered command: the examine prompt of the
 * first human fired on the second human's press (the central update runs in his context as soon as he operates any object) and the second human could never press a prompt of the first
 * one's. The owner of a command: the other human for the commands of the objects / items of his table (ia_tabs), the own-slot human for everything else (story prompts of the PCS scripts,
 * his objects). While the manager runs in one human's context the commands of the other human are taken out of its list (the next pointer of the node before them is moved, +8; the head
 * is [m + 0x38], the end node [m + 0x3C]) and put back after the call. Switch `cap ia own 0|1` (LAB). */
static volatile int ia_sw_own = 1;
/* fix026i (owner 2026-11-22): the second human triggers the story prompts of the other class himself. A prompt FSM waits for the zone result bit of ITS class (EventCollisionHitCheck, 0x74BBF0: per zone and
 * per unit inside, class bit k of DTI 0x800110k0 -> result dword at [[this + 0x34] + 4 * zone]); hook_zone ORs the other local human's class bit into every zone either human stands in (both humans' classes
 * answer for both, split screen only). The command the prompt then registers (a PCS record of sPcsManager: [0x116A34C] + 0x9E0 + k * 0x150) belongs to the human who is the only one inside the zones
 * (ia_story_other: seen "other alone" within IA_ST_FRESH ms and "own alone" not): his viewport shows the icon, his pad context presses it. Switch `cap ia zone 0|1` (LAB). */
#define IA_ST_FRESH 300u
static volatile int ia_sw_zone = 1;
static volatile DWORD ia_st_t_own, ia_st_t_other, ia_st_t_both;   /* last tick a zone had ONLY the own human's / ONLY the other human's class bit (before the alias) / BOTH humans' bits (0.3.0) */
static volatile LONG ia_n_zone_calls, ia_n_zone_alias_own, ia_n_zone_alias_other, ia_n_zone_hit_own, ia_n_zone_hit_other, ia_n_zone_both;
static volatile unsigned ia_zone_seen, ia_zone_ba, ia_zone_bb;   /* LAB: every class bit any zone result ever had, the two humans' class bits */
static int ia_story_other_now(void)
{
    DWORD now = GetTickCount();
    return ia_sw_zone && ia_st_t_other && (DWORD)(now - ia_st_t_other) < IA_ST_FRESH && !(ia_st_t_own && (DWORD)(now - ia_st_t_own) < IA_ST_FRESH);
}
/* fix026p: the commands of every world object / item (sArrange lists, both humans; refreshed by ia_scan) - a registered command that belongs to none of them (and is not in the other human's table) is a
 * story prompt (PcsStartACTriggerButton of a scene script: a heap object, NOT inside the PCS manager's record array, proven live f26p_a3/a4 "story 0"). */
#define IA_OC_MAX 1024
static unsigned ia_oc[IA_OC_MAX];
static volatile unsigned ia_oc_n;
static unsigned ia_coop_oc[64];
static volatile unsigned ia_coop_oc_n;
static volatile int ia_coop_other_near;
static int ia_is_object_cmd(unsigned cmd)
{
    unsigned n = ia_oc_n;
    for (unsigned i = 0; i < n && i < IA_OC_MAX; i++)
        if (ia_oc[i] == cmd)
            return 1;
    return 0;
}
static int ia_is_coop_cmd(unsigned cmd)
{
    unsigned n = ia_coop_oc_n;
    for (unsigned i = 0; i < n && i < 64u; i++)
        if (ia_coop_oc[i] == cmd)
            return 1;
    return 0;
}
static void ia_scan_objcmds(void)
{
    unsigned sa = rd32(0x11695C4u), n = 0, cn = 0;
    static unsigned tmp[IA_OC_MAX], ctmp[64];
    static const unsigned offs[3] = {0xBCu, 0xA8u, 0x94u};   /* rel028b: +0x94 = the ground weapons / sub weapons (uWpGnd*, class 0x8005xxxx), proven live in 4-1 */
    for (int l = 0; l < 3 && sa; l++) {
        unsigned cnt = rd32(sa + offs[l] + 4), arr = rd32(sa + offs[l] + 0x10);
        if (cnt > 2000 || !arr)
            continue;
        for (unsigned i = 0; i < cnt && n < IA_OC_MAX; i++) {
            unsigned e = rd32(arr + 4 * i), u = e ? rd32(e + 4) : 0;
            if (u < 0x10000 || !ia_list_cls_ok(l, rd32(u + 0xE28)))
                continue;
            unsigned c = l ? u + 0xFB0 : rd32(u + 0xF3C);
            if (c > 0x10000) {
                tmp[n++] = c;
                if (l == 0 && cn < 64u && ia_is_door2p_vt(rd32(u)))
                    ctmp[cn++] = c;
            }
        }
    }
    memcpy(ia_oc, tmp, n * sizeof(unsigned));
    ia_oc_n = n;
    memcpy(ia_coop_oc, ctmp, cn * sizeof(unsigned));
    ia_coop_oc_n = cn;
}
static int ia_is_story_cmd(unsigned cmd)
{
    unsigned pcs = rd32(0x116A34Cu);
    if (pcs > 0x10000 && cmd >= pcs + 0x9E0u && cmd < pcs + 0x9E0u + 16u * 0x150u)
        return 1;
    return cmd > 0x10000 && !ia_is_object_cmd(cmd);
}
static volatile LONG ia_n_hidden, ia_n_hide_pass;
#define IA_HIDE_MAX 24
/* fix026p: the owner of a story prompt = the human nearer to its icon anchor (the world position at cmd + 0xB0, valid while the prompt is active; read from `cap ia cmds` "anchor?" lines): 1 = the
 * other human, 0 = the own human, -1 = no usable anchor (then the zone-time rule above decides). Several prompts at once (one per human) each go to their own human. */
static int ia_story_owner(unsigned cmd)
{
    int own = capture_own_effective();
    unsigned ua = unit_by_slot((unsigned)own), ub = unit_by_slot((unsigned)(1 - own));
    if (!ua || !ub || cmd < 0x10000)
        return -1;
    float x = rdf_(cmd + 0xB0), y = rdf_(cmd + 0xB4), z = rdf_(cmd + 0xB8);
    if (!(y > -5000.f && y < 5000.f && (x > 1.f || x < -1.f) && (z > 1.f || z < -1.f) && x > -30000.f && x < 30000.f && z > -30000.f && z < 30000.f))
        return -1;
    float da = (rdf_(ua + 0x40) - x) * (rdf_(ua + 0x40) - x) + (rdf_(ua + 0x48) - z) * (rdf_(ua + 0x48) - z), db = (rdf_(ub + 0x40) - x) * (rdf_(ub + 0x40) - x) + (rdf_(ub + 0x48) - z) * (rdf_(ub + 0x48) - z);
    if (da > 1500.f * 1500.f && db > 1500.f * 1500.f)
        return -1;
    return db < da ? 1 : 0;
}
static int ia_st_other_fresh(void)   /* the other human hit a story zone within IA_ST_FRESH ms (without it a command is never his: f26p_f23r_a, any anchor rule alone broke his shots) */
{
    DWORD now = GetTickCount();
    return ia_sw_zone && ia_st_t_other && (DWORD)(now - ia_st_t_other) < IA_ST_FRESH;
}
static int ia_story_other_any(void)
{
    if (!ia_sw_zone || !ia_st_other_fresh())
        return 0;
    if (ia_story_other_now())
        return 1;
    unsigned m = rd32(0x1169390u);
    if (!m)
        return 0;
    unsigned end = rd32(m + 0x3C), cur = rd32(m + 0x38);
    for (unsigned guard = 0; cur && cur != end && guard < 64; guard++, cur = rd32(cur + 8)) {
        unsigned cmd = rd32(cur + 0x10);
        if (cmd > 0x10000 && ia_is_story_cmd(cmd) && ia_story_owner(cmd) == 1)
            return 1;
    }
    return 0;
}
/* rel027h (owner 2026-11-25: the ledge / jump-down prompt of the second human showed in the first human's half and was the first human's to press): the player's OWN action
 * commands (jump down, climb, ladder, grab ...: objects of game\chara\player\control and the unit's command slot +0x12A8) are neither world objects nor story prompts, so the story rule
 * above found no anchor and gave them to the own human. A command that a human's unit holds in its command slot (unit + 0x12A8)
 * belongs to THAT human. The product rule is the unit's command slot +0x12A8 only (a wider scan would also match stale "last target" pointers of the table's objects); `cap ia uptr 1` (LAB) scans
 * the whole unit for the diagnostic dump. Cached per command for IA_UO_LIFE ms. `cap ia uown 0|1` (LAB) = off. */
static volatile int ia_sw_uown = 1;
static volatile int ia_diag_ptr;   /* LAB `cap ia uptr 1`: a pointer in the unit to an object that holds the command (+0x10 / +0x94) counts too (diagnostic; the product rule is the direct pointer only) */
#define IA_UO_LIFE 150u
#define IA_UO_N 16
static struct { unsigned cmd; int own; DWORD t; signed char res; unsigned where; } ia_uo[IA_UO_N];
static volatile LONG ia_n_uo_scans, ia_n_uo_other, ia_n_uo_own;
static int ia_ptr_ok(unsigned p) { return p > 0x10000u && p < 0x7FF00000u && (p & 3u) == 0; }
static int ia_cmd_in_unit(unsigned cmd, unsigned unit, unsigned *where, int via_pointer)
{
    if (rd32(unit + 0x12A8u) == cmd) {   /* the human unit's own command slot (FUN_006B41B0 registers [unit+0x12A8] while the unit is a human, kind 1) */
        *where = 0x12A8u;
        return 1;
    }
    unsigned vital = rd32(unit + 0x1364u);   /* rel028: cVitalControl +0x94 (0x6A513C QTE) belongs to its owning human unconditionally */
    if (ia_ptr_ok(vital) && rd32(vital + 0x94u) == cmd) {
        *where = 0x10094u;
        return 2;
    }
    for (unsigned off = 0; via_pointer && off < 0x1800u; off += 4) {   /* lab diagnostic only (`cap ia uptr 1`): any word of the unit that is the command */
        unsigned v = rd32(unit + off);
        if (v == cmd) {
            *where = off;
            return 1;
        }
    }
    for (unsigned off = 0; via_pointer && off < 0x1800u; off += 4) {
        unsigned v = rd32(unit + off);
        if (ia_ptr_ok(v) && v != unit && (rd32(v + 0x10) == cmd || rd32(v + 0x94) == cmd)) {
            *where = 0x10000u | off;
            return 2;
        }
    }
    return 0;
}
static int ia_enemy_cmd_owner(unsigned cmd)   /* rel028: enemy grab / counter QTEs ([enemy+0x145C], [enemy+0x1470]) belong to the victim / grabbed human */
{
    unsigned en = 0;
    static const unsigned offs[2] = {0x38u, 0x44u};
    for (int k = 0; k < 2 && !en; k++) {
        unsigned f = rd32(cmd + offs[k]);
        if (!ia_ptr_ok(f))
            continue;
        unsigned fn = rd32(f), cand = rd32(f + 4);
        if ((fn == 0x571780u || fn == 0x56CFB0u || fn == 0x56CFC0u || fn == 0x56CFD0u || fn == 0xF08370u ||
             fn == 0x56EFE0u || fn == 0x56D170u || fn == 0x56D030u || fn == 0x56D160u) &&
            ia_ptr_ok(cand) && (rd32(cand + 0xE28) & 0xF00F0000u) == 0x80030000u)
            en = cand;
    }
    if (!en)
        return -1;
    int own = capture_own_effective();
    unsigned ua = unit_by_slot((unsigned)own), ub = unit_by_slot((unsigned)(1 - own));
    unsigned v1 = rd32(en + 0xFE8u), v2 = rd32(en + 0x1010u), ser = rd32(cmd + 0x118u);
    if (ub && (v1 == ub || v2 == ub)) return 1;
    if (ua && (v1 == ua || v2 == ua)) return 0;
    if (ser && ser != 0xBu) {
        if (ub && ser == rd32(ub + 0xE2Cu)) return 1;
        if (ua && ser == rd32(ua + 0xE2Cu)) return 0;
    }
    if (ub && rd32(ub + 0xF08u) == 4u) return 1;
    if (ua && rd32(ua + 0xF08u) == 4u) return 0;
    if (ub && ua) {
        float ex = rdf_(en + 0x40), ez = rdf_(en + 0x48);
        float da = (rdf_(ua + 0x40) - ex) * (rdf_(ua + 0x40) - ex) + (rdf_(ua + 0x48) - ez) * (rdf_(ua + 0x48) - ez);
        float db = (rdf_(ub + 0x40) - ex) * (rdf_(ub + 0x40) - ex) + (rdf_(ub + 0x48) - ez) * (rdf_(ub + 0x48) - ez);
        return (db <= IA_REACH * IA_REACH && db < da) ? 1 : 0;
    }
    return -1;
}
static int ia_unit_owner(unsigned cmd, unsigned *where)   /* 1 = the other human's unit holds it, 0 = the own human's, -1 = neither */
{
    if (!ia_sw_uown || cmd < 0x10000u)
        return -1;
    int eo = ia_enemy_cmd_owner(cmd);
    if (eo >= 0) {
        if (where)
            *where = 0xE0000u;
        return eo;
    }
    int own = capture_own_effective();
    DWORD now = GetTickCount();
    int slot = -1;
    for (int i = 0; i < IA_UO_N; i++)
        if (ia_uo[i].cmd == cmd && ia_uo[i].own == own && (DWORD)(now - ia_uo[i].t) < IA_UO_LIFE) {
            if (where)
                *where = ia_uo[i].where;
            return ia_uo[i].res;
        } else if (slot < 0 && (ia_uo[i].cmd == 0 || (DWORD)(now - ia_uo[i].t) >= IA_UO_LIFE))
            slot = i;
    unsigned ua = unit_by_slot((unsigned)own), ub = unit_by_slot((unsigned)(1 - own)), w = 0;
    int res = -1;
    if (ub && ia_cmd_in_unit(cmd, ub, &w, ia_diag_ptr))
        res = 1;
    else if (ua && ia_cmd_in_unit(cmd, ua, &w, ia_diag_ptr))
        res = 0;
    InterlockedIncrement(&ia_n_uo_scans);
    if (slot < 0)
        slot = (int)(now % IA_UO_N);
    ia_uo[slot].cmd = cmd, ia_uo[slot].own = own, ia_uo[slot].t = now, ia_uo[slot].res = (signed char)res, ia_uo[slot].where = w;
    if (where)
        *where = w;
    return res;
}
static int ia_unit_other_any(void)   /* a registered command is held by the other human's unit */
{
    if (!ia_sw_uown)
        return 0;
    unsigned m = rd32(0x1169390u);
    if (!m)
        return 0;
    unsigned end = rd32(m + 0x3C), cur = rd32(m + 0x38);
    for (unsigned guard = 0; cur && cur != end && guard < 64; guard++, cur = rd32(cur + 8)) {
        unsigned cmd = rd32(cur + 0x10);
        if (cmd > 0x10000 && ia_unit_owner(cmd, NULL) == 1)
            return 1;
    }
    return 0;
}
/* 0.3.0 (tester, issue #3: Episode 2-1, the ledge prompt of the scaffold scene 21_060_0 / "Jessica helps Chris up": the second human's press did nothing, lab-reproduced): a story prompt of a scene
 * script (PcsStartACTriggerButton: a heap command with NO anchor, held by no unit, not an object's) goes to ONE human by the zone-time rule above. When BOTH humans stand in the story's zone (a zone check's
 * result word carried both class bits by itself within IA_ST_FRESH ms) nothing made the SECOND human's context run: the central action update runs in the other human's context only when he operates
 * something (the objects' table or a story prompt of his), and this prompt was nobody's. It is SHARED now: it stays in the list in both contexts (not hidden), it counts as something the other human may operate
 * (hook_act: his context runs when HE presses and the first human does not), and its icon shows in both halves. Switch `cap ia shared 0|1` (LAB). */
static volatile int ia_sw_shared = 1;
static volatile LONG ia_n_shared;
#define IA_SHARED_REACH 700.0f
/* both humans are in the story's zone together (a zone result word carried both class bits within IA_ST_FRESH ms) or simply stand within IA_SHARED_REACH units of each other (lab: the zone of the ledge
 * prompt is smaller than a human's body distance, a zone hit by both is rare there) */
static int ia_both_near(void)
{
    DWORD now = GetTickCount();
    if (ia_st_t_both && (DWORD)(now - ia_st_t_both) < IA_ST_FRESH)
        return 1;
    int own = capture_own_effective();
    unsigned ua = unit_by_slot((unsigned)own), ub = unit_by_slot((unsigned)(1 - own));
    if (!ua || !ub || !(rdf_(ua + 0xE38) > 0.0f) || !(rdf_(ub + 0xE38) > 0.0f))
        return 0;
    float dx = rdf_(ua + 0x40) - rdf_(ub + 0x40), dz = rdf_(ua + 0x48) - rdf_(ub + 0x48);
    return dx * dx + dz * dz <= IA_SHARED_REACH * IA_SHARED_REACH;
}
static int ia_story_shared(unsigned cmd)
{
    if (!ia_sw_shared || !ia_sw_zone || cmd < 0x10000u || !ia_is_story_cmd(cmd) || ia_is_object_cmd(cmd) || ia_is_coop_cmd(cmd))
        return 0;
    if (ia_story_owner(cmd) >= 0 || ia_unit_owner(cmd, NULL) >= 0)
        return 0;
    return ia_both_near();
}
static int ia_story_shared_any(void)
{
    if (!ia_sw_shared || !ia_sw_zone || !ia_both_near())
        return 0;
    unsigned m = rd32(0x1169390u);
    if (!m)
        return 0;
    unsigned end = rd32(m + 0x3C), cur = rd32(m + 0x38);
    for (unsigned guard = 0; cur && cur != end && guard < 64; guard++, cur = rd32(cur + 8)) {
        unsigned cmd = rd32(cur + 0x10);
        if (cmd > 0x10000 && ia_story_shared(cmd)) {
            InterlockedIncrement(&ia_n_shared);
            return 1;
        }
    }
    return 0;
}
static int ia_cmd_of_other(unsigned cmd, const ia_tab *t)
{
    {
        int uo = ia_unit_owner(cmd, NULL);
        if (uo >= 0) {
            InterlockedIncrement(uo ? &ia_n_uo_other : &ia_n_uo_own);
            return uo;
        }
    }
    if (ia_sw_zone && ia_is_story_cmd(cmd)) {
        int ow = ia_story_owner(cmd);
        if ((ow == 1 && ia_st_other_fresh()) || (ow < 0 && ia_story_other_now()))
            return 1;
    }
    for (unsigned i = 0; i < t->n; i++) {
        unsigned c = t->e[i].item ? t->e[i].unit + 0xFB0 : rd32(t->e[i].unit + 0xF3C);
        if (c == cmd)
            return 1;
    }
    return 0;
}
/* hides the commands of the context that does NOT run (ctx_other = 1: everything that is not the other human's, 0: the other human's); undone by cmdh_restore.
 * rel029a (issue #3 crash exe+13070 in 2-1): the node list handling lives in cmdhide1.h (the update sorts the list and commands die in it; see there). */
#define CH_RD(a) rd32(a)
#define CH_WR(a, v) wr32((a), (v))
#define CH_LOG(...) r1_log(__VA_ARGS__)
#include "cmdhide1.h"
typedef struct {
    const ia_tab *t;
    int ctx_other;
} ia_hide_ctx;
static int ia_hide_decide(unsigned cmd, void *p)
{
    const ia_hide_ctx *x = (const ia_hide_ctx *)p;
    return !ia_is_coop_cmd(cmd) && !ia_story_shared(cmd) && (x->ctx_other ? !ia_cmd_of_other(cmd, x->t) : ia_cmd_of_other(cmd, x->t));
}
static int ia_qte_other_active(void)
{
    if (!ia_sw_uown)
        return 0;
    int own = capture_own_effective();
    unsigned ub = unit_by_slot((unsigned)(1 - own));
    if (ub && rd32(ub + 0xF08u) == 4u)
        return 1;
    return ia_unit_other_any();
}
static volatile unsigned ia_wbox_p2;
static volatile DWORD ia_wbox_t;

unsigned capture_wbox_p2(void)
{
    unsigned u = ia_wbox_p2;
    if (!u)
        return 0;
    if (rd32(u + 0xE28u) != 0x80061205u) {
        ia_wbox_p2 = 0;
        ia_wbox_t = 0;
        return 0;
    }
    unsigned mgr = rd32(u + 0xE80u), st = mgr > 0x10000u ? rd32(mgr + 0x3Cu) : 0u;
    unsigned req = mgr > 0x10000u ? rd32(mgr + 0x20u) : 0xFFFFFFFFu;
    unsigned mb = rd32(u + 0xFB4u);
    int mb_open = mb > 0x10000u && (rd32(mb + 0x148u) & 1u) != 0u;
    DWORD wt = ia_wbox_t;
    if (st == 1u || st == 2u || req == 1u || req == 2u || mb_open ||
        (wt && (int32_t)(GetTickCount() - wt) < 600))
        return u;
    ia_wbox_p2 = 0;
    ia_wbox_t = 0;
    return 0;
}

static int ia_wbox_event_active(capu_t *c)
{
    if (!ia_live || !c || !ia_human_in_event(c))
        return 0;
    const ia_tab *t = &ia_tabs[ia_cur & 1];
    for (unsigned i = 0; i < t->n; i++) {
        if (t->e[i].item)
            continue;
        unsigned u = t->e[i].unit;
        if (u > 0x10000u && rd32(u + 0xE28u) == 0x80061205u) {
            ia_wbox_p2 = u;
            ia_wbox_t = GetTickCount() | 1u;
            return 1;
        }
    }
    return 0;
}

/* rel029a (Hunk's doors, 1-3): the manager update 0x412600 first walks sPlayer's list 0 and gives up for the whole frame when one unit is neither skipped nor running (the loop at 0x412658); this
 * LAB probe (`cap ia mgrdiag 1`) replays the loop's tests inside the other human's context and logs the first unit that would make it give up. */
static volatile int ia_mgrdiag;
static volatile LONG ia_n_mgrdiag;
typedef unsigned char (TC *ia_bfn)(unsigned);
typedef unsigned (TC *ia_ofn)(unsigned);
typedef unsigned char (TC *ia_vfn)(unsigned, unsigned);
static void FC ia_probe_act(unsigned self)
{
    unsigned pl = rd32(0x1169394u);
    if (pl > 0x10000u && InterlockedIncrement(&ia_n_mgrdiag) <= 12) {
        unsigned n = rd32(pl + 0x30u), e = rd32(pl + 0x34u);
        for (int k = 0; n > 0x10000u && n != e && k < 8; k++, n = rd32(n + 8u)) {
            unsigned u = rd32(n + 0x10u), c = rd32(u + 0xCu), e1c = rd32(u + 0xE1Cu), f3c = rd32(u + 0xF3Cu);
            int is_ai = ((ia_bfn)(uintptr_t)0x6A7C20u)(u) != 0, is_other = ((ia_bfn)(uintptr_t)0x6B3350u)(u) != 0;
            int run = !(f3c & 2u) && (c & 7u) == 2u && (c & 0x400u);
            int bad = (e1c & 1u) || (e1c >> 31);
            unsigned v = 2;
            if (!is_ai && !is_other && !run && !bad) {
                unsigned ob = ((ia_ofn)(uintptr_t)0x78EEA0u)(rd32(0x1169110u));
                v = ob > 0x10000u ? ((ia_vfn)(uintptr_t)rd32(rd32(ob) + 0x24u))(ob, 0xD) : 9u;
            }
            r1_log("interact: manager probe #%ld unit %08x slot %u kind %u: ai %d other %d run %d E1C %08x C %08x F3C %08x%s%s", (long)ia_n_mgrdiag, u, rd32(u + 0xE2Cu), rd32(u + 0xE30u), is_ai, is_other, run,
                   e1c, c, f3c, bad ? " [E1C bit 0/31: gives up]" : "", v == 0 ? " [vf(0xd) false: gives up]" : v == 2 ? "" : " [vf(0xd) true]");
        }
    }
    orig_act(self);
}

static void ia_act_call(unsigned self, capu_t *c, const ia_tab *t)
{
    cmdh_rec hid[IA_HIDE_MAX];
    unsigned n = 0;
    int on = ia_sw_own && ia_live && t && (t->n || ia_story_other_any() || ia_unit_other_any() || ia_coop_other_near) && self == rd32(0x1169390u);
    if (on)
        {
            ia_hide_ctx hx = {t, c != NULL};
            n = cmdh_hide(self, ia_hide_decide, &hx, hid, IA_HIDE_MAX);
        }
    if (c)
        swap_call_ia(ia_mgrdiag ? ia_probe_act : orig_act, self, c);
    else
        orig_act(self);
    if (on) {
        cmdh_restore(self, n, hid);
        if (n) {
            InterlockedAdd(&ia_n_hidden, (LONG)n);
            if (InterlockedIncrement(&ia_n_hide_pass) <= 6)
                r1_log("interact: the action update runs for %s: %u command(s) of the other human taken out of its list", c ? "the other human" : "the own human", n);
        }
    }
    if (c && t) {   /* rel028: track uWeaponBox opened by the other human before state 2 reads own_slot / sItemBox */
        unsigned um = c->unit > 0x10000u ? rd32(c->unit + 0xE80u) : 0u;
        int in_ev = ia_human_in_event(c) || (um > 0x10000u && (rd32(um + 0x3Cu) == 0u || rd32(um + 0x48u) == 2u));
        for (unsigned i = 0; i < t->n; i++) {
            if (t->e[i].item)
                continue;
            unsigned u = t->e[i].unit;
            if (u > 0x10000u && rd32(u + 0xE28u) == 0x80061205u) {
                unsigned mgr = rd32(u + 0xE80u), st = mgr > 0x10000u ? rd32(mgr + 0x3Cu) : 0u;
                unsigned req = mgr > 0x10000u ? rd32(mgr + 0x20u) : 0xFFFFFFFFu;
                if ((st >= 1u && st <= 3u) || req == 1u || req == 2u || in_ev) {
                    ia_wbox_p2 = u;
                    ia_wbox_t = GetTickCount() | 1u;
                    break;
                }
            }
        }
    }
}

/* sActionCommand::update (vf6): the single reader of the buttons */
static void FC hook_act(unsigned self)
{
    capu_t *c = NULL;
    if (ia_live && ia_sw_central) {
        LONG cur = ia_cur;
        const ia_tab *t = &ia_tabs[cur & 1];
        int qte_other = ia_qte_other_active();
        int story = ia_story_other_any() || qte_other || ia_coop_other_near || ia_story_shared_any();
        capu_t *o = t->n || story ? ia_other_cap(cur) : NULL;
        if (o) {
            int own = capture_own_effective();
            capu_t *a = NULL;
            for (int i = 0; i < MAXCAP; i++)
                if (caps[i].active && caps[i].role == own) {
                    a = &caps[i];
                    break;
                }
            unsigned ob = pad_buttons(o->pad), ab = a ? pad_buttons(a->pad) : pad_buttons(own);
            ia_last_other_btn = ob, ia_last_own_btn = ab;
            int stick = qte_other && pad_stick_active(o->pad);
            if (ia_central_ctx_ex(ob, ab, t->n + (story ? 1u : 0u), stick, qte_other))
                c = o;
        }
        InterlockedIncrement(&ia_n_central);
    }
    if (c)
        InterlockedIncrement(&ia_n_central_other);
    ia_act_call(self, c, &ia_tabs[ia_cur & 1]);
}

/* fix026i: the 2D prompt icon (uActionIcon2D 0xFEC370) is two uGUI_ActionIcon sprites (vt 0x107FF90 at icon + 0x50 / + 0x2D0) whose own view mask (+0xC = 0xF) draws them in EVERY viewport: the first
 * human's examine prompt showed in the second human's half. The submit of the unit draw (0xB9E7F0, one stack argument) is hooked: a sprite of a registered command is skipped when the viewport
 * being drawn ([0x116C3E4]) is not its owner's (the table's commands = the other human's view, every other command = view 0). Switch `cap ia spr 0|1` (LAB). */
#define IA_FN_DRAW 0x79EF00u   /* slot 11 of both sprite classes (vt 0x107FF90 / 0x107FDC8): the draw with the draw command (+0x158 = the viewport being drawn), ret 4 */
static int drw_on;
static void (FC *orig_drw)(unsigned, unsigned, unsigned);
static volatile int ia_sw_spr = 1;
static volatile LONG ia_n_spr_seen[4], ia_n_spr_skip[4], ia_n_spr_unk;
static int ia_sprite_owner_view(unsigned spr)
{
    unsigned m = rd32(0x1169390u);
    if (!m)
        return -1;
    const ia_tab *t = &ia_tabs[ia_cur & 1];
    unsigned end = rd32(m + 0x3C), cur = rd32(m + 0x38);
    for (unsigned guard = 0; cur && cur != end && guard < 64; guard++, cur = rd32(cur + 8)) {
        unsigned cmd = rd32(cur + 0x10), icon = cmd > 0x10000 ? rd32(cmd + 0xE0) : 0;
        if (icon > 0x10000 && rd32(icon) == 0xFEC370u && (spr == icon + 0x50 || spr == icon + 0x2D0)) {
            if (ia_is_coop_cmd(cmd) || ia_story_shared(cmd))
                return -1;
            return ia_cmd_of_other(cmd, t) ? (int)(ia_view ? ia_view : 2u) : 0;
        }
    }
    return -1;
}
static void FC hook_drw(unsigned self, unsigned edx, unsigned arg)
{
    unsigned svt = rd32(self);
    if (ia_live && ia_sw_spr && ia_view && (svt == 0x107FF90u || svt == 0x107FDC8u) && arg > 0x10000) {
        unsigned v = rd32(arg + 0x158) & 0x1Fu;   /* the engine shifts 1 << +0x158 (x86: count mod 32): 0x10400 = viewport 0, 0x10402 = viewport 2 */
        static volatile LONG dgn;
        if (InterlockedIncrement(&dgn) <= 40)
            r1_log("interact: sprite draw %08x vt %08x cmd %08x +4 %08x +8 %08x +154 %08x view %u +15C %08x view[116C3E4] %u", self, svt, arg, rd32(arg + 4), rd32(arg + 8), rd32(arg + 0x154), v, rd32(arg + 0x15C), rd32(AD.view_idx_ptr));
        int vk = v < 4;   /* an unknown value in +0x158: the sprite is drawn as before */
        int ov = ia_sprite_owner_view(self);
        if (vk)
            InterlockedIncrement(&ia_n_spr_seen[v]);
        if (ov < 0)
            InterlockedIncrement(&ia_n_spr_unk);
        else if (vk && (unsigned)ov != v) {
            if (v < 4)
                InterlockedIncrement(&ia_n_spr_skip[v]);
            return;
        }
    }
    orig_drw(self, edx, arg);
}

/* fix026i: the zone result aliasing (see ia_sw_zone above). hook_zone runs the stock check first, then looks at the two local humans' class bits in every zone's result. */
#define IA_FN_ZONE 0x74BBF0u
static hk_t hk_zone;
static unsigned (FC *orig_zone)(unsigned, unsigned, unsigned, unsigned);   /* thiscall, two stack arguments (ret 8) */
static unsigned ia_class_bit(unsigned unit)
{
    unsigned vt = unit > 0x10000 ? rd32(unit) : 0, fn = vt > 0x10000 ? rd32(vt + 0x10) : 0;
    if (fn < 0x401000u || fn > 0xF00000u)
        return 0;
    unsigned dti = ((unsigned (FC *)(unsigned))(uintptr_t)fn)(unit), id = dti > 0x10000 ? rd32(dti + 0x1C) & 0xF00FF0F0u : 0;
    return id >= 0x80011000u && id <= 0x800110B0u && !(id & 0xF) ? 1u << ((id - 0x80011000u) >> 4) : 0;
}
/* the class mask (shape + 0xBC) of the shape of zone i of a check (zone structure arr[i], id at +8, the world's shape table at world + 0x80), 0 when it cannot be read; the check has restored it by now */
static unsigned ia_zone_mask(unsigned self, unsigned prm, int i)
{
    unsigned cnt = rd32(prm + 0x14), arr = rd32(prm + 0x20), world = rd32(self + 0x50);
    if (i < 0 || (unsigned)i >= cnt || cnt > 32 || arr < 0x10000 || world < 0x10000)
        return 0;
    unsigned tab = rd32(world + 0x80), z = rd32(arr + 4u * (unsigned)i);
    if (tab < 0x10000 || z < 0x10000)
        return 0;
    unsigned id = rd32(z + 8), shape = id < 1024 ? rd32(tab + 4 * id) : 0;
    return shape > 0x10000 ? rd32(shape + 0xBC) : 0;
}
static void ia_zone_alias(unsigned self, unsigned prm)
{
    int own = capture_own_effective();
    unsigned ua = unit_by_slot((unsigned)own), ub = unit_by_slot((unsigned)(1 - own));
    if (!ua || !ub)
        return;
    unsigned ba = ia_class_bit(ua), bb = ia_class_bit(ub);
    if (!ba || !bb || ba == bb)
        return;
    int n = (int)rd32(prm + 0x14);
    unsigned data = rd32(self + 0x34), size = rd32(self + 0x38);
    if (n <= 0 || n > 512 || data < 0x10000 || (unsigned)n > size)
        return;
    DWORD now = GetTickCount();
    for (int i = 0; i < n; i++) {
        unsigned w = rd32(data + 4u * (unsigned)i), nw = w;
        if (!w)
            continue;
        ia_zone_seen |= w, ia_zone_ba = ba, ia_zone_bb = bb;
        if ((w & ba) && (w & bb))
            InterlockedIncrement(&ia_n_zone_both), ia_st_t_both = now;
        else if (w & ba)
            InterlockedIncrement(&ia_n_zone_hit_own);
        else if (w & bb)
            InterlockedIncrement(&ia_n_zone_hit_other);
        if ((w & ba) && !(w & bb))
            ia_st_t_own = now, InterlockedIncrement(&ia_n_zone_alias_own);
        else if ((w & bb) && !(w & ba))
            ia_st_t_other = now, InterlockedIncrement(&ia_n_zone_alias_other);
        nw = ck_zone_result(w, ba, bb, ia_zone_mask(self, prm, i));
        if (nw != w) {
            static volatile LONG zlog;
            if (InterlockedIncrement(&zlog) <= 60)
                r1_log("interact: zone alias: fsm %08x zone %d/%d result %08x -> %08x (own %08x bit %08x at (%.0f,%.0f,%.0f), other %08x bit %08x at (%.0f,%.0f,%.0f))", self, i, n, w, nw, ua, ba, (double)rdf_(ua + 0x40), (double)rdf_(ua + 0x44), (double)rdf_(ua + 0x48),
                       ub, bb, (double)rdf_(ub + 0x40), (double)rdf_(ub + 0x44), (double)rdf_(ub + 0x48));
            wr32(data + 4u * (unsigned)i, nw);
        }
    }
}
/* fix026p LAB (`cap ia zones`): every distinct zone-check action seen (self, prm), dumped on request: the zone structures (id at +8, the shape data) and the result words */
#define IA_ZN_MAX 160
static volatile unsigned ia_zn_self[IA_ZN_MAX], ia_zn_prm[IA_ZN_MAX];
static volatile LONG ia_zn_n;
static void ia_zn_note(unsigned self, unsigned prm)
{
    LONG n = ia_zn_n;
    for (LONG i = 0; i < n && i < IA_ZN_MAX; i++)
        if (ia_zn_self[i] == self && ia_zn_prm[i] == prm)
            return;
    if (n < IA_ZN_MAX) {
        ia_zn_self[n] = self, ia_zn_prm[n] = prm;
        ia_zn_n = n + 1;
        /* rel027z LAB: the resource's name (inline at world + 8 like the demo slots' resources) and the zone ids of the check, once per check (the examine zones of 1-2 are found by name) */
        unsigned world = rd32(self + 0x50), cnt = rd32(prm + 0x14), arr = rd32(prm + 0x20);
        char nm[64] = "?";
        if (world > 0x10000) {
            char tmp[64];
            memset(tmp, 0, sizeof tmp);
            if (r1_safe_read((void *)(size_t)(world + 8), tmp, sizeof tmp - 1)) {
                int k = 0;
                while (k < 62 && tmp[k] >= 0x20 && tmp[k] < 0x7F)
                    k++;
                if (k >= 3) snprintf(nm, sizeof nm, "%.*s", k, tmp);
            }
        }
        char ids[96] = "";
        for (unsigned i = 0; i < cnt && i < 8 && arr > 0x10000; i++) {
            unsigned z = rd32(arr + 4 * i);
            snprintf(ids + strlen(ids), sizeof ids - strlen(ids), "%s%u", i ? "," : "", z > 0x10000 ? rd32(z + 8) : 9999u);
        }
        r1_log("zones: new check #%ld fsm %08x prm %08x world %08x name '%s' zones %u (ids %s)", (long)n, self, prm, world, nm, cnt, ids);
    }
}
static void ia_zn_dump(int want)   /* want >= 0: only the zones with that id (and their shape); -1 = every zone, short */
{
    int own = capture_own_effective();
    unsigned ua = unit_by_slot((unsigned)own), ub = unit_by_slot((unsigned)(1 - own));
    r1_log("zones: %ld checks seen; own %08x at (%.0f,%.0f,%.0f) other %08x at (%.0f,%.0f,%.0f); filter id %d", (long)ia_zn_n, ua, (double)rdf_(ua + 0x40), (double)rdf_(ua + 0x44), (double)rdf_(ua + 0x48), ub, (double)rdf_(ub + 0x40), (double)rdf_(ub + 0x44), (double)rdf_(ub + 0x48), want);
    for (LONG k = 0; k < ia_zn_n && k < IA_ZN_MAX; k++) {
        unsigned self = ia_zn_self[k], prm = ia_zn_prm[k], n = rd32(prm + 0x14), arr = rd32(prm + 0x20), data = rd32(self + 0x34);
        if (n == 0 || n > 16 || arr < 0x10000)
            continue;
        for (unsigned i = 0; i < n; i++) {
            unsigned z = rd32(arr + 4 * i), id = z > 0x10000 ? rd32(z + 8) : 0xFFFFFFFFu;
            if (z < 0x10000 || (want >= 0 && (int)id != want))
                continue;
            unsigned world = rd32(self + 0x48 + 8), tab = world > 0x10000 ? rd32(world + 0x80) : 0, shape = tab > 0x10000 && id < 512 ? rd32(tab + 4 * id) : 0;
            r1_log("zones: [%ld] fsm %08x zone %u/%u id %u grp %08x result %08x world %08x shape %08x", (long)k, self, i, n, id, rd32(z + 12), data > 0x10000 ? rd32(data + 4 * i) : 0, world, shape);
            for (unsigned o = 0; shape > 0x10000 && o < 0xC0; o += 0x20)
                r1_log("zones:    shape+%02x: %08x %08x %08x %08x %08x %08x %08x %08x | %.1f %.1f %.1f %.1f %.1f %.1f", o, rd32(shape + o), rd32(shape + o + 4), rd32(shape + o + 8), rd32(shape + o + 12), rd32(shape + o + 16), rd32(shape + o + 20), rd32(shape + o + 24), rd32(shape + o + 28),
                       (double)rdf_(shape + o), (double)rdf_(shape + o + 4), (double)rdf_(shape + o + 8), (double)rdf_(shape + o + 12), (double)rdf_(shape + o + 16), (double)rdf_(shape + o + 20));
        }
    }
}
/* fix026p: the zone SHAPES carry a class mask (shape + 0xBC, bit k = class value 1<<k; the test 0x6D34D0 skips every unit whose class bit is not in it): the lead's story zones have Jill's bit (2) and not
 * Parker's (4), so a second human of the other class is never inside (proven live: f26p_a2 goggle zone shape +0xB8 = 1, +0xBC = 0xFFFFFFC2). During the check the mask gets the other local human's class bit
 * (and back afterwards), so his hit is real, with his own position, and the aliasing below makes it count for the FSM. Switch `cap ia zmask 0|1`. */
static volatile int ia_sw_zmask = 1;
static volatile LONG ia_n_zmask;
#define IA_ZM_MAX 64
static unsigned ia_zm_addr[IA_ZM_MAX], ia_zm_old[IA_ZM_MAX];
static unsigned ia_zmask_widen(unsigned self, unsigned prm)
{
    unsigned n = 0;
    int own = capture_own_effective();
    unsigned ua = unit_by_slot((unsigned)own), ub = unit_by_slot((unsigned)(1 - own));
    unsigned ba = ua ? ia_class_bit(ua) : 0, bb = ub ? ia_class_bit(ub) : 0;
    if (!ba || !bb || ba == bb)
        return 0;
    unsigned cnt = rd32(prm + 0x14), arr = rd32(prm + 0x20), world = rd32(self + 0x50);
    if (cnt == 0 || cnt > 32 || arr < 0x10000 || world < 0x10000)
        return 0;
    unsigned tab = rd32(world + 0x80);
    if (tab < 0x10000)
        return 0;
    for (unsigned i = 0; i < cnt && n < IA_ZM_MAX; i++) {
        unsigned z = rd32(arr + 4 * i), id = z > 0x10000 ? rd32(z + 8) : 0xFFFFFFFFu, shape = id < 1024 ? rd32(tab + 4 * id) : 0;
        if (shape < 0x10000)
            continue;
        unsigned m = rd32(shape + 0xBC), add = 0;
        if ((m & ba) && !(m & bb))
            add = bb;
        else if ((m & bb) && !(m & ba))
            add = ba;
        if (!add)
            continue;
        int dup = 0;
        for (unsigned k = 0; k < n; k++)
            dup |= ia_zm_addr[k] == shape + 0xBC;
        if (dup)
            continue;
        ia_zm_addr[n] = shape + 0xBC, ia_zm_old[n] = m, n++;
        wr32(shape + 0xBC, m | add);
    }
    return n;
}
/* rel027z (owner item 4, chapter 2 start): the story's ledge zone of 1-2 (`game\scene\12\12_00\12_00_s200_obrevent`, zone data 1: the node "atari_check" of 12_00_event_s200_obr) puts the main character's TPS camera
 * on the top-down offset set 1 (ChangeTPSCameraOffset, the camera of viewport 0 = the first human's) and starts the demo 12_020_0 (whole view, 30 s) as soon as anybody stands at the edge. With the zone mask
 * widened for the second human, HIS arrival at the edge did that to the first human, who was still somewhere on the platform: strange camera for him, one whole view for 30 s, no view for the second human.
 * That check is not widened (the second human's jump is his own action command, it does not need the story zone); the first human at the edge starts the scene as in the stock game. `cap ia ledge 0|1`. */
static volatile int ia_sw_ledge = 1;
static volatile LONG ia_n_ledge;
static int ia_zone_is_ledge(unsigned self, unsigned prm)
{
    static unsigned c_self[16], c_prm[16];
    static int c_val[16], c_n;
    for (int i = 0; i < c_n; i++)
        if (c_self[i] == self && c_prm[i] == prm)
            return c_val[i];
    int val = 0;
    unsigned world = rd32(self + 0x50), cnt = rd32(prm + 0x14), arr = rd32(prm + 0x20);
    if (world > 0x10000 && cnt > 0 && cnt <= 16 && arr > 0x10000) {
        char tmp[96];
        memset(tmp, 0, sizeof tmp);
        if (r1_safe_read((void *)(size_t)(world + 8), tmp, sizeof tmp - 1) && strstr(tmp, "12_00_s200_obrevent"))
            for (unsigned i = 0; i < cnt; i++) {
                unsigned z = rd32(arr + 4 * i);
                if (z > 0x10000 && rd32(z + 8) == 1)
                    val = 1;
            }
    }
    if (c_n < 16)
        c_self[c_n] = self, c_prm[c_n] = prm, c_val[c_n] = val, c_n++;
    if (val)
        r1_log("interact: zone check %08x (params %08x) is the 1-2 ledge zone: the second human's class is not added to it", self, prm);
    return val;
}
static unsigned FC hook_zone(unsigned self, unsigned edx, unsigned prm, unsigned prm2)
{
    unsigned nw = 0;
    if (ia_live && ia_sw_zone && ia_sw_zmask && prm > 0x10000) {
        if (ia_sw_ledge && ia_zone_is_ledge(self, prm))
            InterlockedIncrement(&ia_n_ledge);
        else
            nw = ia_zmask_widen(self, prm);
    }
    unsigned r = orig_zone(self, edx, prm, prm2);
    for (unsigned k = nw; k-- > 0;)
        wr32(ia_zm_addr[k], ia_zm_old[k]);
    if (nw)
        InterlockedAdd(&ia_n_zmask, (LONG)nw);
    if (ia_live && prm > 0x10000)
        ia_zn_note(self, prm);
    if (ia_live && ia_sw_zone && prm > 0x10000) {
        InterlockedIncrement(&ia_n_zone_calls);
        ia_zone_alias(self, prm);
    }
    return r;
}

/* EventCollisionHitCharaCheck (0x74C2B0, the other zone action: its param +8 is a MASK of the classes that count, result byte this + 0x9BC): when the stock check says "nobody of those classes", the mask
 * gets the other local human's class bit as well and the check runs again; owner times as in ia_zone_alias. */
#define IA_FN_HCC 0x74C2B0u
static hk_t hk_hcc;
static unsigned (FC *orig_hcc)(unsigned, unsigned, unsigned, unsigned);
static volatile LONG ia_n_hcc_calls, ia_n_hcc_alias_own, ia_n_hcc_alias_other;
static unsigned FC hook_hcc(unsigned self, unsigned edx, unsigned prm, unsigned prm2)
{
    unsigned r = orig_hcc(self, edx, prm, prm2);
    if (ia_live && ia_sw_zone && prm > 0x10000) {
        int own = capture_own_effective();
        unsigned ua = unit_by_slot((unsigned)own), ub = unit_by_slot((unsigned)(1 - own));
        unsigned ba = ua ? ia_class_bit(ua) : 0, bb = ub ? ia_class_bit(ub) : 0;
        InterlockedIncrement(&ia_n_hcc_calls);
        if (ba && bb && ba != bb) {
            unsigned mask = rd32(prm + 8), res = rd32(self + 0x9BC) & 0xFFu;
            DWORD now = GetTickCount();
            static volatile LONG hlog;
            if (InterlockedIncrement(&hlog) <= 12)
                r1_log("interact: hit-chara check %08x prm %08x mask %08x result %u (classes own %08x other %08x)", self, prm, mask, res, ba, bb);
            if (res == 1 && (mask & ba) && !(mask & bb))
                ia_st_t_own = now;
            else if (res == 1 && (mask & bb) && !(mask & ba))
                ia_st_t_other = now;
            else if (res == 0 && ((mask & ba) != 0) != ((mask & bb) != 0)) {
                unsigned widened = mask | ba | bb;
                wr32(prm + 8, widened);
                orig_hcc(self, edx, prm, prm2);
                wr32(prm + 8, mask);
                if ((rd32(self + 0x9BC) & 0xFFu) == 1) {
                    if (mask & ba)
                        ia_st_t_other = now, InterlockedIncrement(&ia_n_hcc_alias_other);
                    else
                        ia_st_t_own = now, InterlockedIncrement(&ia_n_hcc_alias_own);
                }
            }
        }
    }
    return r;
}

/* rel032 (tester item 6, 3-1 elevator: Parker kept calling Jessica with both inside): the lift's "who is inside" word (uTerragrigiaElevator + 0xFC8, FUN_0064F3A0, read by FsmIsPossibleControlElevator 0x74C350
 * as 1 = both, 2 = the player only, 3 = an enemy, 4 = the partner only) tells the player from the partner by the unit's kind (FUN_006A7C20: kind +0xE30 == 2 = the AI partner): the stock Jessica is kind 2, the
 * captured second human is kind 1, so two humans inside were two "players" (word 2: 31_045_2 WaitPartner, message 82 "Jessica, what are you waiting for?!", for ever). During the call the second human (slot 1) is
 * the partner (kind 2, back right after) = the stock answer for a player and a partner inside. */
#define IA_FN_ELEV 0x64F3A0u
static hk_t hk_elev;
static void (FC *orig_elev)(unsigned, unsigned);
static volatile LONG ia_n_elev;
static volatile int ia_sw_elev = 1;   /* `cap ia elev 0|1` */
static volatile unsigned ia_elev_last = 99;
static void FC hook_elev(unsigned self, unsigned edx)
{
    unsigned ub = 0;
    if (ia_live && ia_sw_zone && ia_sw_elev) {
        ub = unit_by_slot(1u);
        if (ub < 0x10000u || rd32(ub + 0xE30u) != 1u || unit_by_slot(0u) < 0x10000u)
            ub = 0;
    }
    if (ub)
        wr32(ub + 0xE30u, 2u);
    orig_elev(self, edx);
    if (ub) {
        static volatile LONG elog;
        unsigned w = rd32(self + 0xFC8u);
        wr32(ub + 0xE30u, 1u);
        InterlockedIncrement(&ia_n_elev);
        if (w != ia_elev_last && InterlockedIncrement(&elog) <= 40)
            r1_log("interact: lift %08x who-is-inside word %u (the second human counts as the partner while it is made)", self, w);
        ia_elev_last = w;
    }
}

/* LAB (fix026i): `cap ia sprprobe 1` puts a counting stub in front of every virtual function (slots 0..31) of uGUI_ActionIcon (vtable 0x107FF90): per slot, how often it runs while which viewport
 * ([0x116C3E4] & 3) is current; shown by `cap ia`. Finds the function that draws the sprite once per viewport. */
static volatile LONG ia_probe_cnt[32][4];
static int ia_probe_on;
static void ia_probe_install(void)
{
    if (ia_probe_on || !AD.view_idx_ptr)
        return;
    unsigned char *mem = (unsigned char *)VirtualAlloc(NULL, 32 * 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    DWORD old;
    if (!mem || !VirtualProtect((void *)0x107FF90u, 32 * 4, PAGE_READWRITE, &old))
        return;
    for (unsigned i = 0; i < 32; i++) {
        unsigned orig = rd32(0x107FF90u + 4 * i);
        unsigned char *q = mem + i * 32, *w = q;
        *w++ = 0x50;
        *w++ = 0xA1, *(unsigned *)w = AD.view_idx_ptr, w += 4;
        *w++ = 0x83, *w++ = 0xE0, *w++ = 0x03;
        *w++ = 0xF0, *w++ = 0xFF, *w++ = 0x04, *w++ = 0x85, *(unsigned *)w = (unsigned)(uintptr_t)&ia_probe_cnt[i][0], w += 4;
        *w++ = 0x58;
        *w++ = 0xE9, *(int *)w = (int)(orig - (unsigned)(uintptr_t)(w + 4)), w += 4;
        *(unsigned *)(0x107FF90u + 4 * i) = (unsigned)(uintptr_t)q;
    }
    VirtualProtect((void *)0x107FF90u, 32 * 4, old, &old);
    ia_probe_on = 1;
}
static int ia_probe_text(char *out, int size)
{
    int o = 0;
    for (int i = 0; i < 32 && o < size - 80; i++)
        if (ia_probe_cnt[i][0] | ia_probe_cnt[i][1] | ia_probe_cnt[i][2] | ia_probe_cnt[i][3])
            o += snprintf(out + o, (size_t)(size - o), "\n  probe slot %d: view0/1/2/3 = %ld/%ld/%ld/%ld", i, (long)ia_probe_cnt[i][0], (long)ia_probe_cnt[i][1], (long)ia_probe_cnt[i][2], (long)ia_probe_cnt[i][3]);
    return o;
}

/* the prompt icon of an object / item (its command: objects +0xF3C is a pointer, items have it embedded at +0xFB0; the icon pointer is command+0xE0, uActionIcon3D 0xFEC448 / 2D 0xFEC370) */
static unsigned ia_icon_of(unsigned unit, int item)
{
    unsigned cmd = item ? unit + 0xFB0 : rd32(unit + 0xF3C);
    if (!cmd || cmd < 0x10000)
        return 0;
    unsigned icon = rd32(cmd + 0xE0);
    if (!icon || icon < 0x10000)
        return 0;
    unsigned vt = rd32(icon);
    return vt == 0xFEC448u || vt == 0xFEC370u ? icon : 0;
}
static volatile LONG ia_n_icon_set, ia_n_icon_back;
static void ia_icon_view(unsigned unit, int item, int other)
{
    unsigned icon = ia_icon_of(unit, item);
    if (!icon)
        return;
    unsigned fl = rd32(icon + 0xC), want = ia_icon_flags(fl, other, ia_view ? ia_view : 2u);
    if (want != fl && wr32(icon + 0xC, want)) {
        if (other) {
            if (InterlockedIncrement(&ia_n_icon_set) <= 12)
                r1_log("interact: the prompt icon %08x of %s %08x is now made for the other human's viewport (flags %08x -> %08x)", icon, item ? "item" : "object", unit, fl, want);
        } else
            InterlockedIncrement(&ia_n_icon_back);
    }
}

/* ---- LAB diagnostics (`cap ia diag 1`): a timeline of the operated objects' state machines and the own-slot queries of the object / event code that run WITHOUT the thread scope ----
 * (fix022 sd10: the door of the second human stayed in KnobHandOnPlayerState with phase 1 for ever and the game never called the state's update: who answers what, when) */
static volatile int ia_diag;
#define IA_DG_MAX 160
static struct { unsigned ret, ans; int scoped; } ia_dg_seen[IA_DG_MAX];
static volatile LONG ia_dg_n;
static void ia_diag_own(unsigned ret, unsigned ans, int scoped)
{
    if (!ia_live || ret < 0x600000u || ret >= 0x690000u)
        return;
    LONG n = ia_dg_n;
    for (LONG i = 0; i < n && i < IA_DG_MAX; i++)
        if (ia_dg_seen[i].ret == ret && ia_dg_seen[i].ans == ans && ia_dg_seen[i].scoped == scoped)
            return;
    LONG k = InterlockedIncrement(&ia_dg_n) - 1;
    if (k >= IA_DG_MAX)
        return;
    ia_dg_seen[k].ret = ret, ia_dg_seen[k].ans = ans, ia_dg_seen[k].scoped = scoped;
    r1_log("interact-diag: own-slot query from %08x answered %u (%s), thread %lu", ret, ans, scoped ? "scoped" : "real own slot", (unsigned long)GetCurrentThreadId());
}
/* the id of the current state of a state manager (what FUN_0049C3E0 returns: the DTI id of the state class, read without calling code) */
static unsigned ia_sid(unsigned mgr)
{
    unsigned st = mgr ? rd32(mgr + 0x14) : 0, vt, fn, dti;
    unsigned char b = 0;
    if (st < 0x10000 || (vt = rd32(st)) < 0x10000 || (fn = rd32(vt + 0x10)) < 0x10000 || !r1_safe_read((void *)fn, &b, 1) || b != 0xB8)
        return 0;
    dti = rd32(fn + 1);
    return dti < 0x10000 ? 0 : rd32(dti + 0x1C);
}
/* the ticks (uCallThink 0x6C9800) of the watched state managers: [0] in the other human's context, [1] not (= the first human's) */
static struct { unsigned mgr; volatile LONG n[2]; } ia_dg_watch[4];
static void ia_diag_think(unsigned mgr, int matched)
{
    for (int i = 0; i < 4; i++)
        if (ia_dg_watch[i].mgr == mgr) {
            InterlockedIncrement(&ia_dg_watch[i].n[matched ? 0 : 1]);
            return;
        }
}
/* LAB: `cap ia objs [class filter]` lists the world objects (sArrange +0xBC) and the items (+0xA8) with class, position, serial, kind / owner and the state id */
static void ia_list_objs(char *out, int size, const char *filter)
{
    unsigned sa = rd32(0x11695C4u);
    int o = snprintf(out, (size_t)size, "sArrange %08x (class filter '%s')", sa, filter && filter[0] ? filter : "-");
    static const struct { unsigned off; const char *nm; } lists[3] = {{0xBCu, "obj"}, {0xA8u, "item"}, {0x94u, "weap"}};
    for (int l = 0; l < 3 && sa; l++) {
        unsigned cnt = rd32(sa + lists[l].off + 4), arr = rd32(sa + lists[l].off + 0x10);
        if (cnt > 2000 || !arr)
            continue;
        for (unsigned i = 0; i < cnt && o < size - 240; i++) {
            unsigned e = rd32(arr + 4 * i), u = e ? rd32(e + 4) : 0;
            if (!u || u < 0x10000)
                continue;
            char cn[64] = "?";
            classes_object_name(u, cn, sizeof cn);
            if (filter && filter[0] && filter[0] != '-' && !strstr(cn, filter))
                continue;
            unsigned char spent = 0;
            if (l >= 1)
                r1_safe_read((void *)(e + 0xD8), &spent, 1);
            unsigned mgr = l == 0 ? rd32(u + 0xE80) : 0;
            o += snprintf(out + o, (size_t)(size - o), "\n%s %08x %-24s (%.0f,%.0f,%.0f) cls %08x serial %u kind %u owner %u state %08x spent %u", lists[l].nm, u, cn, (double)rdf_(u + 0x40),
                          (double)rdf_(u + 0x44), (double)rdf_(u + 0x48), rd32(u + 0xE28), rd32(u + 0xE2C), rd32(u + 0xE30), rd32(u + 0xE7C), mgr ? ia_sid(mgr) : 0u, (unsigned)spent);
        }
    }
}
/* LAB (fix026i): `cap ia cmds` lists the registered action commands of sActionCommand (0x1169390: nodes [m+0x38]..[m+0x3C], next +8, command +0x10) with class, mode, priority, icon and raw words */
static void ia_list_cmds(char *out, int size)
{
    unsigned m = rd32(0x1169390u), n = m ? rd32(m + 0x38) : 0, e = m ? rd32(m + 0x3C) : 0;
    int o = snprintf(out, (size_t)size, "sActionCommand %08x nodes %08x..%08x", m, n, e);
    unsigned ua = unit_by_slot((unsigned)capture_own_effective()), ub = unit_by_slot((unsigned)(1 - capture_own_effective()));
    o += snprintf(out + o, (size_t)(size - o), " | A %08x (%.0f,%.0f,%.0f) B %08x (%.0f,%.0f,%.0f)", ua, (double)rdf_(ua + 0x40), (double)rdf_(ua + 0x44), (double)rdf_(ua + 0x48), ub, (double)rdf_(ub + 0x40), (double)rdf_(ub + 0x44), (double)rdf_(ub + 0x48));
    for (int k = 0; n && n != e && k < 10 && o < size - 900; k++, n = rd32(n + 8)) {
        unsigned c = rd32(n + 0x10), icon = c > 0x10000 ? rd32(c + 0xE0) : 0;
        {
            unsigned uw = 0;
            int uo = ia_unit_owner(c, &uw);
            o += snprintf(out + o, (size_t)(size - o), "\nunit-owner of %08x: %s (unit offset %x%s) | scans %ld other %ld own %ld", c, uo == 1 ? "the OTHER human" : uo == 0 ? "the own human" : "none", uw & 0xFFFFu, uw & 0x10000u ? " via a pointer" : "", (long)ia_n_uo_scans, (long)ia_n_uo_other, (long)ia_n_uo_own);
        }
        o += snprintf(out + o, (size_t)(size - o), "\ncmd %08x (pcs %08x story %d) vt %08x mode %u pri %u icon %08x ivt %08x w:", c, rd32(0x116A34Cu), ia_is_story_cmd(c), c > 0x10000 ? rd32(c) : 0, c > 0x10000 ? rd32(c + 0xC) : 0, c > 0x10000 ? rd32(c + 0x18) : 0, icon, icon > 0x10000 ? rd32(icon) : 0);
        for (unsigned w = 4; c > 0x10000 && w < 0x40; w += 4)
            o += snprintf(out + o, (size_t)(size - o), " %x", rd32(c + w));
        {   /* fix026p: where is the prompt's anchor? consecutive float triples that look like a world position (y about -600, x and z in range) in the command (+0..0x1F0) and in the icon (+0..0x300) */
            for (int part = 0; part < 2; part++) {
                unsigned base = part ? icon : c, len = part ? 0x300u : 0x1F0u;
                for (unsigned w = 0; base > 0x10000 && w + 12 <= len; w += 4) {
                    float x = rdf_(base + w), y = rdf_(base + w + 4), z = rdf_(base + w + 8);
                    if (y > -700.f && y < -100.f && x > -3000.f && x < 3000.f && z > 5000.f && z < 20000.f)
                        o += snprintf(out + o, (size_t)(size - o), "\n  anchor? %s+%x (%.0f,%.0f,%.0f)", part ? "icon" : "cmd", w, (double)x, (double)y, (double)z);
                }
            }
        }
        if (icon > 0x10000) {
            o += snprintf(out + o, (size_t)(size - o), "\n  icon:");
            for (unsigned w = 4; w < 0x80; w += 4)
                o += snprintf(out + o, (size_t)(size - o), " %x", rd32(icon + w));
        }
    }
}
/* rel027u (B2): the action command of a human's unit (unit + 0x12A8) is set up by the unit's init (FUN_006C742D area, 0x6C7689) ONLY when the unit is a human (kind 1) at that moment: it binds five member
 * functions of the unit to the command (+0x34 / +0x40 / +0x4C / +0x58 / +0x64: button read 0xF08370, execute 0x6A9AA0, 0x6B0480, gate 0x6BA0D0, 0x6BA170; each a std::function-like triple {pointer to an
 * allocated {fn, unit}, invoker, manager 0x6820D0}). The second human's unit was created as the AI partner (kind 2): his command stays UNBOUND, the ledge / story zone still configures its type, id and
 * icon (the prompt shows, A turns the mode to 2) but nothing executes it: the jump down of the chapter 2 start (B2). ia_unit_bind() makes the same five bindings for a unit whose command has none.
 * The allocator is the engine's (global 0x11859D4, vtable +0x20 alloc(size, align); the manager frees with +0x30). Switch `cap ia ubind 0|1` (LAB), default 1. */
static volatile int ia_sw_ubind = 1;
static volatile LONG ia_n_ubind, ia_n_unbind;
/* the bindings WE made (unit, command, the first pointer): taken off again when the unit is no human of ours any more (the AI partner of a solo part keeps the stock, unbound command) */
#define UB_N 4
static struct { unsigned unit, cmd, ptr; DWORD free_since; } ub_tab[UB_N];
typedef void *(TC *eng_alloc_fn)(void *self, unsigned size, unsigned align);
static int ia_unit_bind(unsigned unit)
{
    static const struct { unsigned fn, inv; } B[5] = {{0xF08370u, 0x753F50u}, {0x6A9AA0u, 0x778C90u}, {0x6B0480u, 0x778C90u}, {0x6BA0D0u, 0x753F50u}, {0x6BA170u, 0x753F50u}};
    static int ok = -1;
    if (!unit)
        return -1;
    unsigned c = rd32(unit + 0x12A8u);
    if (c < 0x10000u || rd32(c) != 0xFEBBA8u)
        return -1;
    if (rd32(c + 0x34u) || rd32(c + 0x58u))
        return 0;   /* already bound (stock human, or by us) */
    if (ok < 0) {   /* the supported build only: the five functions begin as the stock ones and the manager is the std::function manager */
        static const struct { unsigned va; unsigned char b[3]; } pro[] = {{0x6A9AA0u, {0x55, 0x8B, 0xEC}}, {0x6BA0D0u, {0x56, 0x8B, 0xF1}}, {0x6B0480u, {0xE8, 0xCB, 0xFE}}, {0x6820D0u, {0x8B, 0x44, 0x24}}, {0x753F50u, {0x8B, 0x44, 0x24}}, {0x778C90u, {0x8B, 0x44, 0x24}}};
        ok = 1;
        for (unsigned i = 0; i < sizeof pro / sizeof pro[0]; i++) {
            unsigned char cur[3];
            if (!r1_safe_read((const void *)(uintptr_t)pro[i].va, cur, 3) || memcmp(cur, pro[i].b, 3))
                ok = 0;
        }
        if (!ok)
            r1_log("capture: the unit command binders differ from the supported build: the second human's unit command is left unbound");
    }
    unsigned al = rd32(0x11859D4u);
    if (!ok || al < 0x10000u)
        return -1;
    eng_alloc_fn alloc = (eng_alloc_fn)(uintptr_t)rd32(rd32(al) + 0x20u);
    if (!alloc)
        return -1;
    unsigned ptrs[5];
    for (int k = 0; k < 5; k++) {
        unsigned *o = (unsigned *)alloc((void *)(uintptr_t)al, 8, 0x10);
        if (!o)
            return -1;   /* (the few already made are leaked, never bound) */
        o[0] = B[k].fn, o[1] = unit;
        ptrs[k] = (unsigned)(uintptr_t)o;
    }
    for (int k = 0; k < 5; k++) {   /* the cmd's functors: {pointer, invoker, manager}; the pointer last of the first so that a reader never sees a half-made one */
        unsigned f = c + 0x34u + 0xCu * (unsigned)k;
        wr32(f + 4, B[k].inv), wr32(f + 8, 0x6820D0u), wr32(f, ptrs[k]);
    }
    for (int k = 0; k < UB_N; k++)
        if (!ub_tab[k].unit) {
            ub_tab[k].unit = unit, ub_tab[k].cmd = c, ub_tab[k].ptr = ptrs[0], ub_tab[k].free_since = 0;
            break;
        }
    InterlockedIncrement(&ia_n_ubind);
    r1_log("capture: the action command %08x of unit %08x (slot field %u) had no bindings: the stock five were made for him (#%ld)", c, unit, rd32(unit + 0xE2C), (long)ia_n_ubind);
    return 1;
}
/* every pass (the game thread, pass start): a human we control (a captured unit) whose command has no bindings gets them; cheap (two reads) once bound; at most every 100 ms */
static void ubind_pass(void)
{
    static DWORD last;
    DWORD now = GetTickCount();
    if ((int)(now - last) < 100)
        return;
    last = now;
    for (int i = 0; ia_sw_ubind && hooks_on && i < MAXCAP; i++)
        if (caps[i].active && caps[i].flip && !caps[i].lost && caps[i].unit && is_player_class(caps[i].unit))
            ia_unit_bind(caps[i].unit);
    for (int k = 0; k < UB_N; k++) {   /* our bindings of a unit that is no captured human any more: removed after 2 s (the stock AI partner has none) */
        if (!ub_tab[k].unit)
            continue;
        int held = 0;
        for (int i = 0; i < MAXCAP; i++)
            if (caps[i].active && caps[i].flip && !caps[i].lost && caps[i].unit == ub_tab[k].unit)
                held = 1;
        if (held) {
            ub_tab[k].free_since = 0;
            continue;
        }
        if (!ub_tab[k].free_since)
            ub_tab[k].free_since = now | 1u;
        if (ck_age_ms(now, ub_tab[k].free_since) < 2000u)
            continue;
        unsigned u = ub_tab[k].unit, c = ub_tab[k].cmd;
        if (is_player_class(u) && rd32(u + 0x12A8u) == c && rd32(c) == 0xFEBBA8u && rd32(c + 0x34u) == ub_tab[k].ptr) {
            for (unsigned f = c + 0x34u; f < c + 0x34u + 5u * 0xCu; f += 4)
                wr32(f, 0);   /* (the five small objects are left to the allocator: 80 bytes) */
            InterlockedIncrement(&ia_n_unbind);
            r1_log("capture: unit %08x is no human of ours any more: the bindings we made for its action command %08x were taken off (#%ld)", u, c, (long)ia_n_unbind);
        }
        memset(&ub_tab[k], 0, sizeof ub_tab[k]);
    }
}
/* LAB (rel027u B2): `cap ia ucmd <slot>`: the command in the unit slot +0x12A8 of the human of that unit slot (words +0..0x13C, the callbacks at +0x34 / +0x58, mode, target +0x70, flags +0x14) and the unit's state words */
static void ia_ucmd(char *out, int size, unsigned slot)
{
    unsigned u = unit_by_slot(slot), c = u ? rd32(u + 0x12A8) : 0;
    int o = snprintf(out, (size_t)size, "ucmd slot %u unit %08x pos (%.0f,%.0f,%.0f) E1C %08x F14 %08x F3C %08x F44 %08x low %u cmd %08x vt %08x mode %u", slot, u, (double)rdf_(u + 0x40), (double)rdf_(u + 0x44), (double)rdf_(u + 0x48), rd32(u + 0xE1C), rd32(u + 0xF14), rd32(u + 0xF3C), rd32(u + 0xF44),
                     rd32(rd32(u + 0xE80) + 0x3C), c, c > 0x10000 ? rd32(c) : 0, c > 0x10000 ? rd32(c + 0xC) : 0);
    for (unsigned w = 4; c > 0x10000 && w < 0x140 && o < size - 40; w += 4)
        o += snprintf(out + o, (size_t)(size - o), "%s%x", (w & 0x1F) == 4 ? "\n +4:" : " ", rd32(c + w));
    o += snprintf(out + o, (size_t)(size - o), "\n unit +12AC:");
    for (unsigned w = 0x12ACu; u && w < 0x12E0u; w += 4)
        o += snprintf(out + o, (size_t)(size - o), " %x", rd32(u + w));
    /* the five std::function-like binders of the command (+0x34 / +0x40 / +0x4C / +0x58 / +0x64: pointer, invoker, manager): the bound member function and its object */
    for (unsigned k = 0; c > 0x10000 && k < 5 && o < size - 120; k++) {
        unsigned f = c + 0x34u + 0xCu * k, bp = rd32(f);
        o += snprintf(out + o, (size_t)(size - o), "\n bind+%x: ptr %08x fn %08x this %08x [+8] %08x [+C] %08x", 0x34u + 0xCu * k, bp, bp > 0x10000 ? rd32(bp) : 0, bp > 0x10000 ? rd32(bp + 4) : 0, bp > 0x10000 ? rd32(bp + 8) : 0, bp > 0x10000 ? rd32(bp + 12) : 0);
    }
}
/* LAB: `cap ia packs [door unit]`: the motion pack manager (0x1169750: count +0x30, array +0x3C of packs with id +0x14, sub +0x18, state +0x24, 6 = loaded) and the motions of a door (its controller
 * +0xE88, layers 0 / 1: +0x298 / +0x29C and +0x2A4 / +0x2A8): FUN_006300C0 is true when the packs of both layers are loaded (or the layer has none). */
static void ia_list_packs(char *out, int size, unsigned door)
{
    unsigned mgr = rd32(0x1169750u), cnt = mgr ? rd32(mgr + 0x30) : 0, arr = mgr ? rd32(mgr + 0x3C) : 0;
    int o = snprintf(out, (size_t)size, "motion pack manager %08x: %u packs, array %08x", mgr, cnt, arr);
    unsigned ctl = door ? rd32(door + 0xE88) : 0, v[4] = {0, 0, 0, 0};
    if (ctl)
        v[0] = rd32(ctl + 0x298), v[1] = rd32(ctl + 0x29C), v[2] = rd32(ctl + 0x2A4), v[3] = rd32(ctl + 0x2A8);
    o += snprintf(out + o, (size_t)(size - o), "\ndoor %08x motion controller %08x: +298 %d +29C %d +2A4 %d +2A8 %d", door, ctl, (int)v[0], (int)v[1], (int)v[2], (int)v[3]);
    int hist[9] = {0};
    for (unsigned i = 0; i < cnt && i < 600 && arr; i++) {
        unsigned p = rd32(arr + 4 * i);
        if (!p)
            continue;
        unsigned id = rd32(p + 0x14), sub = rd32(p + 0x18), st = rd32(p + 0x24);
        hist[st < 8 ? st : 8]++;
        int m = 0;
        for (int l = 0; l < 2; l++)   /* both orders of (id, sub): which of the two controller fields is the pack id is not settled */
            if ((v[l] != 0xFFFFFFFFu && id == (v[l] & 0xFFF) && sub == (v[2 + l] & 0xF)) || (v[2 + l] != 0xFFFFFFFFu && id == (v[2 + l] & 0xFFF) && sub == (v[l] & 0xF)))
                m = 1;
        if (m && o < size - 120)
            o += snprintf(out + o, (size_t)(size - o), "\nmatch pack %08x id %u sub %u state %u", p, id, sub, st);
    }
    o += snprintf(out + o, (size_t)(size - o), "\nstates: %d/%d/%d/%d/%d/%d/%d/%d (other %d) for states 0..7", hist[0], hist[1], hist[2], hist[3], hist[4], hist[5], hist[6], hist[7], hist[8]);
}
/* the stall watchdog (interact1.h ia_stall_step): an object of the other human in KnobHandOn whose phase does not change goes back to Closed (runner request +0x18 := 2) */
static volatile LONG ia_n_stall;
static void ia_watchdog(const ia_tab *t, DWORD now)
{
    static struct { unsigned mgr; ia_stall_t s; } w[8];
    for (unsigned i = 0; i < t->n && i < 8; i++) {
        unsigned m = t->e[i].mgr;
        if (!m)
            continue;
        int k = -1, f = -1;
        for (int j = 0; j < 8; j++) {
            if (w[j].mgr == m)
                k = j;
            else if (!w[j].mgr && f < 0)
                f = j;
        }
        if (k < 0) {
            if (f < 0)
                continue;
            k = f, w[k].mgr = m, memset(&w[k].s, 0, sizeof w[k].s);
        }
        unsigned run = m + 8;
        if (ia_stall_step(&w[k].s, ia_sid(m) == IA_ID_KNOBHANDON, (int)rd32(run + 0x14), (uint32_t)now, IA_STALL_MS) && rd32(run + 0x18) == 0xFFFFFFFFu && wr32(run + 0x18, 2)) {
            InterlockedIncrement(&ia_n_stall);
            r1_log("interact: the door %08x of the other human stood %u ms in KnobHandOn phase %d (its motion resources are not loaded?): sent back to Closed", t->e[i].unit, IA_STALL_MS, (int)rd32(run + 0x14));
        }
    }
}
static void ia_diag_tick(const ia_tab *t, unsigned ub)
{
    static unsigned last[4][16];
    static volatile LONG nlog;
    static DWORD last_cnt;
    DWORD now = GetTickCount();
    for (unsigned i = 0; i < t->n && i < 4; i++) {
        unsigned m = t->e[i].mgr;
        if (!m)
            continue;
        ia_dg_watch[i].mgr = m;
        unsigned u = t->e[i].unit, run = m + 8, bm = rd32(ub + 0xE80);
        unsigned cur[16] = {ia_sid(m), rd32(u + 0xC), rd32(u + 0xE1C), rd32(run + 0x14), rd32(run + 0x18), ia_sid(bm), rd32(ub + 0xC), rd32(ub + 0xE1C), rd32(m + 0x48), rd32(run + 0x25) & 0xFF,
                            rd32(m + 0x3C), rd32(m + 0x40), rd32(bm + 0x3C), rd32(bm + 0x48), rd32(u + 0xE30), rd32(u + 0xE7C)};
        int chg = memcmp(cur, last[i], sizeof cur) != 0, per = (int)(now - last_cnt) >= 2000;
        if (!chg && !per)
            continue;
        memcpy(last[i], cur, sizeof cur);
        if (InterlockedIncrement(&nlog) > 900)
            return;
        r1_log("interact-diag: t=%lu object %08x%s: state %08x idx %d prev %d kind %u owner %u unit+C %08x E1C %08x runner phase %d req %d pending %u run+25 %u ticks other/first %ld/%ld | B: state %08x idx %d pending %u unit+C %08x E1C %08x "
               "at (%.0f,%.0f,%.0f)",
               (unsigned long)GetTickCount(), u, chg ? "" : " (periodic)", cur[0], (int)cur[10], (int)cur[11], cur[14], cur[15], cur[1], cur[2], (int)cur[3], (int)cur[4], cur[8], cur[9], (long)ia_dg_watch[i].n[0],
               (long)ia_dg_watch[i].n[1], cur[5], (int)cur[12], cur[13], cur[6], cur[7], (double)rdf_(ub + 0x40), (double)rdf_(ub + 0x44), (double)rdf_(ub + 0x48));
    }
    if ((int)(now - last_cnt) >= 2000)
        last_cnt = now;
}

/* the table pass, once per logic pass (game thread): the objects (sArrange+0xBC, class 0x8006xxxx) and items (+0xA8, 0x8004xxxx) within IA_KEEP of the other human, and who is nearest */
/* rel029a (issue #3, 2-1 two-person action): a uDoor2pBase object (the cave shutter, the fence gate ...) has ONE press path in the stock offline game: the own human's A (door+0xF40 = 2, read in phase 1 by
 * the closed state's update 0x6317A0, which takes the OWN unit) puts him into cDoor2pBaseWaitState_PL and the door goes to phase 2; the partner is then an AI that the door walks to its spot and puts into
 * the same wait state itself (6a7c20 = kind 2), a HUMAN partner skips that (phase 2 -> 4) and the door waits for his wait state for ever (FF1 / +0x1000 never set: the partner's wait state writes its slot
 * data into the door every frame, 0x635E50). In the split screen the second human's press was never read by the door in phase 2 (no prompt is registered after the first press) and in phase 1 it was
 * attributed to the first human (the tick runs in his context). The assist: (1) a human who presses A in reach of a door that has exactly ONE human waiting is put into the wait state by the engine's own
 * request (ChangeState 0x49C950(DTI 0x1175FA4 cDoor2pBaseWaitState_PL, door serial, Door2pBasePlayer_NetParam {vt 0x103792C, serial, side, flag}) on HIS state manager: the call the closed state's
 * update makes for the human that pressed, variant without the phase change); (2) the second human's press on an idle door sets door+0xF40 = 2 (the first human, who must be in reach too, is then the
 * starter by the stock path) and joins on the next scans. Both humans must press, both must be in reach (the two-person action is kept). `cap ia d2p 0|1` switch (LAB), default 1. */
#define D2P_REACH 420.0f
#define D2P_WAIT_DTI 0x1175FA4u
#define D2P_WAIT_VT 0x1037950u
#define D2P_NP_VT 0x103792Cu
typedef unsigned (TC *d2p_chg_fn)(unsigned mgr, unsigned dti, unsigned serial, void *param);
static volatile int ia_sw_d2p = 1;
static unsigned d2p_prev[2];
static unsigned d2p_pend_door[2];
static DWORD d2p_pend_t[2];
static volatile LONG ia_n_d2p_join, ia_n_d2p_start;
static unsigned d2p_lower_vt(unsigned unit)
{
    unsigned m = rd32(unit + 0xE80u), st = m > 0x10000u ? rd32(m + 0x14u) : 0u;
    return st > 0x10000u ? rd32(st) : 0u;
}
static int d2p_join(unsigned door, unsigned st, int j, unsigned ju)
{
    unsigned mgr = rd32(ju + 0xE80u);
    if (mgr < 0x10000u || d2p_lower_vt(ju) == D2P_WAIT_VT)
        return 0;
    unsigned char sd = 0, fl = 0;
    r1_safe_read((void *)(st + 0x18u), &sd, 1);
    r1_safe_read((void *)(door + 0xFB3u), &fl, 1);
    unsigned par[8] = {D2P_NP_VT, rd32(door + 0xE2Cu), 0, 0, 0, 0, 0, 0};
    ((unsigned char *)par)[8] = sd;   /* both humans' side bytes must be EQUAL for the door's both-ready test (door+0xFF2 == +0xFF3; live 2026-12-01: !sd = stuck, sd = opens) */
    ((unsigned char *)par)[9] = fl;
    unsigned r = ((d2p_chg_fn)(uintptr_t)0x49C950u)(mgr, D2P_WAIT_DTI, rd32(door + 0xE2Cu), par);
    if (InterlockedIncrement(&ia_n_d2p_join) <= 8)
        r1_log("interact: two-person door %08x: the human of slot %d (unit %08x) joins the human that waits: put into the wait state (side %u, flag %u): request %u", door, j, ju, (unsigned)sd, (unsigned)fl, r & 0xFF);
    return 1;
}
static void ia_door2p_assist(unsigned sa)
{
    unsigned hu[2], btn[2], edge[2];
    capu_t *hc[2];
    int own = capture_own_effective();
    if (!ia_sw_d2p || !sa)
        return;
    for (int s = 0; s < 2; s++) {
        hu[s] = unit_by_slot((unsigned)s);
        hc[s] = hu[s] ? cap_find(hu[s]) : NULL;
        btn[s] = hc[s] ? pad_buttons(hc[s]->pad) : 0u;
        edge[s] = (btn[s] & 0x1000u) && !(d2p_prev[s] & 0x1000u);
        d2p_prev[s] = btn[s];
    }
    if (!hu[0] || !hu[1] || !hc[0] || !hc[1])
        return;
    unsigned cnt = rd32(sa + 0xBCu + 4), arr = rd32(sa + 0xBCu + 0x10);
    if (cnt > 2000u || !arr)
        return;
    DWORD now = GetTickCount();
    for (unsigned i = 0; i < cnt; i++) {
        unsigned e = rd32(arr + 4 * i), u = e ? rd32(e + 4) : 0u;
        if (u < 0x10000u || !ia_is_door2p_vt(rd32(u)))
            continue;
        float x = rdf_(u + 0x40), y = rdf_(u + 0x44), z = rdf_(u + 0x48);
        int near_[2];
        for (int s = 0; s < 2; s++) {
            float dx = rdf_(hu[s] + 0x40) - x, dz = rdf_(hu[s] + 0x48) - z;
            near_[s] = dx * dx + dz * dz <= D2P_REACH * D2P_REACH && fabsf(rdf_(hu[s] + 0x44) - y) <= IA_DY;
        }
        unsigned mgr = rd32(u + 0xE80u), st = mgr > 0x10000u ? rd32(mgr + 0x14u) : 0u, run = st > 0x10000u ? rd32(st + 4) : 0u;
        if (run < 0x10000u)
            continue;
        unsigned ph = rd32(run + 0x14u);
        unsigned char w0 = 0, w1 = 0;
        r1_safe_read((void *)(u + 0xFF0u), &w0, 1);
        r1_safe_read((void *)(u + 0xFF1u), &w1, 1);
        for (int j = 0; j < 2; j++) {
            int waiting = j == 0 ? w0 != 0 : w1 != 0, other_waiting = j == 0 ? w1 != 0 : w0 != 0;
            int pend = d2p_pend_door[j] == u && d2p_pend_t[j] && (int32_t)(now - d2p_pend_t[j]) < 2500;
            if (ph >= 2u && ph <= 4u && !waiting && other_waiting && near_[j] && (edge[j] || pend)) {
                if (d2p_join(u, st, j, hu[j]))
                    d2p_pend_door[j] = 0, d2p_pend_t[j] = 0;
            } else if (ph < 2u && !w0 && !w1 && j != own && edge[j] && near_[j] && near_[1 - j] && rd32(u + 0xF40u) == 0u) {
                wr32(u + 0xF40u, 2u);   /* the starter by the stock path: the own human (in reach too) */
                d2p_pend_door[j] = u, d2p_pend_t[j] = now | 1u;
                if (InterlockedIncrement(&ia_n_d2p_start) <= 8)
                    r1_log("interact: two-person door %08x: the second human pressed first: the own human starts it (door+0xF40 = 2), the second human joins next", u);
            }
        }
    }
}

/* rel029a (B-net, d2pnet_game.inc / d2pn1.h): the network bridge of the two-person door uses these three: is it a uDoor2pBase, its phase / per-slot wait bytes / side + flag bytes,
 * and the engine's own request that puts the human of a slot (the partner's puppet here) into the door's wait state. */
int capture_is_door2p(unsigned unit) { return unit > 0x10000u && ia_is_door2p_vt(rd32(unit)); }
int capture_d2p_info(unsigned door, unsigned *phase, int *w0, int *w1, unsigned *side, unsigned *flag)
{
    if (!capture_is_door2p(door))
        return 0;
    unsigned mgr = rd32(door + 0xE80u), st = mgr > 0x10000u ? rd32(mgr + 0x14u) : 0u, run = st > 0x10000u ? rd32(st + 4) : 0u;
    if (run < 0x10000u)
        return 0;
    unsigned char a = 0, b = 0, sd = 0, fl = 0;
    r1_safe_read((void *)(door + 0xFF0u), &a, 1);
    r1_safe_read((void *)(door + 0xFF1u), &b, 1);
    r1_safe_read((void *)(st + 0x18u), &sd, 1);
    r1_safe_read((void *)(door + 0xFB3u), &fl, 1);
    *phase = rd32(run + 0x14u), *w0 = a != 0, *w1 = b != 0, *side = sd, *flag = fl;
    return 1;
}
int capture_d2p_join(unsigned door, int slot)
{
    unsigned unit = unit_by_slot((unsigned)slot);
    if (!capture_is_door2p(door) || !unit || slot < 0 || slot > 1)
        return 0;
    unsigned mgr = rd32(door + 0xE80u), st = mgr > 0x10000u ? rd32(mgr + 0x14u) : 0u;
    if (st < 0x10000u)
        return 0;
    return d2p_join(door, st, slot, unit);
}
/* LAB (rel029a, B-net): `cap ia d2plist` = every uDoor2pBase object in the list: phase, the per-slot wait data and both humans' lower state (works in a network session too) */
static void d2p_list(char *out, int size)
{
    unsigned sa = rd32(0x11695C4u), cnt = sa ? rd32(sa + 0xBCu + 4) : 0, arr = sa ? rd32(sa + 0xBCu + 0x10) : 0, hu[2] = {unit_by_slot(0), unit_by_slot(1)};
    int o = snprintf(out, (size_t)size, "own %d | human0 %08x lower %08x (%.0f,%.0f,%.0f) | human1 %08x lower %08x (%.0f,%.0f,%.0f)", capture_own_effective(), hu[0], hu[0] ? d2p_lower_vt(hu[0]) : 0u, (double)rdf_(hu[0] + 0x40),
                     (double)rdf_(hu[0] + 0x44), (double)rdf_(hu[0] + 0x48), hu[1], hu[1] ? d2p_lower_vt(hu[1]) : 0u, (double)rdf_(hu[1] + 0x40), (double)rdf_(hu[1] + 0x44), (double)rdf_(hu[1] + 0x48));
    if (cnt > 2000u || !arr)
        return;
    for (unsigned i = 0; i < cnt && o < size - 400; i++) {
        unsigned e = rd32(arr + 4 * i), u = e ? rd32(e + 4) : 0u;
        if (u < 0x10000u || !ia_is_door2p_vt(rd32(u)))
            continue;
        unsigned mgr = rd32(u + 0xE80u), st = mgr > 0x10000u ? rd32(mgr + 0x14u) : 0u, run = st > 0x10000u ? rd32(st + 4) : 0u;
        unsigned char f[4] = {0, 0, 0, 0}, b3 = 0;
        for (int k = 0; k < 4; k++)
            r1_safe_read((void *)(u + 0xFF0u + (unsigned)k), &f[k], 1);
        r1_safe_read((void *)(u + 0xFB3u), &b3, 1);
        char cn[64] = "?";
        classes_object_name(u, cn, sizeof cn);
        float d0 = hu[0] ? hypotf(rdf_(hu[0] + 0x40) - rdf_(u + 0x40), rdf_(hu[0] + 0x48) - rdf_(u + 0x48)) : -1.0f, d1 = hu[1] ? hypotf(rdf_(hu[1] + 0x40) - rdf_(u + 0x40), rdf_(hu[1] + 0x48) - rdf_(u + 0x48)) : -1.0f;
        o += snprintf(out + o, (size_t)(size - o), "\ndoor %08x %s (%.0f,%.0f,%.0f) serial %u state %08x phase %u FF0-3 %u %u %u %u FB3 %u FFC %08x F40 %u F30 %08x | dist %.0f / %.0f | state+18 %u", u, cn, (double)rdf_(u + 0x40),
                      (double)rdf_(u + 0x44), (double)rdf_(u + 0x48), rd32(u + 0xE2Cu), st ? rd32(st) : 0u, run > 0x10000u ? rd32(run + 0x14u) : 99u, f[0], f[1], f[2], f[3], b3, rd32(u + 0xFFCu), rd32(u + 0xF40u),
                      rd32(u + 0xF30u), (double)d0, (double)d1, st ? rd32(st + 0x18u) & 0xFFu : 0u);
    }
}

static void ia_scan(void)
{
    DWORD now = GetTickCount();
    if ((int)(now - ia_last_scan) < 80)
        return;
    ia_last_scan = now;
    int want = ia_req && hooks_on && !blocked && (ia_sw_obj || ia_sw_central) && roles[0].en && roles[1].en;
    LONG cur = ia_cur, nxt = 1 - (cur & 1);
    if (!want) {
        if (ia_live || ia_tabs[cur & 1].n) {
            for (unsigned i = 0; i < ia_tabs[cur & 1].n; i++)   /* the prompt icons go back to the first human's viewport */
                ia_icon_view(ia_tabs[cur & 1].e[i].unit, ia_tabs[cur & 1].e[i].item, 0);
            ia_tabs[nxt].n = 0, ia_capidx[nxt] = -1;
            InterlockedExchange(&ia_cur, nxt);
            ia_live = 0;
        }
        return;
    }
    ia_scan_objcmds();
    int own = capture_own_effective();
    unsigned ua = unit_by_slot((unsigned)own), ub = unit_by_slot((unsigned)(1 - own));
    capu_t *cb = ub ? cap_find(ub) : NULL;
    int ci = cb && cb->flip && !cb->lost ? (int)(cb - caps) : -1;
    unsigned sa = rd32(0x11695C4u);
    static ia_obj objs[256];
    static uint8_t is_sw[256];
    unsigned n = 0;
    float pa[3] = {0, 0, 0}, pb[3] = {0, 0, 0};
    int a_ok = 0, b_ok = ci >= 0 && ub, coop_near = 0;
    int b_ev = cb && b_ok ? ia_human_in_event(cb) : 0;   /* rel028b: the other human is in an object event now (a door / box / switch he operates) */
    if (ua)
        pa[0] = rdf_(ua + 0x40), pa[1] = rdf_(ua + 0x44), pa[2] = rdf_(ua + 0x48), a_ok = 1;
    if (b_ok) {
        pb[0] = rdf_(ub + 0x40), pb[1] = rdf_(ub + 0x44), pb[2] = rdf_(ub + 0x48);
        static const unsigned offs[3] = {0xBCu, 0xA8u, 0x94u};
        for (int l = 0; l < 3 && sa && n < 256; l++) {
            unsigned cnt = rd32(sa + offs[l] + 4), arr = rd32(sa + offs[l] + 0x10);
            if (cnt > 2000 || !arr)
                continue;
            for (unsigned i = 0; i < cnt && n < 256; i++) {
                unsigned e = rd32(arr + 4 * i), u = e ? rd32(e + 4) : 0;
                if (!u || u < 0x10000)
                    continue;
                unsigned char spent = 0;
                if (l >= 1 && r1_safe_read((void *)(e + 0xD8), &spent, 1) && spent)
                    continue;
                if (!ia_list_cls_ok(l, rd32(u + 0xE28)))
                    continue;
                float x = rdf_(u + 0x40), y = rdf_(u + 0x44), z = rdf_(u + 0x48);
                float dx = pb[0] - x, dz = pb[2] - z;
                if (l == 0 && ia_is_door2p_vt(rd32(u))) {
                    if (dx * dx + dz * dz <= IA_REACH * IA_REACH && fabsf(pb[1] - y) <= IA_DY)
                        coop_near = 1;
                    continue;
                }
                if (dx * dx + dz * dz > (IA_KEEP + 100.0f) * (IA_KEEP + 100.0f))
                    continue;
                is_sw[n] = (uint8_t)(l == 0 && ia_is_switch_vt(rd32(u)));
                objs[n].unit = u, objs[n].mgr = l == 0 ? rd32(u + 0xE80) : 0, objs[n].x = x, objs[n].y = y, objs[n].z = z, objs[n].item = (uint8_t)(l ? 1 : 0);
                if (objs[n].mgr) {
                    unsigned sid = ia_sid(objs[n].mgr);
                    objs[n].busy = (uint8_t)ia_busy(sid, IA_ID_CLOSED, b_ev);   /* rel028b: only while the other human is really in an interaction */
                } else
                    objs[n].busy = 0;
                n++;
            }
        }
    }
    ia_coop_other_near = coop_near;
    ia_build_ex(&ia_tabs[nxt], &ia_tabs[cur & 1], objs, n, pa, a_ok, pb, b_ok, is_sw);
    ia_capidx[nxt] = ci;
    {   /* the prompt icons: the other human's objects show them in HIS viewport, the ones he left go back to the first human's */
        const ia_tab *ot = &ia_tabs[cur & 1], *nt = &ia_tabs[nxt];
        for (unsigned i = 0; i < ot->n; i++)
            if (ia_find(nt, ot->e[i].unit) < 0)
                ia_icon_view(ot->e[i].unit, ot->e[i].item, 0);
        for (unsigned i = 0; i < nt->n; i++)
            ia_icon_view(nt->e[i].unit, nt->e[i].item, 1);
    }
    InterlockedExchange(&ia_cur, nxt);
    ia_live = b_ok;
    if (!b_ok) {   /* the other human is gone: everything he operated goes back */
        const ia_tab *ot = &ia_tabs[cur & 1];
        for (unsigned i = 0; i < ot->n; i++)
            ia_icon_view(ot->e[i].unit, ot->e[i].item, 0);
    }
    if (ia_sw_obj && b_ok)
        ia_watchdog(&ia_tabs[nxt], now);
    if (ia_diag && b_ok)
        ia_diag_tick(&ia_tabs[nxt], ub);
    if (b_ok)
        ia_door2p_assist(sa);
    InterlockedIncrement(&ia_n_scans);
    if ((LONG)ia_tabs[nxt].n > ia_max_objs)
        ia_max_objs = (LONG)ia_tabs[nxt].n;
}

void capture_set_interact(int on, unsigned view) { ia_req = on != 0, ia_view = on ? view : 0; }
int capture_interact_active(void) { return ia_live != 0; }

static void ia_status(char *out, int size)
{
    LONG cur = ia_cur;
    const ia_tab *t = &ia_tabs[cur & 1];
    int o = snprintf(out, (size_t)size, "interact (interact1.h): requested %d (view %u), live %ld, objects %d / central %d (LAB), act hook %s; the other human operates %u objects now; scans %ld, object phases %ld, "
                     "central updates %ld (in the other human's context %ld), most operated %ld; last buttons other %04x own %04x",
                     ia_req, ia_view, (long)ia_live, ia_sw_obj, ia_sw_central, hk_act.on ? "on" : "off", t->n, (long)ia_n_scans, (long)ia_n_obj_calls, (long)ia_n_central, (long)ia_n_central_other, (long)ia_max_objs,
                     ia_last_other_btn, ia_last_own_btn);
    o += snprintf(out + o, (size_t)(size - o), "\n  prompt-icon sprites (draw hook %s, switch %d): drawn per viewport 0/1/2/3 = %ld/%ld/%ld/%ld, skipped %ld/%ld/%ld/%ld, without owner %ld", drw_on ? "on" : "off", ia_sw_spr,
                  (long)ia_n_spr_seen[0], (long)ia_n_spr_seen[1], (long)ia_n_spr_seen[2], (long)ia_n_spr_seen[3], (long)ia_n_spr_skip[0], (long)ia_n_spr_skip[1], (long)ia_n_spr_skip[2], (long)ia_n_spr_skip[3], (long)ia_n_spr_unk);
    o += snprintf(out + o, (size_t)(size - o), "\n  story zones (hook %s, switch %d, zmask %d widened %ld): checks %ld, aliased for the other human %ld / for the own human %ld, hit-chara checks %ld (aliased other %ld / own %ld); story prompts now belong to %s; zones hit by own only %ld, other only %ld, both %ld; class bits own %x other %x, any zone had %x", hk_zone.on ? "on" : "off", ia_sw_zone, ia_sw_zmask, (long)ia_n_zmask,
                  (long)ia_n_zone_calls, (long)ia_n_zone_alias_other, (long)ia_n_zone_alias_own, (long)ia_n_hcc_calls, (long)ia_n_hcc_alias_other, (long)ia_n_hcc_alias_own, ia_story_other_now() ? "the OTHER human" : "the own human", (long)ia_n_zone_hit_own, (long)ia_n_zone_hit_other, (long)ia_n_zone_both, ia_zone_ba, ia_zone_bb, ia_zone_seen);
    o += ia_probe_text(out + o, size - o);
    for (unsigned i = 0; i < t->n && i < 8 && o < size - 100; i++)
        o += snprintf(out + o, (size_t)(size - o), "\n  object %08x mgr %08x at (%.0f,%.0f,%.0f)", t->e[i].unit, t->e[i].mgr, (double)t->e[i].pos[0], (double)t->e[i].pos[1], (double)t->e[i].pos[2]);
}

static void FC hook_v8(unsigned unit)
{
    capu_t *c = cap_scope(unit);
    if (c)
        swap_call(orig_v8, unit, c);
    else if (ia_live && (c = ia_cap_unit(unit)) != NULL)
        InterlockedIncrement(&ia_n_obj_calls), swap_call_ia(orig_v8, unit, c);
    else
        orig_v8(unit);
}
static void FC hook_v9(unsigned unit)
{
    capu_t *c = cap_scope(unit);
    if (c)
        swap_call(orig_v9, unit, c);
    else if (ia_live && (c = ia_cap_unit(unit)) != NULL)
        InterlockedIncrement(&ia_n_obj_calls), swap_call_ia(orig_v9, unit, c);
    else
        orig_v9(unit);
}
static void FC hook_v10(unsigned unit)
{
    capu_t *c = cap_scope(unit);
    if (c)
        swap_call(orig_v10, unit, c);
    else if (ia_live && (c = ia_cap_unit(unit)) != NULL)
        InterlockedIncrement(&ia_n_obj_calls), swap_call_ia(orig_v10, unit, c);
    else
        orig_v10(unit);
}

/* the state machine tick of a unit (uCallThink phase): the owner object is uCallThink+0x30 = unit+0xE80 (lower body) or unit+0xF6C (upper body) */
static void FC hook_think(unsigned unit)
{
    unsigned mgr = *(volatile unsigned *)(unit + 0x30);
    capu_t *c = NULL;
    for (int i = 0; i < MAXCAP && mgr; i++)
        if (caps[i].active && (caps[i].mgr == mgr || caps[i].mgr2 == mgr)) {
            c = &caps[i];
            break;
        }
    if (c)
        swap_call(orig_think, unit, c);
    else if (ia_live && (c = ia_cap_mgr(mgr)) != NULL) {
        InterlockedIncrement(&ia_n_obj_calls);
        if (ia_diag)
            ia_diag_think(mgr, 1);
        swap_call_ia(orig_think, unit, c);
    } else {
        if (ia_diag)
            ia_diag_think(mgr, 0);
        orig_think(unit);
    }
}

/* rel027t (Discord B3): the engine's keyboard mode (sGamePad+0x874, ONE global) switches the right stick of EVERY pad slot to the keyboard / mouse response curve (table 0x114566c:
 * output 1.0 at 0.3 deflection up to 4.0 at full deflection, against 0.0 / 1.0 on the pad curve 0x1145618), because the PadData builder FUN_0088A470 tests the global, not the slot. With the keyboard +
 * mouse + one gamepad mode (kbpad) the keyboard mode is on for good (the neutral pad on user 0 never has a held bit to leave it), so the second human's aim stick was 3-4 times too fast, and the
 * Options sensitivity (written for the current slot 0 only) could not change that. The keyboard feeds only the current slot 0, so the builder of the second human's pad (slot 1, a real pad here)
 * runs with the mode word cleared and gets the mode back after it (`cap padcurve 0` = stock, lab A/B). Not for a remote puppet (its records are not a real pad's: net behaviour unchanged). */
static volatile int padcurve_on = 1;
static volatile LONG padcurve_n;
static int pad1_is_real_human(void);   /* defined after src[] */
static int pad_is_remote(unsigned pad);   /* defined after src[] */
static volatile int kbx_on = 1, kbx_req;   /* rel027z: the keyboard routing of a kbpad exchange (hook_kb below) */
static volatile int kbx_scheme_fix = 1;    /* rel028c item C: `cap kbx scheme 0|1` */
static volatile LONG kbxd_modefix;
static volatile unsigned kbxd_held[2], kbxd_last_held[2], kbxd_analog[2], kbxd_mouse, kbxd_cur, kbxd_mode;
static volatile int kbxd_last_rx[2], kbxd_last_ry[2];
static volatile LONG kbx_n;

/* PadData[k] is built from the raw pad of the current slot: build slot k from pad k */
static volatile unsigned kbx_p2_scheme;
static volatile int kbx_was_on;
static void TC hook_padData(void *self, unsigned slot)
{
    unsigned g = gp();
    if (g && slot < 2) {
        int locked = lock_take();
        unsigned old = *(volatile unsigned *)(g + 0x870);
        unsigned kbm = 0;
        int kbx_active = kbx_on && kbx_req;
        int kbx_slot0 = kbx_active && slot == 0;   /* rel027z: the real gamepad is slot 0 while a kbpad exchange runs */
        if (!kbx_active && slot == 1) {
            unsigned sch1 = *(volatile unsigned *)(g + 0x628 + 0x90 + 0x10);
            if (sch1 < 6u)
                kbx_p2_scheme = sch1;
            else if (kbx_was_on) {
                *(volatile unsigned *)(g + 0x628 + 0x90 + 0x10) = kbx_p2_scheme < 6u ? kbx_p2_scheme : 0u;
                kbx_was_on = 0;
            }
        }
        if (kbx_slot0) {   /* rel028: PadData[0]+0x10 stays 6 (keyboard) in kbpad; restore P2's gamepad scheme immediately so genesis/aim work */
            unsigned sch0 = *(volatile unsigned *)(g + 0x628 + 0x10);
            if (sch0 == 6u)
                *(volatile unsigned *)(g + 0x628 + 0x10) = kbx_p2_scheme < 6u ? kbx_p2_scheme : 0u;
            else if (sch0 < 6u)
                kbx_p2_scheme = sch0;
            kbx_was_on = 1;
        }
        /* rel037: the network partner's pad too: with this PC's player on keyboard + mouse his replayed right stick went through the keyboard curve, turned the copy 3.5 times faster than on a gamepad PC and
         * made the heading loop swing around the partner's heading (live 0.3.7 checks: 6.0 against 1.7 degrees per pass, the copy's heading shaking by 10-20 degrees) */
        int remote = pad_is_remote(slot);
        if (padcurve_on && ((slot == 1 && pad1_is_real_human()) || kbx_slot0 || remote)) {
            /* the Options "sensitivity" is written for the current slot 0 only (FUN_00888250): the second human's pad takes the same level (index 0..4 of table 0x11455c0, PadData+0x18) */
            unsigned sens = *(volatile unsigned *)(g + 0x628 + 0x18);
            if (sens < 5 && !kbx_slot0 && !remote)
                *(volatile unsigned *)(g + 0x628 + 0x90 + 0x18) = sens;
            if ((kbm = *(volatile unsigned *)(g + KB1_MODE_OFF)) != 0) {
                *(volatile unsigned *)(g + KB1_MODE_OFF) = 0;
                InterlockedIncrement(&padcurve_n);
            }
        }
        unsigned kmode1 = 0xFFFFu;
        if (kbx_active && kbx_scheme_fix && slot == 1) {   /* rel028c: the keyboard's slot is built in the keyboard mode (curve) even though the mode word is 0 outside the fill */
            kmode1 = *(volatile unsigned *)(g + KB1_MODE_OFF);
            *(volatile unsigned *)(g + KB1_MODE_OFF) = 1;
        }
        *(volatile unsigned *)(g + 0x870) = slot;
        orig_padData(self, slot);
        *(volatile unsigned *)(g + 0x870) = old;
        if (kmode1 != 0xFFFFu)
            *(volatile unsigned *)(g + KB1_MODE_OFF) = kmode1;
        if (kbm)
            *(volatile unsigned *)(g + KB1_MODE_OFF) = kbm;
        if (locked)
            LeaveCriticalSection(&swap_cs);
        return;
    }
    orig_padData(self, slot);
}

/* the keyboard-mode function with the kept pads (kbskip1.h). Under the swap lock like the builder, so the current slot (+0x870) the keyboard goes to is the one of the pass (0), not a slot a
 * swapped section of another thread has set for a moment */
/* rel027z (owner 2026-11-26, item 8): with keyboard + mouse for player 1 and ONE gamepad for player 2 (kbpad) the second human's exchange (Genesis, item menu, documents) swaps the XInput users, so the
 * real gamepad is raw block 0 and the neutral pad is raw block 1; player 1's character is then bound to pad slot 1, but the engine's keyboard-mode function still ORs the keyboard / mouse into the
 * CURRENT slot, which is 0 outside the swapped character sections: the mouse (and the keys) went to the other human's slot and player 1's camera froze. While the exchange runs in kbpad mode (kbx)
 * the keyboard is routed to slot 1 (the current slot for the call of the keyboard-mode function) and the block of the real gamepad (slot 0) is the one kept through the wipe; the second human's
 * pad (slot 0 then) is built with the pad curve, the keyboard's slot with the keyboard curve (padcurve below). `cap kbx 0|1` (default 1; 0 = stock, lab A/B). */
void capture_set_kbx(int on) { kbx_req = on != 0; }
/* rel028c item C (ROOT CAUSE, live r28k4 / r28k6): FUN_00888FD0 (sGamePad_vf6, just before the keyboard fill, `__fastcall(sGamePad)`) leaves the keyboard mode (+0x874) as soon as the CURRENT slot's pad has a
 * held bit. In a kbpad exchange the current slot is 0 = the real gamepad of the second human, who HOLDS the Genesis button (LB / LT: raw 0x500): the mode is dropped in every frame, the keyboard fill (0x88CB10)
 * returns at once (`cap kbx` diag: mode 0, slot 1 held 0 while 71 mouse delta frames were counted) and the first human's keyboard AND mouse are dead for as long as the other human holds a button.
 * Forcing the mode on for the whole frame (tried: a hook on FUN_00888FD0 and a put-back of the mode) ended the exchange after 1.6 s, because the second human's own pad is built in the keyboard mode then.
 * So the mode is on ONLY for the fill and for the keyboard slot's PadData builder (slot 1 in the exchange), and stays what the stock function left (0) for everything else. `cap kbx scheme 0|1` (default 1). */
static void FC __attribute__((force_align_arg_pointer)) hook_kb(unsigned self)
{
    int kx = kbx_on && kbx_req;
    unsigned mask = kx ? 1u : kbskip_req ? kbskip_mask : 0;
    int locked = mask ? lock_take() : 0;
    unsigned old_cur = 0;
    if (kx && locked) {
        old_cur = *(volatile unsigned *)(self + KB1_CUR_OFF);
        *(volatile unsigned *)(self + KB1_CUR_OFF) = 1;
        InterlockedIncrement(&kbx_n);
    }
    /* the trampoline itself: hook_install writes it before the jump goes live (a pointer set after hook_install returned could still be NULL in the first call) */
    unsigned kmode = 0;
    if (kx && kbx_scheme_fix) {   /* rel028c: the fill only runs in the keyboard mode, which the second human's held button dropped this frame */
        kmode = *(volatile unsigned *)(self + KB1_MODE_OFF);
        if (!kmode) {
            *(volatile unsigned *)(self + KB1_MODE_OFF) = 1;
            InterlockedIncrement(&kbxd_modefix);
        }
    }
    kb1_call((kb1_fn)hk_kb.tramp, (uintptr_t)self, mask, &kb_st);
    if (kx && kbx_scheme_fix && !kmode)
        *(volatile unsigned *)(self + KB1_MODE_OFF) = 0;
    if (kx) {   /* rel028c LAB (item C): what the keyboard fill left in the two raw blocks (+0x198 + 0x2CC * slot: held bits, +0x18 RX, +0x1C RY) and the mouse's deltas of this frame */
        unsigned mo = *(volatile unsigned *)0x11E057Cu;
        for (int k = 0; k < 2; k++) {
            unsigned b = self + 0x198 + 0x2CC * (unsigned)k, held = *(volatile unsigned *)b;
            if (held) kbxd_held[k]++, kbxd_last_held[k] = held;
            if (*(volatile int *)(b + 0x18) || *(volatile int *)(b + 0x1C)) kbxd_analog[k]++, kbxd_last_rx[k] = *(volatile int *)(b + 0x18), kbxd_last_ry[k] = *(volatile int *)(b + 0x1C);
        }
        if (mo && (*(volatile int *)(mo + 0x2C) || *(volatile int *)(mo + 0x30))) kbxd_mouse++;
        kbxd_cur = *(volatile unsigned *)(self + KB1_CUR_OFF), kbxd_mode = *(volatile unsigned *)(self + KB1_MODE_OFF);
    }
    if (kx && locked)
        *(volatile unsigned *)(self + KB1_CUR_OFF) = old_cur;
    if (locked)
        LeaveCriticalSection(&swap_cs);
}

/* own slot: the offline branch of FUN_00882D60 (~190 callers: doors, enemies, items, cutscenes, HUD, the engine's spawn of the human) answers our slot; no sCoopManager
 * field is written, so the Raid state of the game stays as it was */
static unsigned FC hook_own(unsigned self)
{
    unsigned ans = 0;
    int scoped = 0, have = 0;
    if (scope_n && !blocked) {   /* scoped answer for the registered threads only: every other thread keeps the real own slot */
        LONG me = (LONG)GetCurrentThreadId();
        for (int i = 0; i < SCOPE_MAX; i++)
            if (scope_tid[i] == me) {
                ans = (unsigned)scope_slot[i], scoped = 1, have = 1;
                break;
            }
    }
    if (!have)
        ans = own_on && !blocked ? own_slot : orig_own(self);
    if (ia_diag)
        ia_diag_own((unsigned)__builtin_return_address(0), ans, scoped);
    return ans;
}

/* LAB diagnostics (`cap ia diag 1` installs them): the door's KnobHandOnPlayerState update [8] 0x62AF90 and request handler [9] 0x6296A0, and the finish of a state (0x49B160: runner+0x24 = 1)
 * called on the player's PlayerHandKnobState (vtable 0x01032098): who ends it and when */
static hk_t hk_dg8, hk_dg9, hk_dgf;
static volatile LONG dg_n8, dg_n9, dg_nf;
static void FC hook_dg8(unsigned self, unsigned dummy, unsigned door)
{
    LONG n = InterlockedIncrement(&dg_n8);
    if (n <= 8 || n % 3000 == 0)
        r1_log("interact-diag: KnobHandOn update [8] call #%ld: state %08x door %08x opener slot %d, runner phase %d req %d, thread %lu", (long)n, self, door, (int)rd32(self + 0x10),
               (int)rd32(rd32(self + 4) + 0x14), (int)rd32(rd32(self + 4) + 0x18), (unsigned long)GetCurrentThreadId());
    ((void (FC *)(unsigned, unsigned, unsigned))hk_dg8.tramp)(self, dummy, door);
}
static void FC hook_dg9(unsigned self, unsigned dummy, unsigned door)
{
    LONG n = InterlockedIncrement(&dg_n9);
    int req = (int)rd32(rd32(self + 4) + 0x18);
    if (n <= 4 || req != -1)
        r1_log("interact-diag: KnobHandOn request handler [9] call #%ld: state %08x door %08x req %d, thread %lu", (long)n, self, door, req, (unsigned long)GetCurrentThreadId());
    ((void (FC *)(unsigned, unsigned, unsigned))hk_dg9.tramp)(self, dummy, door);
}
static void FC hook_dgf(unsigned self)
{
    if (rd32(self) == 0x01032098u) {
        LONG n = InterlockedIncrement(&dg_nf);
        if (n <= 20)
            r1_log("interact-diag: PlayerHandKnobState %08x is finished by the caller %08x (door serial %08x), thread %lu", self, (unsigned)__builtin_return_address(0), rd32(self + 0x1C),
                   (unsigned long)GetCurrentThreadId());
    }
    ((void (FC *)(unsigned))hk_dgf.tramp)(self);
}
/* setKind of the base unit class (0x6CD4E0, thiscall(unit, kind) ret 4) and the owner-slot setter (0x6C9FC0, thiscall(unit, slot) ret 4) of the objects the other human operates: the objects'
 * "kind" is their NETWORK OWNERSHIP (2 = mastered here, 3 = a copy driven by a remote owner slot +0xE7C); sd12: the door goes 2 -> 3 in the second human's KnobHandOn and the player's
 * PlayerHandKnobState ends at once (`FUN_006CA000(door)` = kind 0 or 3 ends it) */
static hk_t hk_dgk;
static volatile LONG dg_nk;
static int ia_scope_slot_of_thread(void)
{
    LONG me = (LONG)GetCurrentThreadId();
    for (int i = 0; i < SCOPE_MAX; i++)
        if (scope_tid[i] == me)
            return (int)scope_slot[i];
    return -1;
}
static int ia_diag_is_operated(unsigned unit)   /* any world object (class 0x8006xxxx), operated by the other human or not: the stock flow of the first human for the comparison */
{
    return (rd32(unit + 0xE28) & 0xF00F0000u) == 0x80060000u;
}
static void FC hook_dgk(unsigned self, unsigned dummy, unsigned kind)
{
    if (ia_diag_is_operated(self) && InterlockedIncrement(&dg_nk) <= 160)
        r1_log("interact-diag: setKind(%08x, %u) was %u, owner slot was %u, caller %08x, thread %lu, scope slot %d", self, kind, rd32(self + 0xE30), rd32(self + 0xE7C),
               (unsigned)__builtin_return_address(0), (unsigned long)GetCurrentThreadId(), ia_scope_slot_of_thread());
    ((void (FC *)(unsigned, unsigned, unsigned))hk_dgk.tramp)(self, dummy, kind);
}
static void ia_diag_hooks(int on);
/* ---- fix022: the objects the other human operates are OWNED by the human who operates them ----
 * An object's "kind" is its network ownership: 2 = mastered here, 3 = a copy driven by the owner slot +0xE7C. The state manager's state change (0x49CB70) compares the owner slot with the OWN slot
 * (FUN_00882D60) and demotes the object to kind 3 when they differ; the door of the second human (own slot answered = his slot in his thread scope, owner slot 0) went 2 -> 3 in
 * KnobHandOn, FUN_006CA000(door) (kind 0 or 3) then ended the player's PlayerHandKnobState at once and the door waited for it for ever (sd13 live trace: setKind(door, 3) from 0x49CCB7).
 * Owner slot getter 0x6C9FD0: a thread with an own-slot scope sees a world object (class 0x8006xxxx) owned by its scope slot; the setter 0x6C9FC0 stores the real own slot for such a call.
 * Every reader of +0xE7C goes through the getter (the only other references: the setter, the constructor 0x6CC23F, a lea at 0x6CE8E4). */
static hk_t hk_ogt, hk_ost;
static volatile int ia_sw_owner = 1;
static volatile LONG ia_n_own_get, ia_n_own_set;
static int ia_world_object(unsigned unit) { return (rd32(unit + 0xE28) & 0xF00F0000u) == 0x80060000u; }
static unsigned FC hook_oget(unsigned self)
{
    if (ia_sw_owner && scope_n && !blocked && ia_world_object(self)) {
        int s = ia_scope_slot_of_thread();
        if (s >= 0) {
            InterlockedIncrement(&ia_n_own_get);
            return (unsigned)s;
        }
    }
    if (ia_sw_owner && !blocked && ia_wbox_p2 && self == ia_wbox_p2) {
        InterlockedIncrement(&ia_n_own_get);
        return (unsigned)capture_own_effective();
    }
    return ((unsigned (FC *)(unsigned))hk_ogt.tramp)(self);
}
static void FC hook_oset(unsigned self, unsigned dummy, unsigned slot)
{
    int s = ia_sw_owner && scope_n && !blocked && ia_world_object(self) ? ia_scope_slot_of_thread() : -1;
    if (ia_diag && ia_world_object(self) && InterlockedIncrement(&dg_nk) <= 160)
        r1_log("interact-diag: owner slot of %08x := %u (was %u), kind %u, caller %08x, thread %lu, scope slot %d", self, slot, rd32(self + 0xE7C), rd32(self + 0xE30),
               (unsigned)__builtin_return_address(0), (unsigned long)GetCurrentThreadId(), s);
    if (s >= 0 && slot == (unsigned)s) {   /* the human of the scope takes the object: it is recorded as ours (the machine's own slot), what the first human's code expects */
        InterlockedIncrement(&ia_n_own_set);
        slot = (unsigned)capture_own_effective();
    }
    ((void (FC *)(unsigned, unsigned, unsigned))hk_ost.tramp)(self, dummy, slot);
}
static void ia_diag_hooks(int on)
{
    static const unsigned char b8[] = {0x83, 0xEC, 0x08, 0x53, 0x56}, b9[] = {0x83, 0xEC, 0x0C, 0x56, 0x8B, 0xF1}, bf[] = {0x8B, 0x41, 0x04, 0xC6, 0x40, 0x24, 0x01},
                               bk[] = {0x56, 0x8B, 0xF1, 0x83, 0xBE, 0x30, 0x0E, 0x00, 0x00, 0x03};
    if (on && !hk_dg8.on) {
        dg_n8 = dg_n9 = dg_nf = dg_nk = 0;
        hook_install(&hk_dg8, 0x62AF90u, b8, 5, (void *)hook_dg8);
        hook_install(&hk_dg9, 0x6296A0u, b9, 6, (void *)hook_dg9);
        hook_install(&hk_dgf, 0x49B160u, bf, 7, (void *)hook_dgf);
        hook_install(&hk_dgk, 0x6CD4E0u, bk, 10, (void *)hook_dgk);
        r1_log("interact-diag: hooks %s %s %s %s", hk_dg8.on ? "[8]" : "[8 FAILED]", hk_dg9.on ? "[9]" : "[9 FAILED]", hk_dgf.on ? "finish" : "finish FAILED", hk_dgk.on ? "setKind" : "setKind FAILED");
    } else if (!on) {
        hook_remove(&hk_dgk);
        hook_remove(&hk_dgf);
        hook_remove(&hk_dg9);
        hook_remove(&hk_dg8);
    }
}

/* rel027 (owner 2026-11-25): a captured human the story holds in a wait state is asked for MoveState (capkeep1.h ck_hold_release). The request call = cCharaStateManager request by
 * index, FUN_0049C790 thiscall(mgr; index, arg, PointerArgs*) ret 0xC (the one pmot1 / objsync1 use; its prologue is checked once). */
int split_is_active(void);
int puppet_net_own_free(void);   /* rel037, puppet_game.c: a network game, this PC's human is slot 1 and in plain play */
static volatile int hold_on = 0;   /* rel027p: the MoveState request is off by default (th12: it changes nothing; the lock below is what holds him) */
static volatile LONG hold_releases, hold_refused;
static DWORD hold_since[MAXCAP], hold_req_t[MAXCAP];   /* tick the unit entered a hold state (0 = not in one), tick of the last request */
static int hold_req_ok = -1;
typedef unsigned (__attribute__((thiscall)) *hold_req_fn)(void *mgr, int index, int arg, void *args);
static int hold_req_check(void)
{
    static const unsigned char sig[] = {0x81, 0xEC, 0x78, 0x03, 0x00, 0x00, 0x56, 0x8B, 0xF1, 0x80, 0x7E, 0x2D, 0x01, 0x75, 0x0C};
    unsigned char cur[sizeof sig];
    if (hold_req_ok < 0) {
        hold_req_ok = r1_safe_read((void *)0x49C790u, cur, sizeof cur) && !memcmp(cur, sig, sizeof sig);
        if (!hold_req_ok)
            r1_log("capture: the state request 0x49C790 differs from the supported build: the story's hold of a captured human is not released");
    }
    return hold_req_ok;
}
/* one pass for the captured unit c (index i): while the story's ThinkOff is on him and he stands in a wait state in the plain play view, ask for MoveState */
static void hold_pass(int i, capu_t *c, DWORD now)
{
    unsigned mgr = rd32(c->unit + 0xE80);
    int idx = mgr && rd32(mgr + 0x14) ? (int)rd32(mgr + 0x3C) : -1;
    int story = th_t0[i] != 0, play = split_is_active() && !blocked && !capture_wbox_p2() && !ia_wbox_event_active(c);
    if (!ck_hold_state(idx) || !story) {
        hold_since[i] = 0;
        return;
    }
    if (!hold_since[i]) hold_since[i] = now | 1;
    if (!ck_hold_release(hold_on, story, play, idx, ck_age_ms(now, hold_since[i]), hold_req_t[i] ? ck_age_ms(now, hold_req_t[i]) : 100000u) || !hold_req_check())
        return;
    hold_req_t[i] = now | 1;
    if ((rd32(mgr + 0x2D) & 0xFFu) == 1) {
        InterlockedIncrement(&hold_refused);
        return;
    }
    unsigned r = ((hold_req_fn)(uintptr_t)0x49C790u)((void *)(uintptr_t)mgr, 5, 0, NULL);
    LONG n = InterlockedIncrement(&hold_releases);
    if (n <= 40)
        r1_log("capture: the story holds captured unit %08x (slot field %u) in lower state %d for %lu ms (ThinkOff on him for %lu ms): asked for MoveState (%s) #%ld; F3C %08x, pos (%.0f, %.0f, %.0f)", c->unit,
               rd32(c->unit + 0xE2C), idx, (unsigned long)(now - hold_since[i]), (unsigned long)(now - th_t0[i]), (r & 0xFF) ? "taken" : "REFUSED by the manager", (long)n, rd32(c->unit + 0xF3C),
               (double)rdf_(c->unit + 0x40), (double)rdf_(c->unit + 0x44), (double)rdf_(c->unit + 0x48));
}
/* rel027p (owner decision 2026-11-25, GitHub issue #2): the story LOCKS the second human ("Parker waits": FsmLockPlayer / the lock of the story's event motions, FUN_006B3B80: unit+0xE1C |= 4, +0xF44 |= 8,
 * lower state to 0 = Upper::FullMoveWaitState, no walk, no aim, a scan animation by itself). The lab reproduced it in section 1-3: Jill into cc_must00[10] -> Parker E1C 4000008e, lower state 0, F14 3, his pad 1
 * moved him 22 u in 10 s (th13). In the split screen the second human is a real player, so in the plain play view he gets the stock unlock of the same story action (FUN_006AE390 = FsmLockPlayer
 * mIsLock=0: clears E1C bit 2 / F44 bit 3, lower state back to Move) at most every 500 ms (the same call hunk_split_unlock makes for Hunk in 2-2). The story's scripts go on unchanged (their waits are on Jill's
 * zones / flags, not on Parker's state). Not in a movie, a scene camera or a pause (split_is_active() false then), not for the dead (E1C bit 0), not for the own human - except in a network game
 * (rel037), where this PC's human is that second human when it is slot 1 (ck_unlock_own). `cap unlock 0|1` (default 1). */
#define UL_FN 0x6AE390u
static volatile int unlock_on = 1;
static volatile LONG unlock_n, unlock_refused;
static DWORD unlock_t[MAXCAP], lock_since[MAXCAP];   /* tick of the last unlock call, tick the lock bit (E1C bit 2) was first seen on (0 = off) */
static int unlock_ok = -1;
typedef void(__attribute__((thiscall)) *unlock_fn)(void *unit);
static void lock_pass(int i, capu_t *c, DWORD now)
{
    static const unsigned char pro[10] = {0x53, 0x56, 0x8B, 0xF1, 0x8B, 0x9E, 0x1C, 0x0E, 0x00, 0x00};
    unsigned e = rd32(c->unit + 0xE1C);
    if (!(e & 4u))
        lock_since[i] = 0;
    else if (!lock_since[i])
        lock_since[i] = now | 1;
    unsigned slot = rd32(c->unit + 0xE2C);
    int own = capture_own_effective(), net_free = (e & 4u) && own == 1 && slot == 1 && puppet_net_own_free();   /* rel037: the second human of a network game is this PC's own */
    if (!ck_unlock_wanted(unlock_on, e, slot, ck_unlock_own(own, slot, net_free), rd32(c->unit + 0xE30), (net_free || split_is_active()) && !blocked && !capture_wbox_p2() && !ia_wbox_event_active(c), unlock_t[i] ? now - unlock_t[i] : 100000u, lock_since[i] ? ck_age_ms(now, lock_since[i]) : 0u))   /* rel036: signed: lock_since = now | 1 is up to 1 ms ahead of now, the unsigned age then wrapped to 4 billion and the 3 s grace never held on an even tick (issue #4: help-up stalls half of the time) */
        return;
    unlock_t[i] = now | 1;
    if (unlock_ok < 0) {
        unsigned char cur[sizeof pro];
        unlock_ok = r1_safe_read((const void *)(uintptr_t)UL_FN, cur, sizeof cur) && !memcmp(cur, pro, sizeof cur);
        if (!unlock_ok) r1_log("capture: FUN_006AE390 differs from the supported build: the story's lock of the second human is not lifted");
    }
    if (!unlock_ok) {
        InterlockedIncrement(&unlock_refused);
        return;
    }
    unsigned f44 = rd32(c->unit + 0xF44), st = rd32(rd32(c->unit + 0xE80) + 0x3C);
    ((unlock_fn)(uintptr_t)UL_FN)((void *)(uintptr_t)c->unit);
    LONG n = InterlockedIncrement(&unlock_n);
    if (n <= 12)
        r1_log("capture: the story locked the second human (unit %08x, slot field %u): E1C %08x F44 %08x lower state %u (ThinkOff %s): the stock unlock -> E1C %08x F44 %08x lower state %u (#%ld)", c->unit, rd32(c->unit + 0xE2C), e, f44, st,
               th_t0[i] ? "on" : "off", rd32(c->unit + 0xE1C), rd32(c->unit + 0xF44), rd32(rd32(c->unit + 0xE80) + 0x3C), (long)n);
}
/* rel032 LAB (tester item 1): `cap mtrace 0|1` (env REV1_MTRACE=1) logs every change of a captured human's lower state index, layer-0 motion id, the story-lock bits and the story's per-chara
 * "motion ended" bytes (sPcsManager [0x116A34C] + 0xF84 + sidx * 0x11 + chara, sidx = [pm + 0x24]) with a millisecond time, 400 lines at most. Inert unless asked. */
static volatile int mtrace_on = 0;
static volatile LONG mtrace_n;
static void mtrace_pass(int i, capu_t *c)
{
    static unsigned last[MAXCAP][6];
    static DWORD t0;
    if (!mtrace_on)
        return;
    unsigned mgr = rd32(c->unit + 0xE80), idx = mgr ? rd32(mgr + 0x3C) : 99, l0 = rd32(c->unit + 0x2D4) & 0xFFFF, e1c = rd32(c->unit + 0xE1C), f3c = rd32(c->unit + 0xF3C), pm = rd32(0x116A34Cu);
    unsigned char e0 = 9, e1 = 9;
    if (pm > 0x10000) {
        unsigned si = rd32(pm + 0x24), base = pm + 0xF84u + si * 0x11u;
        if (si < 16) {
            r1_safe_read((void *)(uintptr_t)(base + 0), &e0, 1);
            r1_safe_read((void *)(uintptr_t)(base + 1), &e1, 1);
        }
    }
    unsigned cur[6] = {idx, l0, (e1c >> 2) & 1, (f3c >> 1) & 1, e0, e1};
    if (!memcmp(cur, last[i], sizeof cur))
        return;
    memcpy(last[i], cur, sizeof cur);
    if (!t0) t0 = GetTickCount();
    LONG n = InterlockedIncrement(&mtrace_n);
    if (n <= 400)
        r1_log("mtrace: unit %08x slot %u t=%lu ms: lower state %u, layer-0 motion %04x, story lock (E1C bit 2) %u, F3C bit 1 %u, pcs motion-ended chara0 %u chara1 %u; F44 %08x, pos (%.0f, %.0f, %.0f)", c->unit, rd32(c->unit + 0xE2C),
               (unsigned long)(GetTickCount() - t0), idx, l0, cur[2], cur[3], e0, e1, rd32(c->unit + 0xF44), (double)rdf_(c->unit + 0x40), (double)rdf_(c->unit + 0x44), (double)rdf_(c->unit + 0x48));
}
static void __attribute__((thiscall)) hook_setkind(void *self, int v)
{
    unsigned unit = (unsigned)(uintptr_t)self, caller = (unsigned)(uintptr_t)__builtin_return_address(0);
    capu_t *c = cap_find(unit);
    int pass_v = v, d = ck_setkind(c && c->flip, keep_capture, v, &pass_v);
    if (d != CK_PASS) {
        kind_last_caller = caller, kind_last_unit = unit, kind_last_v = v, kind_last_tick = GetTickCount();
        LONG n = InterlockedIncrement(d == CK_KEEP ? &kind_kept : &kind_allowed);
        if (d == CK_LOST) c->lost = 1;
        if (d == CK_KEEP && caller == 0x007708e3u && c)   /* rel027: the story's PcsMain/SubCharacterThinkOff starts (the end is setKind(saved) from 0x770aef below): its length and the unit's state word go to the log */
            th_t0[c - caps] = GetTickCount() | 1;
        if (n <= 40)
            r1_log("capture: the game sets kind %d on captured unit %08x (slot field %u), caller %08x: %s (#%ld); state word F3C %08x (bit 20 = input ban), pos (%.0f, %.0f, %.0f)", v, unit, rd32(unit + 0xE2C), caller,
                   d == CK_KEEP ? "KEPT 1, the capture stays" : "ALLOWED (cap keep 0), the capture is LOST", (long)n, rd32(unit + 0xF3C), (double)rdf_(unit + 0x40), (double)rdf_(unit + 0x44), (double)rdf_(unit + 0x48));
        orig_setkind(self, pass_v);
        return;
    }
    if (c && caller == 0x00770aefu && th_t0[c - caps]) {   /* rel027: the story's ThinkOff of this captured human is over */
        r1_log("capture: the story's ThinkOff on captured unit %08x (slot field %u) ended after %lu ms; state word F3C %08x, pos (%.0f, %.0f, %.0f)", unit, rd32(unit + 0xE2C),
               (unsigned long)(GetTickCount() - th_t0[c - caps]), rd32(unit + 0xF3C), (double)rdf_(unit + 0x40), (double)rdf_(unit + 0x44), (double)rdf_(unit + 0x48));
        th_t0[c - caps] = 0;
    }
    if (rd32(unit + 0xE2C) <= 1 && InterlockedIncrement(&kind_calls) <= 40)
        r1_log("capture: setKind(%d) on unit %08x (slot field %u, kind %u, %s), caller %08x", v, unit, rd32(unit + 0xE2C), rd32(unit + 0xE30), c ? "captured" : "not captured", caller);
    orig_setkind(self, v);
}

/* rel031 A (tester JeferesSoares, issue #3, Ep 2-1 "Jessica helps Chris up"): the story's PcsMainCharacterMove (exec 0x779a90 -> 0x770750 start, 0x770970 per-frame update, 0x770a60 end) walks a unit with the
 * AI mover (unit + 0x1630: goal at mover + 0x3E0, arrival flag mover + 0x150 bit 7) and WAITS for the arrival (mPcsIsEndCharacterMove = 0x6B1D10(unit, range) from the single caller 0x770a3d; with the
 * move's end range 0.0 the engine answers true only from the mover's own arrival flag). The mod refuses the story's setKind(2) on the second human (he stays playable: hook_setkind above), so his mover
 * never runs and the move never ends: the scene 21_060_0 waits in node n42 (move of chara 1 to (5554,-1837,1642)) for ever and "Jessica helps Chris up" (n37 .. n57) never plays. Lab 2026-12-03: the goal was
 * in his mover, the flag clear; setting bit 7 by hand is what the stock mover does on arrival.
 * Rule: while the story's move is on a captured human whose ThinkOff was refused (th_t0 set), the question "has he arrived" is answered yes when he stands within ARR_NEAR units of the goal (the stock test
 * with range 0 never says so) or when ARR_MS have passed since the move began (the next scene step places him itself: Transfer / Hosei). `cap arrive 0|1`. */
#define IA_FN_ARR 0x6B1D10u
#define ARR_MS 20000u   /* rel032: was 8000 (the tester was "teleported next to Chris" while still on his way to the story's goal) */
#define ARR_NEAR 350.0f
static hk_t hk_arr;
static unsigned (FC *orig_arr)(unsigned, unsigned, float);
static volatile int arrive_on = 1;
static volatile LONG arrive_n, arrive_near_n, arrive_time_n;
static unsigned FC hook_arrived(unsigned unit, unsigned edx, float eps)
{
    unsigned r = orig_arr(unit, edx, eps);
    if ((r & 0xFF) || !arrive_on)
        return r;
    capu_t *c = cap_find(unit);
    DWORD t0 = c ? th_t0[c - caps] : 0;
    unsigned m = t0 ? rd32(unit + 0x1630) : 0;
    if (!t0 || m < 0x10000)
        return r;
    float gx = rdf_(m + 0x3E0), gy = rdf_(m + 0x3E4), gz = rdf_(m + 0x3E8), px = rdf_(unit + 0x40), py = rdf_(unit + 0x44), pz = rdf_(unit + 0x48);
    float dh = sqrtf((gx - px) * (gx - px) + (gz - pz) * (gz - pz));
    LONG sw = (LONG)(GetTickCount() - t0);   /* th_t0 carries bit 0 set: the first pass can be 1 ms before it */
    DWORD waited = sw > 0 ? (DWORD)sw : 0;
    int near_ = dh <= ARR_NEAR && fabsf(gy - py) <= ARR_NEAR;
    if (!near_ && waited < ARR_MS)
        return r;
    LONG n = InterlockedIncrement(&arrive_n);
    InterlockedIncrement(near_ ? &arrive_near_n : &arrive_time_n);
    {   /* rel031 (SD DOOR, 2026-12-04): the next step of a scene (92_039_0 n11) is a Transfer + motion that assume the unit stands on the goal: from 1300 u away it sent the human sliding along his heading for the
         * whole scene. So "arrived" also PLACES him on the goal, as the stock mover would have walked him there: the move object's teleport byte, position, velocity cleared (the split rescue's placement). */
        unsigned mo = rd32(unit + 0xE88);
        float to[3] = {gx, gy, gz};
        unsigned zero = 0;
        if (mo > 0x10000) wr8(mo + 0x2B4, 1);
        wr(unit + 0x40, to, 12);
        wr(unit + 0x4C, &zero, 4);
        if (mo > 0x10000) wr(mo + 0x2B8, &zero, 4);
    }
    if (n <= 24)
        r1_log("capture: the story's walk of captured unit %08x (slot field %u) to (%.0f, %.0f, %.0f) is counted as arrived and he is placed on the goal: %s (%.0f units away after %lu ms; the engine's own mover does not run for him) (#%ld)", unit, rd32(unit + 0xE2C),
               (double)gx, (double)gy, (double)gz, near_ ? "he is near the goal" : "the time is up", (double)dh, (unsigned long)waited, (long)n);
    return 1;
}

static int hooks_install(void)
{
    static const unsigned char b_pd[] = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8};
    static const unsigned char b_v89[] = {0x56, 0x8B, 0xF1, 0x8B, 0x86, 0x1C, 0x0E, 0x00, 0x00};
    static const unsigned char b_v10[] = {0x8B, 0x81, 0x1C, 0x0E, 0x00, 0x00, 0xC1, 0xE8, 0x1E};
    static const unsigned char b_think[] = {0x56, 0x8B, 0xF1, 0x8B, 0x4E, 0x30};
    static const unsigned char b_own[] = {0x8B, 0x81, 0xF4, 0x00, 0x00, 0x00};
    int ok = 1;
    if (getenv("REV1_MTRACE")) mtrace_on = 1;
    ok &= hook_install(&hk_pd, AD.fn_padData, b_pd, 6, (void *)hook_padData);
    ok &= hook_install(&hk_v8, AD.fn_v8, b_v89, 9, (void *)hook_v8);
    ok &= hook_install(&hk_v9, AD.fn_v9, b_v89, 9, (void *)hook_v9);
    ok &= hook_install(&hk_v10, AD.fn_v10, b_v10, 9, (void *)hook_v10);
    ok &= hook_install(&hk_think, AD.fn_think, b_think, 6, (void *)hook_think);
    ok &= hook_install(&hk_own, AD.fn_own, b_own, 6, (void *)hook_own);
    orig_padData = (void (TC *)(void *, unsigned))hk_pd.tramp;
    orig_v8 = (void (FC *)(unsigned))hk_v8.tramp;
    orig_v9 = (void (FC *)(unsigned))hk_v9.tramp;
    orig_v10 = (void (FC *)(unsigned))hk_v10.tramp;
    orig_think = (void (FC *)(unsigned))hk_think.tramp;
    orig_own = (unsigned (FC *)(unsigned))hk_own.tramp;
    {   /* the aim gate's question (aimgate1.h), called, not hooked: only when its bytes are the supported build's */
        static const unsigned char b_aim[] = {0x83, 0xEC, 0x0C, 0x53, 0x56, 0x8B, 0xF1, 0x8B, 0x86};
        unsigned char cur[sizeof b_aim];
        if (!can_aim && r1_safe_read((void *)AG1_CANAIM_FN, cur, sizeof cur) && !memcmp(cur, b_aim, sizeof b_aim))
            can_aim = (unsigned char (__attribute__((thiscall)) *)(void *, int))AG1_CANAIM_FN;
        if (!can_aim)
            r1_log("capture: 0x%X differs from the supported build: the second human's aim gate stays the own human's (stock)", AG1_CANAIM_FN);
    }
    {   /* fix022, optional: the central action-command update in the other human's context (interact1.h) */
        static const unsigned char b_act[] = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF0};
        if (hook_install(&hk_act, IA_FN_ACT, b_act, 6, (void *)hook_act))
            orig_act = (void (FC *)(unsigned))hk_act.tramp;
        else
            r1_log("capture: the action-command hook is NOT installed (bytes differ): the second human's buttons are not read for objects");
    }
    {   /* rel032, optional: the lift's who-is-inside word with two humans (3-1 elevator) */
        static const unsigned char b_elev[] = {0x55, 0x57, 0x8B, 0xF9, 0x33, 0xED, 0x39, 0xAF, 0x38, 0x0F, 0x00, 0x00};
        if (hook_install(&hk_elev, IA_FN_ELEV, b_elev, 12, (void *)hook_elev))
            orig_elev = (void (FC *)(unsigned, unsigned))hk_elev.tramp;
        else
            r1_log("capture: the lift hook is NOT installed (bytes differ): two humans in the 3-1 lift stay two players");
    }
    {   /* rel036, optional: an insert of a node that is still linked is skipped instead of killing the game (elist1.h) */
        static const unsigned char b_eli[] = {0x56, 0x8B, 0x74, 0x24, 0x0C};   /* push esi; mov esi, [esp+0xC]: whole instructions */
        const char *v = getenv("REV1_LAB_NOELIST");
        if (v && v[0] == '1')
            el_on = 0, r1_log("elist: switched off by REV1_LAB_NOELIST=1 (stock behaviour, lab A/B)");
        if (hook_install(&hk_eli, EL_FN_INSERT, b_eli, 5, (void *)hook_eli))
            orig_eli = (void (FC *)(unsigned, unsigned, unsigned, unsigned))hk_eli.tramp;
        else
            r1_log("capture: the enemy-list insert hook is NOT installed (bytes differ): a node that is still linked stays an engine assertion");
    }
    {   /* fix026i, optional: the story zones answer for both local humans (class bit aliasing) */
        static const unsigned char b_zone[] = {0x83, 0xEC, 0x08, 0xA1, 0x14, 0x91, 0x16, 0x01};
        static const unsigned char b_hcc[] = {0x51, 0xA1, 0x14, 0x91, 0x16, 0x01, 0x53, 0x8B, 0xD9};
        if (!getenv("REV1_NOZONE")) {
            if (hook_install(&hk_hcc, IA_FN_HCC, b_hcc, 9, (void *)hook_hcc))
                orig_hcc = (unsigned (FC *)(unsigned, unsigned, unsigned, unsigned))hk_hcc.tramp;
            else
                r1_log("capture: the hit-chara hook is NOT installed (bytes differ)");
        }
        if (getenv("REV1_NOZONE"))
            r1_log("capture: the story-zone hook is switched off by REV1_NOZONE");
        else if (hook_install(&hk_zone, IA_FN_ZONE, b_zone, 8, (void *)hook_zone))
            orig_zone = (unsigned (FC *)(unsigned, unsigned, unsigned, unsigned))hk_zone.tramp;
        else
            r1_log("capture: the story-zone hook is NOT installed (bytes differ): the second human cannot trigger the story prompts");
    }
    {   /* fix026i, optional: the prompt icon sprites are drawn in the viewport of their owner only */
        static const unsigned vts[2] = {0x107FF90u, 0x107FDC8u};
        DWORD old;
        int ok = rd32(vts[0] + 44) == IA_FN_DRAW && rd32(vts[1] + 44) == IA_FN_DRAW && VirtualProtect((void *)vts[0], 48, PAGE_READWRITE, &old);
        if (ok) {
            *(unsigned *)(vts[0] + 44) = (unsigned)(uintptr_t)hook_drw;
            VirtualProtect((void *)vts[0], 48, old, &old);
            ok = VirtualProtect((void *)vts[1], 48, PAGE_READWRITE, &old);
            if (ok) {
                *(unsigned *)(vts[1] + 44) = (unsigned)(uintptr_t)hook_drw;
                VirtualProtect((void *)vts[1], 48, old, &old);
            }
        }
        if (ok)
            orig_drw = (void (FC *)(unsigned, unsigned, unsigned))(uintptr_t)IA_FN_DRAW, drw_on = 1;
        else
            r1_log("capture: the prompt-icon draw (sprite vtables) is NOT patched (unexpected slot 11): the first human's prompt icon may show in the other half");
    }
    {   /* fix022, optional: the objects of the other human are owned by him (the owner slot getter / setter above) */
        static const unsigned char b_og[] = {0x8B, 0x81, 0x7C, 0x0E, 0x00, 0x00}, b_os[] = {0x8B, 0x44, 0x24, 0x04, 0x89, 0x81, 0x7C, 0x0E, 0x00, 0x00};
        int g = hook_install(&hk_ogt, 0x6C9FD0u, b_og, 6, (void *)hook_oget), t = hook_install(&hk_ost, 0x6C9FC0u, b_os, 10, (void *)hook_oset);
        if (!g || !t)
            r1_log("capture: the owner-slot hooks are NOT installed (getter %d, setter %d): a door of the second human turns into a remote copy", g, t);
    }
    {   /* optional: without it the capture works as before (only the game's setKind is not seen) */
        static const unsigned char b_kind[] = {0x56, 0x57, 0x8B, 0x7C, 0x24, 0x0C};
        if (hook_install(&hk_kind, 0x6A7B40u, b_kind, 6, (void *)hook_setkind))
            orig_setkind = (void (__attribute__((thiscall)) *)(void *, int))hk_kind.tramp;
        else
            r1_log("capture: setKind hook NOT installed (bytes differ): a reset of a captured human is still caught by the per-pass field check");
    }
    {   /* rel031 A, optional: the story's walk of the second human ends (hook_arrived above) */
        static const unsigned char b_arr[] = {0x8B, 0x89, 0x30, 0x16, 0x00, 0x00};
        if (hook_install(&hk_arr, IA_FN_ARR, b_arr, 6, (void *)hook_arrived))
            orig_arr = (unsigned (FC *)(unsigned, unsigned, float))hk_arr.tramp;
        else
            r1_log("capture: the story-walk arrival hook is NOT installed (bytes differ): a story walk of the second human can wait for ever");
    }
    hooks_on = 1;
    return ok;
}

static void hooks_remove(void)
{
    ia_diag_hooks(0);
    hook_remove(&hk_ost);
    hook_remove(&hk_ogt);
    hook_remove(&hk_act);
    hook_remove(&hk_zone);
    hook_remove(&hk_hcc);
    hook_remove(&hk_elev);
    hook_remove(&hk_eli);
    hook_remove(&hk_arr);
    if (drw_on) {   /* the sprite vtables back */
        DWORD old;
        for (int i = 0; i < 2; i++) {
            unsigned vt = i ? 0x107FDC8u : 0x107FF90u;
            if (VirtualProtect((void *)vt, 48, PAGE_READWRITE, &old)) {
                *(unsigned *)(vt + 44) = IA_FN_DRAW;
                VirtualProtect((void *)vt, 48, old, &old);
            }
        }
        drw_on = 0;
    }
    hook_remove(&hk_kind);
    hook_remove(&hk_own);
    hook_remove(&hk_think);
    hook_remove(&hk_v10);
    hook_remove(&hk_v9);
    hook_remove(&hk_v8);
    hook_remove(&hk_pd);
    hooks_on = 0;
}

/* ---- Raid guard ---- */
static int game_mode(void)
{
    unsigned holder = rd32(AD.gamesys_ptr), data = holder ? rd32(holder + 0x24) : 0;
    return data ? (int)rd32(data + 0x20) : 0;
}
static int raid_active(void)
{
    if (force_raid)
        return 1;
    unsigned cm = rd32(AD.coopmgr_ptr), pm = cm ? rd32(cm + 0xF4) : 0xFFFFFFFFu;
    return game_mode() != 0 || pm == 1 || pm == 2;
}

/* ---- input sources ---- */
typedef struct {
    int kind;
    r1_input_t last;   /* what was published to the game last (remote: raw record + latched presses) */
    r1_input_t raw;    /* the last remote record as received */
    unsigned seq, ts, accepted, stale, timeouts;
    int have, neutralised, latched;
    DWORD recv_tick, hold_until[16], lt_until, rt_until;
    uint8_t lt_hold, rt_hold;
} src_t;
static src_t src[2];
static volatile int latch_ms = 40;
static int pad_is_remote(unsigned pad) { return pad < 2 && src[pad].kind == CAP_REMOTE; }
/* rel027t: slot 1 is a local human on a native (real) pad: not a remote puppet, not a script */
static int pad_is_native(int pad)
{
    return pad >= 0 && pad < 2 && src[pad].kind == CAP_NATIVE && !blocked;
}
static int pad1_is_real_human(void)
{
    if (src[1].kind != CAP_NATIVE || blocked || (kbx_on && kbx_req))   /* (a kbpad exchange: pad slot 1 is the neutral pad of the keyboard, not a real gamepad) */
        return 0;
    for (int i = 0; i < MAXCAP; i++)
        if (caps[i].active && caps[i].pad == 1)
            return 1;
    return 0;
}

static void publish(int slot, const r1_input_t *r) { testmode_pad_set(slot, 1, r); }

/* A press that is shorter than the game's poll interval (one record pressed, the next one released, both between two polls) would never be seen: the game derives its
 * "pressed this frame" edges from poll to poll. A newly pressed button / trigger of a remote record therefore stays pressed for latch_ms (40) even when the next record releases it. */
static void publish_remote(int slot, DWORD now)
{
    src_t *s = &src[slot];
    r1_input_t e = s->raw;
    int latched = 0;
    for (int b = 0; b < 16; b++)
        if (!(e.buttons & (1u << b)) && (int)(s->hold_until[b] - now) > 0)
            e.buttons |= (uint16_t)(1u << b), latched = 1;
    if (e.lt < s->lt_hold && (int)(s->lt_until - now) > 0)
        e.lt = s->lt_hold, latched = 1;
    if (e.rt < s->rt_hold && (int)(s->rt_until - now) > 0)
        e.rt = s->rt_hold, latched = 1;
    s->latched = latched;
    s->last = e;
    publish(slot, &e);
}

void capture_set_source(int slot, int kind)
{
    if (slot < 0 || slot > 1)
        return;
    r1_input_t z;
    memset(&z, 0, sizeof z);
    if (kind == CAP_NATIVE) {
        src[slot].kind = CAP_NATIVE;
        testmode_pad_set(slot, 0, &z);   /* the synthetic pad goes away: the game's own XInput user <slot> is polled again */
        return;
    }
    src[slot].kind = kind;
    src[slot].last = src[slot].raw = z;
    src[slot].latched = 0;
    memset(src[slot].hold_until, 0, sizeof src[slot].hold_until);
    src[slot].lt_until = src[slot].rt_until = 0;
    src[slot].have = 0;
    src[slot].neutralised = 0;
    src[slot].recv_tick = GetTickCount();
    publish(slot, &z);   /* connected and neutral: the game assigns the pad slot to it */
}

int capture_push_remote(int slot, const r1_input_t *rec, unsigned seq, unsigned ts_ms)
{
    if (slot < 0 || slot > 1 || !rec)
        return 0;
    src_t *s = &src[slot];
    if (s->have && (int)(seq - s->seq) <= 0) {
        s->stale++;
        return 0;
    }
    DWORD now = GetTickCount();
    uint16_t newly = (uint16_t)(rec->buttons & ~s->raw.buttons);
    for (int b = 0; b < 16; b++)
        if (newly & (1u << b))
            s->hold_until[b] = now + (DWORD)latch_ms;
    if (rec->lt > s->raw.lt)
        s->lt_hold = rec->lt, s->lt_until = now + (DWORD)latch_ms;
    if (rec->rt > s->raw.rt)
        s->rt_hold = rec->rt, s->rt_until = now + (DWORD)latch_ms;
    s->raw = *rec;
    s->last = *rec;
    s->seq = seq, s->ts = ts_ms, s->have = 1, s->neutralised = 0;
    s->recv_tick = now;
    s->accepted++;
    if (s->kind == CAP_REMOTE)
        publish_remote(slot, now);
    return 1;
}

void capture_set_latch(int ms) { latch_ms = ms < 0 ? 0 : ms; }

void capture_set_remote_timeout(int ms) { remote_timeout_ms = ms; }

/* ---- scripted tracks (lab bot): timed records played as the source of a pad slot, the same funnel as a remote record ---- */
typedef struct {
    unsigned t_ms;
    r1_input_t r;
} trk_t;
typedef struct {
    trk_t *a;
    int n, cap, state, idx, loop, user; /* state 0 idle, 1 recording, 2 playing */
    DWORD t0, stop_at, last_ms;
} trk_slot_t;
static trk_slot_t tk[2];

static trk_t *trk_buf(int slot)
{
    if (!tk[slot].a) {
        tk[slot].cap = 20000;
        tk[slot].a = (trk_t *)calloc((size_t)tk[slot].cap, sizeof(trk_t));
    }
    return tk[slot].a;
}

static void trk_frame(void)
{
    for (int slot = 0; slot < 2; slot++) {
        trk_slot_t *t = &tk[slot];
        if (t->state == 0)
            continue;
        DWORD now = GetTickCount() - t->t0;
        if (t->state == 1) {
            r1_input_t r;
            memset(&r, 0, sizeof r);
            testmode_pad_peek(t->user, &r);
            if (t->n < t->cap && (t->n == 0 || memcmp(&r, &t->a[t->n - 1].r, sizeof r) != 0 || now - t->last_ms >= 100)) {
                t->a[t->n].t_ms = now, t->a[t->n].r = r, t->n++;
                t->last_ms = now;
            }
            if (now >= t->stop_at) {
                t->state = 0;
                r1_log("capture: track %d recorded: %d samples over %u ms", slot, t->n, (unsigned)now);
            }
        } else if (t->n > 0) {
            if (now > t->a[t->n - 1].t_ms + 200) {
                if (t->loop) {
                    t->t0 = GetTickCount(), t->idx = 0, now = 0;
                } else {
                    r1_input_t z;
                    memset(&z, 0, sizeof z);
                    src[slot].last = z;
                    publish(slot, &z);
                    t->state = 0;
                    r1_log("capture: track %d finished", slot);
                    continue;
                }
            }
            while (t->idx + 1 < t->n && t->a[t->idx + 1].t_ms <= now)
                t->idx++;
            src[slot].last = t->a[t->idx].r;
            publish(slot, &t->a[t->idx].r);
        }
    }
}

static int trk_play(int slot, int loop, char *out, int size)
{
    if (slot < 0 || slot > 1 || tk[slot].n < 1) {
        snprintf(out, size, "track %d: nothing recorded/loaded (or bad slot)", slot);
        return 0;
    }
    src[slot].kind = CAP_SCRIPT;
    tk[slot].loop = loop, tk[slot].idx = 0, tk[slot].t0 = GetTickCount(), tk[slot].state = 2;
    return 1;
}

/* ---- camera follow ---- */
static unsigned unit_by_slot(unsigned slot)
{
    unsigned sp = rd32(AD.splayer_ptr);
    if (!sp)
        return 0;
    unsigned head = rd32(sp + 0x30), endp = rd32(sp + 0x34);
    for (int guard = 0; head && head != endp && guard < 40; guard++, head = rd32(head + 8)) {
        unsigned unit = rd32(head + 0x10);
        if (unit && rd32(unit + 0xE2C) == slot && is_player_class(unit))
            return unit;
    }
    return 0;
}

/* The stock camera does not follow the own slot (its target stays on the first character): a player-class target (not a cutscene / event camera target) is replaced
 * by the own slot's unit; written only when it differs */
static void cam_set_slot(unsigned slot)
{
    unsigned root = rd32(AD.camroot_ptr), mgr = root ? rd32(root + 0xCE0) : 0, want = unit_by_slot(slot);
    if (mgr && want && is_player_class(rd32(mgr + 0x74))) {
        wr32(mgr + 0x74, want);
        wr32(mgr + 0x78, want);
    }
}
static void cam_follow(void)
{
    if (!own_on || !camera_follow || blocked)
        return;
    unsigned root = rd32(AD.camroot_ptr), mgr = root ? rd32(root + 0xCE0) : 0;
    if (!mgr)
        return;
    unsigned t = rd32(mgr + 0x74);
    if (!t || !is_player_class(t))
        return;
    unsigned want = unit_by_slot(own_slot);
    if (want && want != t) {
        wr32(mgr + 0x74, want);
        wr32(mgr + 0x78, want);
    }
}

/* ---- the per-pass work (game thread) ---- */
static void apply(void)
{
    int raid = raid_active();
    if (raid && !blocked) {
        if (hooks_on) {
            release_all();
            hooks_remove();
        }
        blocked = CAP_BLOCK_RAID;
        r1_log("capture: Raid scene/session active (mode %d): hooks removed, nothing is touched", game_mode());
    } else if (!raid && blocked == CAP_BLOCK_RAID) {
        blocked = CAP_BLOCK_NONE;
        r1_log("capture: campaign again, capture may run");
    }
    int need = roles[0].en || roles[1].en || own_req || ext_req;
    for (int i = 0; i < MAXCAP; i++)
        if (caps[i].active && caps[i].flip && !roles[caps[i].role].en)
            cap_release(&caps[i]);
    if (blocked)
        return;
    if (need && !hooks_on) {
        if (!hooks_install()) {
            hooks_remove();
            blocked = CAP_BLOCK_BUILD;
            r1_log("capture: a hook point did not match the supported build, all hooks removed");
        } else {
            r1_log("capture: hooks installed (padData, dispatchers 8/9/10, state machine phase, own slot)");
        }
    } else if (!need && hooks_on) {
        release_all();
        hooks_remove();
        r1_log("capture: no role bound, hooks removed");
    }
}

void capture_set_kbskip(int on) { kbskip_req = on != 0; }
int capture_kbskip_state(void) { return kbskip_req ? (hk_kb.on ? 2 : 1) : (hk_kb.on ? 3 : 0); }
void capture_set_kbskip_pads(unsigned mask)
{
    mask &= 3u;
    kbskip_mask = mask ? mask : KB1_DEFAULT_MASK;
}
unsigned capture_kbskip_pads(void) { return kbskip_mask; }

void capture_kbskip_text(char *out, int size)
{
    snprintf(out, size, "keeps pad slot %s through the keyboard-mode wipe (the keyboard still fills the current slot); calls %u, in keyboard mode %u, kept %u, current slot was a kept pad %u "
             "(last current %u), keyboard mode now %u",
             kb1_mask_name(kbskip_mask), kb_st.calls, kb_st.kbcalls, kb_st.kept, kb_st.cur_hit, kb_st.last_cur, gp() ? rd32(gp() + KB1_MODE_OFF) : 0);
}

static void kbskip_apply(void)
{
    static const unsigned char b_kb[] = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8};
    if (kbskip_req && !hk_kb.on && !raid_active()) {
        if (hook_install(&hk_kb, KB1_FN, b_kb, 6, (void *)hook_kb)) {
            r1_log("capture: kbskip hook on 0x88CB10: in keyboard mode the raw data of pad slot %s is kept, the keyboard still fills the current slot", kb1_mask_name(kbskip_mask));
        } else
            kbskip_req = 0;
    } else if ((!kbskip_req || raid_active()) && hk_kb.on) {
        hook_remove(&hk_kb);
        r1_log("capture: keyboard-mode wipe hook removed");
    }
}

/* rel027y (owner finding C2: the second human walks through the NPC of the first Genesis hand-out, the first one is blocked). The story sets the collision values per CHARACTER TYPE: every
 * shape of a unit has +0x120 (mType: 1 = "not pushed back") and +0x124 (mPrio) written by the Pcs SetCollisionPrio action (FUN_00770560 -> FUN_006E3340 / FUN_006E3480). For the stock AI partner
 * (type 1) the 1-2 story sets (mType 1, prio 8) while the partner scans for the Genesis (12_110_0_main n7 "osarenai") and the NPC (type 3, O'Brien) gets (1, 8): two shapes that are both
 * "not pushed" pass through each other. The first human (type 0) gets (0, 7), so he is pushed back by the NPC. A human second player is not an AI partner: he gets the first human's values,
 * so the NPC blocks both. Mirrored every frame from the first human's shape 0 onto all shapes of the second human (not while either is dead). `cap collmirror 0` = stock (lab A/B). */
static volatile int coll_mirror_on = 1;
static volatile LONG coll_mirror_writes, coll_mirror_frames;
static void coll_pass(void)
{
    if (!coll_mirror_on)
        return;
    unsigned ref = 0;
    for (int j = 0; j < MAXCAP; j++)
        if (caps[j].active && caps[j].flip && rd32(caps[j].unit + 0xE2C) == 0)
            ref = caps[j].unit;
    if (!ref || (rd32(ref + 0xE1C) & 1))
        return;
    unsigned co0 = rd32(ref + 0xE84), arr0 = co0 ? rd32(co0 + 0x2F8) : 0, cnt0 = co0 ? rd32(co0 + 0x304) : 0, sh0 = (arr0 && cnt0) ? rd32(arr0) : 0;
    if (!sh0)
        return;
    int v120 = (int)rd32(sh0 + 0x120), v124 = (int)rd32(sh0 + 0x124);
    for (int i = 0; i < MAXCAP; i++) {
        if (!caps[i].active || !caps[i].flip || caps[i].lost || rd32(caps[i].unit + 0xE2C) == 0 || (rd32(caps[i].unit + 0xE1C) & 1))
            continue;
        unsigned co = rd32(caps[i].unit + 0xE84), arr = co ? rd32(co + 0x2F8) : 0, cnt = co ? rd32(co + 0x304) : 0;
        for (unsigned k = 0; arr && k < cnt && k < 16; k++) {
            unsigned sh = rd32(arr + 4 * k);
            if (!sh)
                continue;
            if ((int)rd32(sh + 0x120) != v120 || (int)rd32(sh + 0x124) != v124) {
                *(volatile int *)(sh + 0x120) = v120;
                *(volatile int *)(sh + 0x124) = v124;
                if (InterlockedIncrement(&coll_mirror_writes) <= 12)
                    r1_log("capture: collision values of the second human %08x set to the first human's (+0x120 %d, +0x124 %d) [write #%ld]", caps[i].unit, v120, v124, (long)coll_mirror_writes);
            }
        }
    }
    coll_mirror_frames++;
}

void capture_frame(void)
{
    kbskip_apply();
    trk_frame();
    DWORD now = GetTickCount();
    int tmo = remote_timeout_ms;
    for (int s = 0; s < 2; s++)
        if (tmo > 0 && src[s].kind == CAP_REMOTE && !src[s].neutralised && (int)(now - src[s].recv_tick) > tmo) {
            r1_input_t z;
            memset(&z, 0, sizeof z);
            if (memcmp(&src[s].last, &z, sizeof z) != 0) {
                src[s].last = src[s].raw = z;
                src[s].latched = 0;
                memset(src[s].hold_until, 0, sizeof src[s].hold_until);
                src[s].lt_until = src[s].rt_until = 0;
                publish(s, &z);
                src[s].timeouts++;
            }
            src[s].neutralised = 1;
        }
    if (cam_restore) {
        cam_restore = 0;
        if (!blocked)
            cam_set_slot(0);
    }
    for (int s = 0; s < 2; s++)
        if (src[s].kind == CAP_REMOTE && src[s].latched)
            publish_remote(s, now);
    apply();
    ubind_pass();
    ia_scan();
    if (!hooks_on)
        return;
    {   /* pass start: the workers are idle, nothing may hold a swapped slot; repair a leak (a restore that raced) */
        unsigned g = gp();
        if (g && *(volatile unsigned *)(g + 0x870) != 0) {
            if (++slot_leaks <= 5)
                r1_log("capture: sGamePad+0x870 was %u at the start of a pass (leak #%u), reset to 0", *(volatile unsigned *)(g + 0x870), slot_leaks);
            *(volatile unsigned *)(g + 0x870) = 0;
        }
        /* The game switches PadData[k] between "keyboard" (device kind 6, after a key was used for the menus) and "pad" in FUN_00888FD0, ONCE, when it sees pad activity while it is in
         * keyboard mode (sGamePad+0x874 = 1). If that moment passed with the wrong slot current (the leak above), the kind stays 6 and the pad of that slot is ignored forever
         * (the aim trigger read the keyboard map). A pad slot that shows input while its PadData says keyboard gets the keyboard mode back so the game's own transition runs again. */
        static DWORD last_fix;
        for (int s = 0; g && s < 2; s++) {
            int kb_slot = testmode_pad_kbpad_get() && ((kbx_on && kbx_req) ? (s == 1) : (s == 0));
            if (!kb_slot && rd32(g + 0x638 + 0x90 * (unsigned)s) == 6 && rd32(g + 0x198 + 0x2CC * (unsigned)s) != 0 && rd32(g + 0x874) == 0 && GetTickCount() - last_fix > 500) {
                wr32(g + 0x874, 1);
                last_fix = GetTickCount();
                r1_log("capture: pad slot %d has input but PadData says keyboard: keyboard mode set so the game switches the device kind", s);
            }
        }
    }
    cam_follow();
    for (int i = 0; i < MAXCAP; i++)
        if (caps[i].active && (!is_player_class(caps[i].unit) || ctl_obj_of(caps[i].unit) != caps[i].ctl_obj)) {
            r1_log("capture: unit %08x is gone (freed by a load / area change); the role stays bound", caps[i].unit);
            caps[i].active = 0;
            th_t0[i] = 0, hold_since[i] = 0, hold_req_t[i] = 0;
        }
    /* a captured human whose control type / kind / upper mode is not 1 any more (a path that is not setKind, or setKind allowed): logged; written back while keep_capture */
    for (int i = 0; i < MAXCAP; i++) {
        capu_t *c = &caps[i];
        if (!c->active || !c->flip) continue;
        hold_pass(i, c, GetTickCount());
        lock_pass(i, c, GetTickCount());
        mtrace_pass(i, c);
        if (i == 0)
            coll_pass();
        unsigned th = rd32(c->unit + 0xFA4), ct = rd32(c->ctl_obj + 0x34), kd = rd32(c->unit + 0xE30), tm = th ? rd32(th + 0x34) : 1;
        int d = ck_fields(ct, kd, tm, th, c->think_obj, keep_capture);
        if (d == CK_PASS) {
            if (c->lost && keep_capture) c->lost = 0;
            continue;
        }
        if (d == CK_LOST && c->lost) continue;   /* known (keep 0): logged once */
        LONG n = InterlockedIncrement(&field_fixes);
        if (d == CK_KEEP) {
            wr32(c->ctl_obj + 0x34, 1), wr32(c->unit + 0xE30, 1);
            if (th) wr32(th + 0x34, 1);
            c->think_obj = th, c->lost = 0;
        } else {
            c->lost = 1;
        }
        if (n <= 20)
            r1_log("capture: captured unit %08x (slot field %u) found with control type %u, kind %u, upper mode %u (think %08x, was %08x)%s", c->unit, rd32(c->unit + 0xE2C), ct, kd, tm, th,
                   c->think_obj, keep_capture ? ": written back to 1" : ": left (cap keep 0), the capture is LOST");
    }
}

/* the captured unit is driven by its pad slot right now (taken over, fields 1); 0 = not captured, passive, or the game took him back (lost) */
int capture_unit_human(unsigned unit)
{
    for (int i = 0; i < MAXCAP; i++)
        if (caps[i].active && caps[i].unit == unit)
            return caps[i].flip && !caps[i].lost && rd32(caps[i].ctl_obj + 0x34) == 1 && rd32(unit + 0xE30) == 1;
    return 0;
}

int capture_init(void)
{
    if (inited)
        return 0;
    inited = 1;
    InitializeCriticalSection(&swap_cs);
    swap_cs_ready = 1;
    lt_add_frame_cb(capture_frame);
    r1_log("capture: module ready (no hook is installed until a role or the own slot is requested)");
    return 0;
}

/* ---- API ---- */
void capture_bind(int unit_slot, int pad_slot)
{
    if (unit_slot < 0 || unit_slot > 1 || pad_slot < 0 || pad_slot > 1)
        return;
    roles[unit_slot].pad = pad_slot;
    roles[unit_slot].en = 1;
    for (int i = 0; i < MAXCAP; i++)   /* already seen: a passive entry is dropped (taken over properly at its next phase), a taken one moves to the new pad slot */
        if (caps[i].active && caps[i].role == unit_slot) {
            if (caps[i].flip)
                caps[i].pad = pad_slot;
            else
                caps[i].active = 0;
        }
}

void capture_unbind(int unit_slot)
{
    for (int e = 0; e < 2; e++)
        if (unit_slot < 0 || unit_slot == e)
            roles[e].en = 0;
    /* the captured units are given back by apply() on the game thread */
}

/* rel029a (Hunk's doors in 1-3): the story's partner that gives up slot field 1 to Hunk was taken over (kind 1, control type 1) and stayed so: a switched-off human unit that is neither the "other
 * player" nor running makes the action-command manager (0x412600) give up for the whole frame whenever Hunk's pad is the one being read, so Hunk's A never reached a door. Giving the unit back
 * (kind / control type / upper mode as the game had them) makes it an AI partner again, which the manager's player loop skips (the same state as Parker in 2-2). Called on the game thread. */
int capture_release_unit(unsigned unit)
{
    int n = 0;
    if (swap_cs_ready)
        EnterCriticalSection(&swap_cs);
    capu_t *c = cap_find(unit);
    if (c && c->active) {
        cap_release(c);
        n = 1;
    }
    if (swap_cs_ready)
        LeaveCriticalSection(&swap_cs);
    return n;
}

void capture_set_own(int unit_slot)
{
    if (unit_slot < 0) {
        int was = own_on;
        own_on = 0;
        own_req = 0;
        if (was && camera_follow)
            cam_restore = 1;   /* done on the game thread in the next pass */
        return;
    }
    own_slot = (unsigned)(unit_slot > 1 ? 1 : unit_slot);
    own_req = 1;
    own_on = 1;
}

void capture_set_camera_follow(int on) { camera_follow = on != 0; }

int capture_busy(void) { return hooks_on || roles[0].en || roles[1].en || own_req || ext_req; }

void capture_ext_request(int on) { ext_req = on != 0; }
void capture_set_view_index(int unit_slot, unsigned view)
{
    if (unit_slot >= 0 && unit_slot < 2)
        view_idx[unit_slot] = view;
}
int capture_hooks_ready(void) { return hooks_on && !blocked; }
void capture_own_scope(int slot)
{
    LONG me = (LONG)GetCurrentThreadId();
    if (slot < 0 || slot > 1 || !hooks_on) {   /* close this thread's scope */
        for (int i = 0; i < SCOPE_MAX; i++)
            if (scope_tid[i] == me) {
                scope_tid[i] = 0;
                InterlockedDecrement(&scope_n);
            }
        return;
    }
    for (int i = 0; i < SCOPE_MAX; i++)
        if (scope_tid[i] == me) {
            scope_slot[i] = slot;
            return;
        }
    for (int i = 0; i < SCOPE_MAX; i++)
        if (InterlockedCompareExchange(&scope_tid[i], me, 0) == 0) {
            scope_slot[i] = slot;
            InterlockedIncrement(&scope_n);
            return;
        }
}
int capture_own_effective(void)
{
    if (own_on && !blocked)
        return (int)own_slot;
    unsigned cm = rd32(AD.coopmgr_ptr), pm = cm ? rd32(cm + 0xF4) : 0;
    return pm == 1 || pm == 2 ? (int)(rd32(cm + 0xF8) & 1) : 0;   /* what 0x87E1B0 answers without our override: pm - 1 <= 1 ? [+0xF8] : 0 */
}

/* rel027s (Discord B6, the rifle scope): the second human's scope camera is not a character phase, so the engine's per-slot pad state (PadData aim / zoom words, the zoom button) it
 * reads and writes is the CURRENT slot (sGamePad+0x870 = 0 = the first human's). split.c runs its calls between these two: the same swap lock and thread note as a character's section. */
int capture_slot_begin(int pad, unsigned *old)
{
    unsigned g = gp();
    *old = 0;
    if (!g || pad < 0 || pad > 1)
        return -1;
    int locked = lock_take();
    note_thread();
    *old = *(volatile unsigned *)(g + 0x870);
    *(volatile unsigned *)(g + 0x870) = (unsigned)pad;
    return locked;
}
void capture_slot_end(int token, unsigned old)
{
    if (token < 0)
        return;
    unsigned g = gp();
    if (g)
        *(volatile unsigned *)(g + 0x870) = old;
    if (token)
        LeaveCriticalSection(&swap_cs);
}

void capture_get_state(capture_state_t *st)
{
    memset(st, 0, sizeof *st);
    st->hooks_on = hooks_on, st->blocked = blocked, st->own_on = own_on, st->own_slot = own_slot, st->camera_follow = camera_follow, st->captures = captures_total;
    st->game_mode = game_mode();
    DWORD now = GetTickCount();
    for (int e = 0; e < 2; e++) {
        st->role[e].enabled = roles[e].en, st->role[e].pad = roles[e].pad;
        for (int i = 0; i < MAXCAP; i++)
            if (caps[i].active && caps[i].role == e)
                st->role[e].unit = caps[i].unit, st->role[e].swaps = caps[i].swaps;
        st->src[e].kind = src[e].kind, st->src[e].last = src[e].last, st->src[e].seq = src[e].seq, st->src[e].accepted = src[e].accepted, st->src[e].stale = src[e].stale;
        st->src[e].timeouts = src[e].timeouts, st->src[e].ts = src[e].ts, st->src[e].age_ms = src[e].have ? now - src[e].recv_tick : 0, st->src[e].script_playing = tk[e].state == 2;
    }
}

void capture_status_text(char *out, int size)
{
    capture_state_t st;
    capture_get_state(&st);
    static const char *const kn[] = {"native", "remote", "script"};
    int o = snprintf(out, size, "capture: hooks %s%s, game mode %d, own slot %s%u (camera %s), remote timeout %d ms, %u units taken\n", st.hooks_on ? "ON" : "off",
                     st.blocked == CAP_BLOCK_RAID ? " BLOCKED (Raid)" : st.blocked == CAP_BLOCK_BUILD ? " BLOCKED (build mismatch)" : "", st.game_mode, st.own_on ? "" : "(default) ", st.own_slot,
                     st.camera_follow ? "follows" : "left alone", remote_timeout_ms, st.captures);
    o += snprintf(out + o, size - o, "swap lock: %ld waits, %ld timeouts, %u slot leaks repaired, %d threads ran swapped sections\n", (long)lock_waits, (long)lock_timeouts, slot_leaks, (int)n_swap_tids);
    for (int e = 0; e < 2; e++)
        o += snprintf(out + o, size - o, "role unit slot %d: %s pad slot %d, unit %08x, %u swaps\n", e, st.role[e].enabled ? "bound to" : "(unbound)", st.role[e].pad, st.role[e].unit, st.role[e].swaps);
    unsigned g = gp();
    for (int s = 0; s < 2; s++) {
        unsigned pd = g ? g + 0x3C + 0x2CC * (unsigned)s : 0;
        o += snprintf(out + o, size - o, "pad slot %d: source %s, last record %04x lt %u rt %u L(%d,%d) R(%d,%d), seq %u ts %u, accepted %u stale %u timeouts %u age %u ms%s; game Pad[%d] kind %u held %08x\n", s,
                      kn[st.src[s].kind], st.src[s].last.buttons, st.src[s].last.lt, st.src[s].last.rt, st.src[s].last.lx, st.src[s].last.ly, st.src[s].last.rx, st.src[s].last.ry, st.src[s].seq,
                      st.src[s].ts, st.src[s].accepted, st.src[s].stale, st.src[s].timeouts, st.src[s].age_ms, st.src[s].script_playing ? ", script playing" : "", s, pd ? rd32(pd + 4) >> 24 & 0xFF : 0,
                      pd ? rd32(pd + 0x15C) : 0);
    }
    if (o > 0 && o < size)
        o += snprintf(out + o, size - o, "aim gate %s%s: sections %ld, allowed against the own human's value %ld, last per role %d / %d; the game's byte now: enabled %u aim allowed %u\n",
                      aimgate_on ? "on" : "OFF (stock)", can_aim ? "" : " (FUN_006AD740 not matched: inactive)", (long)ag_sections, (long)ag_allowed, ag_last[0], ag_last[1],
                      g ? *(volatile unsigned char *)(g + AG1_EN_OFF) : 0, g ? *(volatile unsigned char *)(g + AG1_FLAG_OFF) : 0);
    if (o > 0 && o < size)
        o += snprintf(out + o, size - o, "kbskip %d (state %d: 0 off, 1 wanted, 2 hooked, 3 unhooking): ", kbskip_req, capture_kbskip_state());
    if (o > 0 && o < size)
        capture_kbskip_text(out + o, size - o);
}

/* ---- console: cap <sub> ... ---- */
static int slot_arg(const char *s)
{
    if (!strcmp(s, "main") || !strcmp(s, "jill"))
        return 0;
    if (!strcmp(s, "partner") || !strcmp(s, "parker"))
        return 1;
    return s[0] >= '0' && s[0] <= '9' ? atoi(s) : -1;
}

void capture_cmd(const char *arg, char *out, int size)
{
    char sub[16] = "", a[200] = "", b[200] = "", c2[40] = "";
    sscanf(arg, "%15s %199s %199s %39s", sub, a, b, c2);
    if (!strcmp(sub, "bind")) {   /* bind <unit slot|main|partner> <pad slot> */
        int u = slot_arg(a), p = atoi(b);
        if (u < 0 || u > 1 || p < 0 || p > 1) {
            snprintf(out, size, "usage: cap bind <unit slot 0|1|main|partner> <pad slot 0|1>");
            return;
        }
        capture_bind(u, p);
        apply();
        snprintf(out, size, "character with slot field %d plays on pad slot %d (hooks %s)", u, p, hooks_on ? "on" : blocked ? "blocked" : "off");
    } else if (!strcmp(sub, "unbind")) {
        int u = a[0] && strcmp(a, "all") ? slot_arg(a) : -1;
        capture_unbind(u);
        apply();
        snprintf(out, size, "unbound %s (hooks %s)", u < 0 ? "all roles" : a, hooks_on ? "still on for the other role / own slot" : "off");
    } else if (!strcmp(sub, "own")) {   /* own <slot|off> [nocam] */
        if (!a[0] || !strcmp(a, "off")) {
            capture_set_own(-1);
            apply();
            snprintf(out, size, "own slot: game default");
        } else {
            capture_set_camera_follow(strcmp(b, "nocam") != 0);
            capture_set_own(atoi(a));
            apply();
            snprintf(out, size, "own slot %u (camera %s, hooks %s)", own_slot, camera_follow ? "follows" : "left alone", hooks_on ? "on" : blocked ? "blocked" : "off");
        }
    } else if (!strcmp(sub, "src")) {   /* src <pad slot> native|remote|script */
        int s = atoi(a);
        if (s < 0 || s > 1 || !(b[0])) {
            snprintf(out, size, "usage: cap src <pad slot 0|1> native|remote|script");
            return;
        }
        capture_set_source(s, !strcmp(b, "remote") ? CAP_REMOTE : !strcmp(b, "script") ? CAP_SCRIPT : CAP_NATIVE);
        snprintf(out, size, "pad slot %d source: %s", s, b);
    } else if (!strcmp(sub, "rec") || !strcmp(sub, "recseq")) {
        /* rec <slot> <hex buttons> <lt> <rt> <lx> <ly> <rx> <ry>   |   recseq <slot> <seq> <hex> <lt> ...: what the network layer does with capture_push_remote */
        int slot = 0, lt = 0, rt = 0, lx = 0, ly = 0, rx = 0, ry = 0;
        unsigned seq = 0;
        char bt[16] = "0";
        int ok;
        if (!strcmp(sub, "rec")) {
            ok = sscanf(arg + 3, "%d %15s %d %d %d %d %d %d", &slot, bt, &lt, &rt, &lx, &ly, &rx, &ry) >= 1;
            seq = slot >= 0 && slot < 2 ? src[slot].seq + 1 : 0;
        } else {
            ok = sscanf(arg + 6, "%d %u %15s %d %d %d %d %d %d", &slot, &seq, bt, &lt, &rt, &lx, &ly, &rx, &ry) >= 2;
        }
        r1_input_t r = {(uint16_t)strtoul(bt, NULL, 16), (uint8_t)lt, (uint8_t)rt, (int16_t)lx, (int16_t)ly, (int16_t)rx, (int16_t)ry};
        if (!ok || slot < 0 || slot > 1) {
            snprintf(out, size, "usage: cap rec <slot> <hex buttons> <lt> <rt> <lx> <ly> <rx> <ry> | cap recseq <slot> <seq> <hex> ...");
            return;
        }
        int acc = capture_push_remote(slot, &r, seq, GetTickCount());
        snprintf(out, size, "record seq %u for pad slot %d: buttons %04x lt %d rt %d L(%d,%d) R(%d,%d): %s%s", seq, slot, r.buttons, r.lt, r.rt, r.lx, r.ly, r.rx, r.ry, acc ? "accepted" : "DROPPED (stale)",
                 acc && src[slot].kind != CAP_REMOTE ? " (stored only: the source is not remote)" : "");
    } else if (!strcmp(sub, "latch")) {
        capture_set_latch(atoi(a));
        snprintf(out, size, "a newly pressed remote button / trigger stays pressed for at least %d ms", latch_ms);
    } else if (!strcmp(sub, "timeout")) {
        capture_set_remote_timeout(atoi(a));
        snprintf(out, size, "remote dead-man timeout %d ms (0 = off)", remote_timeout_ms);
    } else if (!strcmp(sub, "kbskip")) {
        /* kbskip 1|0 [1|0|both]: keep the raw data of a pad (default pad slot 1, the partner's) through the engine's keyboard-mode wipe (0x88CB10) without the puppet (lab: console keys turn
         * keyboard mode on); the keyboard still fills the current slot. `both` also keeps pad 0 = no keyboard input on pad 0 (the old whole skip; lab only). No argument: status */
        if (b[0]) {
            unsigned m = !strcmp(b, "both") ? 3u : !strcmp(b, "0") ? 1u : !strcmp(b, "1") ? 2u : 0u;
            if (!m) {
                snprintf(out, size, "usage: cap kbskip 1|0 [kept pad slot 1 (default) | 0 | both]");
                return;
            }
            capture_set_kbskip_pads(m);
        }
        if (a[0])
            capture_set_kbskip(atoi(a));
        int o = snprintf(out, size, "kbskip %d requested (state %d: 0 off, 1 wanted, 2 hooked, 3 unhooking); ", kbskip_req, capture_kbskip_state());
        if (o > 0 && o < size)
            capture_kbskip_text(out + o, size - o);
    } else if (!strcmp(sub, "padcurve")) {   /* padcurve 0|1: rel027t B3, the second human's real pad is built with the keyboard-mode word cleared (default 1; 0 = stock, lab A/B) */
        if (a[0]) padcurve_on = atoi(a) != 0;
        snprintf(out, size, "padcurve %s: %ld builds of pad slot 1 or the partner's pad with the keyboard mode cleared; second human on a real pad %d", padcurve_on ? "on" : "OFF (stock)", (long)padcurve_n, pad1_is_real_human());
    } else if (!strcmp(sub, "kbx")) {   /* kbx [0|1 | test 0|1]: rel027z, the keyboard routing of a kbpad exchange (default on; `test` forces the exchange state without one: LAB) */
        if (!strcmp(a, "test")) kbx_req = atoi(b) != 0;
        else if (!strcmp(a, "scheme")) kbx_scheme_fix = atoi(b) != 0;   /* rel028c: cap kbx scheme 0|1 (item C) */
        else if (a[0]) kbx_on = atoi(a) != 0;
        snprintf(out, size, "kbx %s: kbpad exchange routing %s now, hook passes with it %ld | after the keyboard fill: slot0 held %u (last %08x) analog %u (last %d,%d), slot1 held %u (last %08x) analog %u (last %d,%d), mouse delta frames %u, cur %u mode %u, mode fix %d (kept the keyboard mode %ld times)",
                 kbx_on ? "on" : "OFF (stock)", kbx_req ? "ACTIVE" : "idle", (long)kbx_n, kbxd_held[0], kbxd_last_held[0], kbxd_analog[0], kbxd_last_rx[0], kbxd_last_ry[0], kbxd_held[1], kbxd_last_held[1], kbxd_analog[1],
                 kbxd_last_rx[1], kbxd_last_ry[1], kbxd_mouse, kbxd_cur, kbxd_mode, (int)kbx_scheme_fix, (long)kbxd_modefix);
    } else if (!strcmp(sub, "elist")) {   /* elist [0|1]: rel036, the enemy-list guard (elist1.h): on = lists emptied before a unit is given back + a linked insert skipped; 0 = stock (lab A/B); the status lists the humans' lists */
        el1_mem m = {el_rd, NULL};
        size_t o;
        if (a[0]) el_on = atoi(a) != 0;
        o = (size_t)snprintf(out, size, "elist %s: lists emptied %ld (%ld nodes, refused %ld), inserts skipped %ld (last node %08x held by unit %08x) | hook %s |", el_on ? "on" : "OFF (stock)", (long)el_cleared, (long)el_cleared_nodes,
                             (long)el_refused, (long)el_skipped, el_last_skip_value, el_last_skip_holder, hk_eli.on ? "installed" : "NOT installed");
        for (unsigned sl = 0; sl < 4 && o + 100 < (size_t)size; sl++) {
            unsigned u = unit_by_slot(sl);
            if (u > 0x10000u)
                o += (size_t)snprintf(out + o, size - o, " slot %u unit %08x kind %u list %d;", sl, u, rd32(u + 0xE30u), el1_count(&m, u));
        }
    } else if (!strcmp(sub, "freeammo")) {   /* freeammo 0|1: rel027t B10, the human on a real pad does not keep the story's free-ammo flag (unit+0xF44 bit 5); 0 = stock (lab A/B) */
        if (a[0]) freeammo_fix = atoi(a) != 0;
        snprintf(out, size, "freeammo fix %s: flag cleared %ld times", freeammo_fix ? "on" : "OFF (stock)", (long)freeammo_n);
    } else if (!strcmp(sub, "aimgate")) {   /* aimgate 1|0: the second human's own "aim allowed" byte in his sections (aimgate1.h, default 1); 0 = stock (lab A/B) */
        if (a[0])
            aimgate_on = atoi(a) != 0;
        snprintf(out, size, "aim gate %s (%s); sections %ld, allowed against the own human's value %ld", aimgate_on ? "on" : "OFF (stock: the own human's value for everybody)",
                 can_aim ? "FUN_006AD740 matched" : "FUN_006AD740 not matched or hooks not installed yet", (long)ag_sections, (long)ag_allowed);
    } else if (!strcmp(sub, "thdiag")) {   /* thdiag 0|1|2: LAB, log the swapped phases of a captured human under the story's ThinkOff (2 = also without it; 120 lines at most, `thdiag N` again re-arms) */
        if (a[0]) thdiag_on = atoi(a), thdiag_n = 0;
        snprintf(out, size, "thdiag %s, lines %ld", thdiag_on ? "on" : "off", (long)thdiag_n);
    } else if (!strcmp(sub, "unlock")) {   /* unlock 0|1: the story's lock of the second human is lifted in the plain play view (default 1; 0 = stock, lab A/B) */
        if (a[0]) unlock_on = atoi(a) != 0;
        snprintf(out, size, "unlock %s: %ld unlocks, %ld refused (prologue %s)", unlock_on ? "on" : "OFF", (long)unlock_n, (long)unlock_refused, unlock_ok < 0 ? "not checked" : unlock_ok ? "verified" : "DIFFERS");
    } else if (!strcmp(sub, "hold")) {   /* hold 0|1: the story's hold of a captured human is released (default 1); 0 = lab A/B (the human stands where the story parks him) */
        if (a[0]) hold_on = atoi(a) != 0;
        snprintf(out, size, "hold release %s: requests %ld, refused %ld (request call %s)", hold_on ? "on" : "OFF", (long)hold_releases, (long)hold_refused, hold_req_ok < 0 ? "not checked" : hold_req_ok ? "verified" : "REFUSED");
    } else if (!strcmp(sub, "coll")) {   /* rel027p LAB: `cap coll` lists the collision shapes (unit+0xE84 object: array +0x2F8, count +0x304; per shape +0x120 / +0x124 = the story's PcsSetCollisionPrio values) of every captured human;
                                          * `cap coll set <slot> <v120> [v124]` writes them on that human's shapes (A/B for the NPC walk-through, owner finding C2) */
        int o = 0;
        char sl[16] = "", v1[24] = "", v2[24] = "";
        sscanf(arg, "coll %15s %23s %23s", sl, v1, v2);
        if (!strcmp(sl, "uset")) {   /* rel027y LAB: `cap coll uset <hexaddr> <v120> <v124>` writes the values on every shape of ANY unit (the NPC in the hand-out state: 1 8) */
            unsigned u = (unsigned)strtoul(v1, NULL, 16), co = u ? rd32(u + 0xE84) : 0, arr = co ? rd32(co + 0x2F8) : 0, cnt = co ? rd32(co + 0x304) : 0, n = 0;
            char w1[24] = "", w2[24] = "";
            sscanf(arg, "coll uset %*s %23s %23s", w1, w2);
            for (unsigned k = 0; arr && k < cnt && k < 16; k++) {
                unsigned sh = rd32(arr + 4 * k);
                if (!sh) continue;
                if (w1[0]) *(volatile unsigned *)(sh + 0x120) = (unsigned)strtol(w1, NULL, 0);
                if (w2[0]) *(volatile unsigned *)(sh + 0x124) = (unsigned)strtol(w2, NULL, 0);
                n++;
            }
            snprintf(out, size, "coll uset: %u shapes of unit %08x written (+0x120 %s, +0x124 %s)", n, u, w1[0] ? w1 : "-", w2[0] ? w2 : "-");
            return;
        }
        if (!strcmp(sl, "unit")) {   /* rel027y LAB: `cap coll unit <hexaddr>` lists the collision shapes of ANY unit (an NPC such as O'Brien) */
            unsigned u = (unsigned)strtoul(v1, NULL, 16), co = u ? rd32(u + 0xE84) : 0, arr = co ? rd32(co + 0x2F8) : 0, cnt = co ? rd32(co + 0x304) : 0;
            o += snprintf(out + o, (size_t)(size - o), "unit %08x collobj %08x shapes %u:", u, co, cnt);
            for (unsigned k = 0; arr && k < cnt && k < 12 && o < size - 120; k++) {
                unsigned sh = rd32(arr + 4 * k);
                o += snprintf(out + o, (size_t)(size - o), " [%u] %08x 120=%d 124=%d 11C=%08x 128=%08x;", k, sh, (int)rd32(sh + 0x120), (int)rd32(sh + 0x124), rd32(sh + 0x11C), rd32(sh + 0x128));
            }
            return;
        }
        if (!strcmp(sl, "set")) {
            sl[0] = v1[0] = v2[0] = 0;   /* (rel027y: the first sscanf above had put "set" / v1 / v2 of a different layout in them: v2 stayed stale and +0x124 was written by mistake in npc6) */
            sscanf(arg, "coll set %15s %23s %23s", sl, v1, v2);
            unsigned want = (unsigned)atoi(sl), n = 0;
            for (int i = 0; i < MAXCAP; i++) {
                if (!caps[i].active || rd32(caps[i].unit + 0xE2C) != want) continue;
                unsigned co = rd32(caps[i].unit + 0xE84), arr = co ? rd32(co + 0x2F8) : 0, cnt = co ? rd32(co + 0x304) : 0;
                for (unsigned k = 0; arr && k < cnt && k < 64; k++) {
                    unsigned sh = rd32(arr + 4 * k);
                    if (!sh) continue;
                    if (v1[0]) *(volatile unsigned *)(sh + 0x120) = (unsigned)strtol(v1, NULL, 0);
                    if (v2[0]) *(volatile unsigned *)(sh + 0x124) = (unsigned)strtol(v2, NULL, 0);
                    n++;
                }
            }
            snprintf(out, size, "coll set: %u shapes of slot %u written (+0x120 %s, +0x124 %s)", n, want, v1[0] ? v1 : "-", v2[0] ? v2 : "-");
            return;
        }
        for (int i = 0; i < MAXCAP; i++) {
            if (!caps[i].active) continue;
            unsigned u = caps[i].unit, co = rd32(u + 0xE84), arr = co ? rd32(co + 0x2F8) : 0, cnt = co ? rd32(co + 0x304) : 0;
            o += snprintf(out + o, (size_t)(size - o), "%sslot %u unit %08x kind %u collobj %08x shapes %u:", o ? "\n" : "", rd32(u + 0xE2C), u, rd32(u + 0xE30), co, cnt);
            for (unsigned k = 0; arr && k < cnt && k < 12 && o < size - 120; k++) {
                unsigned sh = rd32(arr + 4 * k);
                o += snprintf(out + o, (size_t)(size - o), " [%u] %08x 120=%d 124=%d 11C=%08x 128=%08x;", k, sh, (int)rd32(sh + 0x120), (int)rd32(sh + 0x124), rd32(sh + 0x11C), rd32(sh + 0x128));
            }
        }
        if (!o) snprintf(out, size, "coll: no captured human");
    } else if (!strcmp(sub, "collmirror")) {   /* rel027y: collmirror 0|1: the second human's collision values follow the first human's (default 1; 0 = stock, lab A/B) */
        if (a[0]) coll_mirror_on = atoi(a) != 0;
        snprintf(out, size, "collision mirror %s: %ld writes, %ld passes", coll_mirror_on ? "on" : "OFF", (long)coll_mirror_writes, (long)coll_mirror_frames);
    } else if (!strcmp(sub, "mtrace")) {   /* rel032 LAB: mtrace 0|1 */
        if (a[0]) mtrace_on = atoi(a) != 0, mtrace_n = 0;
        snprintf(out, size, "mtrace %s, lines %ld", mtrace_on ? "on" : "off", (long)mtrace_n);
    } else if (!strcmp(sub, "arrive")) {   /* rel031 A: arrive 0|1: the story's walk of a captured human counts as arrived (default 1; 0 = stock, lab A/B) */
        if (a[0]) arrive_on = atoi(a) != 0;
        snprintf(out, size, "story-walk arrival %s (hook %s): %ld answers (near %ld, time %ld)", arrive_on ? "on" : "OFF", hk_arr.on ? "in" : "not in", (long)arrive_n, (long)arrive_near_n, (long)arrive_time_n);
    } else if (!strcmp(sub, "keep")) {   /* keep 0|1: a setKind(!= 1) on a captured human is turned into 1 (default) / allowed (lab A/B) */
        if (a[0]) keep_capture = atoi(a) != 0;
        snprintf(out, size, "keep capture %d (setKind hook %s): setKind calls on slots 0/1 seen %ld, kept %ld, allowed %ld, field fixes %ld; last reset: unit %08x kind %d caller %08x at %lu (now %lu)",
                 keep_capture, hk_kind.on ? "in" : "not in", (long)kind_calls, (long)kind_kept, (long)kind_allowed, (long)field_fixes, kind_last_unit, kind_last_v, kind_last_caller,
                 (unsigned long)kind_last_tick, (unsigned long)GetTickCount());
    } else if (!strcmp(sub, "ia")) {   /* ia [obj|central|req] [0|1]: fix022, the second human operates the world's objects (interact1.h); no argument = the status */
        if (!strcmp(a, "packs")) {   /* LAB: the motion packs and the motions of a door (unit address in hex) */
            ia_list_packs(out, size, (unsigned)strtoul(b, NULL, 16));
            return;
        }
        if (!strcmp(a, "cmds")) {
            ia_list_cmds(out, size);
            return;
        }
        if (!strcmp(a, "ubind") && !strcmp(b, "off")) {
            ia_sw_ubind = 0;
            snprintf(out, (size_t)size, "ubind pass off");
            return;
        }
        if (!strcmp(a, "ubind") && !strcmp(b, "on")) {
            ia_sw_ubind = 1;
            snprintf(out, (size_t)size, "ubind pass on");
            return;
        }
        if (!strcmp(a, "ubind")) {   /* LAB: ubind <slot>: bind that unit's command now; ubind 0|1 without a slot value 2+ : the switch */
            int v = atoi(b);
            unsigned u = unit_by_slot((unsigned)v);
            snprintf(out, (size_t)size, "ubind slot %d unit %08x: %d (bound total %ld)", v, u, ia_unit_bind(u), (long)ia_n_ubind);
            return;
        }
        if (!strcmp(a, "ucmd")) {
            ia_ucmd(out, size, (unsigned)atoi(b));
            return;
        }
        if (!strcmp(a, "d2plist")) {
            d2p_list(out, size);
            return;
        }
        if (!strcmp(a, "objs")) {   /* LAB: the world objects / items with class, position, ownership and state */
            ia_list_objs(out, size, b);
            return;
        }
        if (!strcmp(a, "obj") && b[0])
            ia_sw_obj = atoi(b) != 0;
        else if (!strcmp(a, "own") && b[0])   /* LAB (fix026i): command ownership of the central update (0 = the old behaviour: every command reacts to the pad of the running context) */
            ia_sw_own = atoi(b) != 0;
        else if (!strcmp(a, "elev") && b[0])   /* LAB (rel032): the lift counts the second human as the partner (default 1; 0 = stock split behaviour) */
            ia_sw_elev = atoi(b) != 0;
        else if (!strcmp(a, "d2p") && b[0])   /* LAB (rel029a): two-person door assist (the second human joins / starts) on / off */
            ia_sw_d2p = atoi(b) != 0;
        else if (!strcmp(a, "mgrdiag") && b[0]) {   /* LAB (rel029a): `cap ia mgrdiag 1` = replay the action manager's player-list tests in the other human's context (first 12 passes) */
            ia_n_mgrdiag = 0;
            ia_mgrdiag = atoi(b) != 0;
        }
        else if (!strcmp(a, "sprprobe") && b[0]) {
            if (atoi(b))
                ia_probe_install();
        } else if (!strcmp(a, "spr") && b[0])   /* LAB (fix026i): the prompt-icon sprites in the owner's viewport only (0 = drawn in every viewport) */
            ia_sw_spr = atoi(b) != 0;
        else if (!strcmp(a, "zones")) {   /* LAB (fix026p): dump the zone-check actions seen (host.log "zones:" lines) */
            ia_zn_dump(b[0] ? atoi(b) : -1);
            snprintf(out, (size_t)size, "zones dumped to the log (%ld checks)", (long)ia_zn_n);
            return;
        } else if (!strcmp(a, "zmask") && b[0])   /* LAB (fix026p): class mask of the zone shapes widened by the other human's class during the check (0 = off) */
            ia_sw_zmask = atoi(b) != 0;
        else if (!strcmp(a, "ledge") && b[0])   /* rel027z: the 1-2 ledge zone is not widened for the second human (default 1; 0 = stock split behaviour) */
            ia_sw_ledge = atoi(b) != 0;
        else if (!strcmp(a, "uptr") && b[0])
            ia_diag_ptr = atoi(b) != 0;
        else if (!strcmp(a, "uown") && b[0])   /* LAB (rel027h): commands held by a human's unit belong to that human (0 = the old story / anchor rule only) */
            ia_sw_uown = atoi(b) != 0;
        else if (!strcmp(a, "zone") && b[0])   /* LAB (fix026i): the second human triggers the story prompts (0 = the engine's class rule) */
            ia_sw_zone = atoi(b) != 0;
        else if (!strcmp(a, "shared") && b[0])   /* LAB (0.3.0): an anchorless story prompt is shared while both humans stand in the story's zone (0 = the old zone-time rule) */
            ia_sw_shared = atoi(b) != 0;
        else if (!strcmp(a, "central") && b[0])
            ia_sw_central = atoi(b) != 0;
        else if (!strcmp(a, "owner") && b[0])   /* LAB: the owner-slot hooks (the other human's objects are owned by him) on / off (before = 0.2.1 + the object contexts) */
            ia_sw_owner = atoi(b) != 0;
        else if (!strcmp(a, "req") && b[0])
            ia_req = atoi(b) != 0, ia_view = ia_req ? 2u : 0u;   /* LAB: without the split screen's own request (view 2 = viewport 2) */
        else if (!strcmp(a, "diag") && b[0]) {   /* LAB: the timeline of the operated objects' state machines + the own-slot queries of the object code (log lines "interact-diag:") */
            ia_dg_n = 0;
            ia_diag = atoi(b) != 0;
            ia_diag_hooks(ia_diag);
        }
        ia_status(out, size);
        {
            size_t l = strlen(out);
            if (l + 100 < (size_t)size)
                snprintf(out + l, (size_t)size - l, "\nowner-slot hooks %s (switch %d): getter answers for scoped threads %ld, setter takes %ld; stall watchdog sent %ld door(s) back", hk_ogt.on && hk_ost.on ? "in" : "NOT in",
                         ia_sw_owner, (long)ia_n_own_get, (long)ia_n_own_set, (long)ia_n_stall);
        }
    } else if (!strcmp(sub, "raid")) {   /* raid 1|0: pretend a Raid scene (lab proof of the guard: it only REMOVES our hooks) */
        force_raid = atoi(a);
        apply();
        snprintf(out, size, "Raid guard test %s: hooks %s, blocked %d", force_raid ? "ON" : "off", hooks_on ? "on" : "off", blocked);
    } else if (!strcmp(sub, "trk")) {
        char tsub[16] = "", ta[200] = "", tb[200] = "";
        int n1 = 0, n2 = 0;
        sscanf(arg + 3, "%15s %199s %199s", tsub, ta, tb);
        n1 = atoi(ta), n2 = atoi(tb);
        if (!strcmp(tsub, "rec")) {   /* trk rec <slot> <xinput user> <sec> */
            int sec = 0;
            sscanf(arg + 3, "%*s %*s %*s %d", &sec);
            if (n1 < 0 || n1 > 1) {
                snprintf(out, size, "usage: cap trk rec <track slot 0|1> <xinput user> <sec>");
                return;
            }
            trk_buf(n1);
            tk[n1].user = n2, tk[n1].n = 0, tk[n1].idx = 0, tk[n1].last_ms = 0, tk[n1].t0 = GetTickCount(), tk[n1].stop_at = (DWORD)(sec > 0 ? sec : 10) * 1000, tk[n1].state = 1;
            snprintf(out, size, "recording the pad of XInput user %d into track %d for %d s", n2, n1, sec > 0 ? sec : 10);
        } else if (!strcmp(tsub, "play")) {   /* trk play <slot> [loop] */
            if (trk_play(n1, n2 != 0, out, size))
                snprintf(out, size, "playing track %d: %d samples (%u ms) as the source of pad slot %d%s", n1, tk[n1].n, tk[n1].a[tk[n1].n - 1].t_ms, n1, n2 ? ", looped" : "");
        } else if (!strcmp(tsub, "playall")) {   /* both tracks start in the same pass */
            int loop = atoi(ta), ok = 1;
            for (int s = 0; s < 2; s++)
                if (tk[s].n > 0)
                    ok &= trk_play(s, loop != 0, out, size);
            DWORD t0 = GetTickCount();
            for (int s = 0; s < 2; s++)
                if (tk[s].state == 2)
                    tk[s].t0 = t0;
            snprintf(out, size, "playing tracks: slot 0 %d samples, slot 1 %d samples%s", tk[0].n, tk[1].n, loop ? ", looped" : "");
            (void)ok;
        } else if (!strcmp(tsub, "stop")) {
            for (int s = 0; s < 2; s++)
                if (ta[0] == 0 || n1 == s) {
                    if (tk[s].state == 2) {
                        r1_input_t z;
                        memset(&z, 0, sizeof z);
                        src[s].last = z;
                        publish(s, &z);
                    }
                    tk[s].state = 0;
                }
            snprintf(out, size, "tracks stopped (held: %d / %d samples)", tk[0].n, tk[1].n);
        } else if (!strcmp(tsub, "save") || !strcmp(tsub, "load")) {   /* trk save|load <slot> <file> */
            FILE *f = n1 >= 0 && n1 < 2 ? fopen(tb, !strcmp(tsub, "save") ? "w" : "r") : NULL;
            if (!f) {
                snprintf(out, size, "cannot open '%s' (usage: cap trk %s <slot> <file>, no spaces in the file name)", tb, tsub);
                return;
            }
            trk_buf(n1);
            if (!strcmp(tsub, "save")) {
                for (int i = 0; i < tk[n1].n; i++)
                    fprintf(f, "%u %04x %u %u %d %d %d %d\n", tk[n1].a[i].t_ms, tk[n1].a[i].r.buttons, tk[n1].a[i].r.lt, tk[n1].a[i].r.rt, tk[n1].a[i].r.lx, tk[n1].a[i].r.ly, tk[n1].a[i].r.rx,
                            tk[n1].a[i].r.ry);
            } else {
                tk[n1].n = 0;
                unsigned t, bt2, lt, rt;
                int lx, ly, rx, ry;
                while (tk[n1].n < tk[n1].cap && fscanf(f, "%u %x %u %u %d %d %d %d", &t, &bt2, &lt, &rt, &lx, &ly, &rx, &ry) == 8) {
                    tk[n1].a[tk[n1].n].t_ms = t;
                    tk[n1].a[tk[n1].n].r = (r1_input_t){(uint16_t)bt2, (uint8_t)lt, (uint8_t)rt, (int16_t)lx, (int16_t)ly, (int16_t)rx, (int16_t)ry};
                    tk[n1].n++;
                }
            }
            fclose(f);
            snprintf(out, size, "%s %d samples %s %s (track %d)", !strcmp(tsub, "save") ? "saved" : "loaded", tk[n1].n, !strcmp(tsub, "save") ? "to" : "from", tb, n1);
        } else {
            snprintf(out, size, "tracks: slot 0 %d samples (%s), slot 1 %d samples (%s); usage: cap trk rec <slot> <user> <sec> | play <slot> [loop] | playall [loop] | stop [slot] | save|load <slot> <file>", tk[0].n,
                     tk[0].state == 1 ? "recording" : tk[0].state == 2 ? "playing" : "idle", tk[1].n, tk[1].state == 1 ? "recording" : tk[1].state == 2 ? "playing" : "idle");
        }
    } else {
        capture_status_text(out, size);
    }
}
