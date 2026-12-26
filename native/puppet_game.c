/*
 * puppet_game.c - the game side of the network puppet (B5): reads this PC's pad and character, sends CP_PAD and the Revelations 1 STATE, applies the partner's pad records through
 * capture_push_remote and corrects the puppet's position. The logic itself (order, loss, holds, correction thresholds) is puppet1.c and is tested offline; this file only holds the memory
 * access of build 13298487 (notes\net-puppet-re.md) and the console command `net pad`.
 *
 * ON by default since lobby-must (REV1_PUPPET=0 / `net pad off` switch it off); it acts only in a started network session, so split screen and everything else behave as before. All reads and writes happen on the game's
 * logic thread (lt.c frame callback), as the research demands (8 unit threads).
 *
 *   net pad on [solo]   start; solo = no session needed: the partner's records come from `net pad inject` (one-instance live checks)
 *   net pad off         stop and give the roles back
 *   net pad status      counters of the sender and the receiver
 *   net pad inject <hex buttons> <lt> <rt> <lx> <ly> <rx> <ry>   a packet from the partner (records the receiver as if the network had delivered it)
 *   net pad state <x> <y> <z> <yaw> [hex flags]   a STATE sample of the partner (position target of the correction)
 *   net pad hold <hex flags>   the partner's flags (2 pause, 8 ... see CP_SF_*), 0 = release
 *   net pad stall <ms>  drop incoming packets for ms (a link cut)
 *   net pad auto <ms> <hex buttons> <lt> <rt> <lx> <ly> <rx> <ry>   repeat that injection in EVERY frame pass for ms (60 Hz; the ssh console cannot); `auto 0` stops it
 *   net pad watch <ms>   log the puppet unit's position per pass (moves only + 1 in 30): tells an engine / script put-back from our own correction (`net pad status`: foreign moves)
 *   net pad set unlock 1   TEST ONLY (default 0): clear the "input prohibited" bit 20 of the puppet unit's +0xF3C every pass (updatePad zeroes all sticks of a unit with that bit)
 *   net pad set kbskip -1|0|1   keep the partner's pad (pad slot 1) through the engine's keyboard-mode wipe (FUN_0088CB10: with sGamePad+0x874 set it zeroes the raw data of BOTH pads every frame and
 *                               refills the current slot from the keyboard); the keyboard keeps working for this PC's own slot (menus, pause). -1 automatic = whenever the roles are bound,
 *                               solo and network (default), 0 never, 1 always (the first version skipped the whole function and was solo-only: it took the keyboard away)
 *   net pad kbreset   leave keyboard mode now (+0x874/+0x878 = 0, PadData kind 6 -> the previous kind); keyboard / mouse activity sets it again
 *   net pad rearm   pad slot 1 is given back to the game for 2.5 s and then remote again: the game releases and re-assigns Pad[1] (the old "pad 1 off / pad 1 0" re-arm)
 *   net pad set keep0 -1|0|1   keep the game's XInput user 0 connected (neutral synthetic pad) while the puppet runs: -1 automatic = solo, or no gamepad on user 0 at the bind (a keyboard player;
 *                               lobby-must default), 0 never, 1 always; applies at the next bind
 *   net pad set keepalive|eps|redundancy|soft|hard|jump|neutral <n>   |   net pad set ignorepause 1   (TEST ONLY, default 0: this PC's own pause / menu / message-box flag no longer holds the puppet)
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <xinput.h>

#include "capture.h"
#include "downed1.h"
#include "net1.h"
#include "puppet1.h"
#include "split.h"   /* rel037: split_scene_now */
#include "r1.h"
#include "solo1.h"
#include "grab1.h"   /* ep1-solo E11: the own human held by an enemy */
#include "world1_game.h"   /* ep1-solo: solo1_cam_gameplay, solo1_unit_off */

#define TC __attribute__((thiscall))

#define CAMROOT_PTR 0x11E00B8u
/* rel028c: this was 0x11E0184 = sUnit (the unit manager), NOT sIDCockpit: gui_running() read the unit manager's group table as if it were the cockpit managers (that is the "stuck source" of the
 * 2026-11-06 notes) and never saw a pause / item menu / game over, so the partner's puppet of a menu's owner went on obeying his pad (menu cursor sticks). sIDCockpit = [0x1169120] (split.c, give1.c). */
#define COCKPIT_PTR 0x1169120u
#define FN_REFRESH 0x6BEF50u   /* FUN_006BEF50(unit, mode, 1): unit refresh after a move (probe.c `tp`) */

static unsigned rd32(unsigned a)
{
    unsigned v = 0;
    r1_safe_read((void *)(size_t)a, &v, 4);
    return v;
}
static unsigned rd8(unsigned a)
{
    unsigned char v = 0;
    r1_safe_read((void *)(size_t)a, &v, 1);
    return v;
}
static float rdf(unsigned a)
{
    float v = 0;
    r1_safe_read((void *)(size_t)a, &v, 4);
    return v;
}
static int wr(unsigned a, const void *p, unsigned n)
{
    SIZE_T got = 0;
    return WriteProcessMemory(GetCurrentProcess(), (void *)(size_t)a, p, n, &got) && got == n;
}
static int wr8(unsigned a, unsigned v)
{
    unsigned char c = (unsigned char)v;
    return wr(a, &c, 1);
}
static int wrf(unsigned a, float v) { return wr(a, &v, 4); }
static int wr32(unsigned a, unsigned v) { return wr(a, &v, 4); }

static int is_player_class(unsigned unit)
{
    char cn[96];
    return unit > 0x10000 && classes_object_name(unit, cn, sizeof cn) && !strncmp(cn, "uPl<", 4);
}

static unsigned unit_by_slot(unsigned slot)
{
    unsigned sp = rd32(R1_SPLAYER_PTR);
    if (!sp) return 0;
    unsigned head = rd32(sp + 0x30), endp = rd32(sp + 0x34);
    for (int guard = 0; head && head != endp && guard < 40; guard++, head = rd32(head + 8)) {
        unsigned unit = rd32(head + 0x10);
        if (unit && rd32(unit + 0xE2C) == slot && is_player_class(unit)) return unit;
    }
    return 0;
}

/* rel028c LAB: one line about a human unit for the network sync proof (`net pad snap`, `net pad trace`): heading, aim words, barrel of the current weapon, upper / lower state, motion layers */
#define PT_LOWER_TABLE 0x1137498u
static void trace_unit(char *o, size_t cap, unsigned u)
{
    char up[64] = "-", lo[48] = "-", wc[40] = "-";
    unsigned st = rd32(u + 0xF80), mgr = rd32(u + 0xE80), idx = mgr ? rd32(mgr + 0x3C) : 0xFFFFu;
    if (st) classes_object_name(st, up, sizeof up);
    if (idx < 64) {
        unsigned d = rd32(PT_LOWER_TABLE + idx * 4u), n = d ? rd32(d + 4) : 0;
        char s[32] = "";
        if (n && r1_safe_read((void *)(size_t)n, s, sizeof s - 1) && s[0]) s[sizeof s - 1] = 0, snprintf(lo, sizeof lo, "%u:%s", idx, s);
        else snprintf(lo, sizeof lo, "%u", idx);
    }
    unsigned pack = rd32(u + 0xFE8), cur = pack ? rd32(pack + 0xD4) : 0xF, wp = pack && cur < 12 ? rd32(pack + 4 + 4 * cur) : 0;
    float bx = 0, by = 0, bz = 0;
    if (wp) {
        classes_object_name(wp, wc, sizeof wc);
        bx = rdf(wp + 0xC0), by = rdf(wp + 0xC4), bz = rdf(wp + 0xC8);
    }
    float q1 = rdf(u + 0x54), q3 = rdf(u + 0x5C);
    snprintf(o, cap, "slot %u pos (%.0f,%.0f,%.0f) head %.1f qyaw %.1f aim %u run %u stick (%.2f,%.2f) rot (%.2f,%.2f) aimpt (%.2f,%.2f) F3C %08x F44 %08x F04 %u mode %u | upper %s lower %s | layers %04x/%.0f %04x/%.0f %04x/%.0f | wpn %s barrel (%.2f,%.2f,%.2f) yaw %.1f pitch %.1f",
             rd32(u + 0xE2C), rdf(u + 0x40), rdf(u + 0x44), rdf(u + 0x48), (double)(rdf(u + 0x1180) * 57.29578f), (double)(2.0f * atan2f(q1, q3) * 57.29578f), rd8(u + 0x1151), rd8(u + 0x1150),
             rdf(u + 0x1138), rdf(u + 0x113C), rdf(u + 0x1140), rdf(u + 0x1144), rdf(u + 0x1148), rdf(u + 0x114C), rd32(u + 0xF3C), rd32(u + 0xF44), rd32(u + 0xF04), rd32(u + 0xF08), up, lo,
             rd32(u + 0x2D0 + 4) & 0xFFFFu, rdf(u + 0x2D0 + 0x4C), rd32(u + 0x2D0 + 0x140 + 4) & 0xFFFFu, rdf(u + 0x2D0 + 0x140 + 0x4C), rd32(u + 0x2D0 + 0x280 + 4) & 0xFFFFu, rdf(u + 0x2D0 + 0x280 + 0x4C),
             wc, bx, by, bz, (double)(atan2f(bx, bz) * 57.29578f), (double)(asinf(by > 1 ? 1 : by < -1 ? -1 : by) * 57.29578f));
}
static uint32_t g_trace_until;
static char g_trace_sig[2][160];
/* 0.3.0 LAB `net pad aimlog <ms>`: every 100 ms one line with both humans' vertical aim numbers (processed right stick Y, aim point Y, the current weapon's barrel pitch in degrees, the aim pose's layer 1 frame) */
static uint32_t g_aimlog_until, g_aimlog_last;
static void aim_numbers(unsigned u, float *roty, float *apy, float *pitch, float *l1f, unsigned *aim)
{
    unsigned pack = rd32(u + 0xFE8), cur = pack ? rd32(pack + 0xD4) : 0xF, wp = pack && cur < 12 ? rd32(pack + 4 + 4 * cur) : 0;
    float by = wp ? rdf(wp + 0xC4) : 0.0f;
    *roty = rdf(u + 0x1144), *apy = rdf(u + 0x114C), *pitch = by > -1.0f && by < 1.0f ? asinf(by) * 57.29578f : 0.0f, *l1f = rdf(u + 0x2D0 + 0x140 + 0x4C), *aim = rd8(u + 0x1151);
}
static void aimlog_pass(unsigned own, unsigned pup, DWORD now)
{
    if ((int32_t)(g_aimlog_until - now) <= 0 || (int32_t)(now - g_aimlog_last) < 100) return;
    g_aimlog_last = now;
    float a[4], b[4];
    unsigned aa = 0, ba = 0;
    memset(a, 0, sizeof a), memset(b, 0, sizeof b);
    if (own) aim_numbers(own, &a[0], &a[1], &a[2], &a[3], &aa);
    if (pup) aim_numbers(pup, &b[0], &b[1], &b[2], &b[3], &ba);
    r1_log("aimlog OWN aim %u rotY %.3f aimptY %.3f pitch %.1f L1 %.1f | PUP aim %u rotY %.3f aimptY %.3f pitch %.1f L1 %.1f", aa, (double)a[0], (double)a[1], (double)a[2], (double)a[3], ba, (double)b[0], (double)b[1], (double)b[2], (double)b[3]);
}
static void trace_pass(unsigned own, unsigned pup, DWORD now)
{
    aimlog_pass(own, pup, now);
    if ((int32_t)(g_trace_until - now) <= 0) return;
    unsigned us[2] = {own, pup};
    for (int k = 0; k < 2; k++) {
        if (!us[k]) continue;
        char sig[160], line[900];
        unsigned st = rd32(us[k] + 0xF80), mgr = rd32(us[k] + 0xE80);
        snprintf(sig, sizeof sig, "%08x %u %04x %04x %04x %u", st ? rd32(st) : 0, mgr ? rd32(mgr + 0x3C) : 0, rd32(us[k] + 0x2D4) & 0xFFFFu, rd32(us[k] + 0x2D0 + 0x144) & 0xFFFFu, rd32(us[k] + 0x2D0 + 0x284) & 0xFFFFu, rd8(us[k] + 0x1151));
        if (!strcmp(sig, g_trace_sig[k])) continue;
        snprintf(g_trace_sig[k], sizeof g_trace_sig[k], "%s", sig);
        trace_unit(line, sizeof line, us[k]);
        r1_log("ptrace %s %s", k ? "PUP" : "OWN", line);
    }
}

/* ---- state of the module ---- */
static volatile int g_on, g_solo;
static int g_roles_bound, g_bound_role = -1;
static p1_tx g_tx;
static p1_rx g_rx;
static p1_tx_cfg g_txc;
static p1_rx_cfg g_rxc;
static p1_corr_cfg g_cc;
static int g_inited;
static volatile int g_kbskip = -1;                 /* keep the partner's pad through the engine's keyboard-mode wipe while the roles are bound: -1 = automatic (= on, solo and network), 0 never, 1 always */
static volatile int g_unlock;                      /* TEST ONLY (net pad set unlock 1): clear the "input prohibited" bit of the puppet unit (+0xF3C bit 20) every pass */
static uint32_t g_unlock_n;
/* watch / foreign move detection (live: Parker walks a few units and is put back to the start point exactly, while our counters say tp 0: the engine or the opening scene does it) */
static int g_tp_this_pass;                         /* our own teleport ran in this pass */
static int g_pos_have;
static float g_pos_prev[3];
static uint32_t g_foreign_n, g_foreign_frame, g_foreign_ms;
static float g_foreign_from[3], g_foreign_to[3], g_foreign_d;
static uint32_t g_watch_until, g_watch_pass, g_watch_start;
static unsigned g_watch_unit_seen;
static volatile int g_keep0 = -1;                  /* keep the game's XInput user 0 connected (a neutral synthetic pad) while the puppet runs: -1 = automatic (solo only), 0 = never, 1 = always */
static int g_keep0_on;                             /* the neutral pad of user 0 is ours right now */
static uint32_t g_rearm_until;                     /* `net pad rearm`: pad slot 1 is given back to the game (native) until this tick, then remote again: the game assigns a new Pad[1] */
static int g_rearm_on;
static volatile unsigned g_scene_flags;             /* flags of this PC in the last pass (puppet_scene_now) */
static volatile DWORD g_scene_tick;
static int g_pup_off_seen;                         /* ep1-solo: the puppet was switched off by the story in the last pass */
static volatile int g_ignorepause;                 /* TEST ONLY: this PC's own gui flag does not hold the puppet */
static uint32_t g_auto_until;                      /* `net pad auto`: inject every pass until this tick */
static cp_pad_rec g_auto_rec;
static volatile int g_auto_on;
static uint32_t g_auto_count;
static void inject_flags_and_rec(const cp_pad_rec *rec);
static unsigned g_epoch_seen = 0xFFFFFFFFu;
static unsigned g_sink_pad = 1;
static uint16_t g_inject_seq;
static uint16_t g_inject_flags, g_inject_state_flags;
static uint32_t g_stall_until;
static float g_prev_pos[3];
static int g_have_prev;
static uint32_t g_frames, g_state_sent;
static p1_corr_result g_last_corr;
static uint32_t g_last_log;
static char g_last_tp[120];
static uint32_t g_glide_passes, g_glide_blocked;   /* rel037: the smooth correction (shifts applied / skipped because they pushed into this PC's own human) */
static uint32_t g_glide_state;                     /* rel037: shifts left out because the puppet's own state machine moves or holds him */
static float g_glide_dist;
static int g_glide_mode = 1;   /* 0 = plain position write, 1 = + the move object's teleport byte */
static p1_trail g_trail;       /* rel037: the puppet's recent positions (time = the session clock) */
static uint32_t g_trail_now;
static unsigned g_trail_unit;

/* ---- rel037 LAB meter (`net pad meter <file>` / `net pad meter off`): one CSV row per logic pass - this PC's own human, the partner's puppet, the partner's state sample as the
 * correction sees it, the newest raw sample, the receive counters, the correction counters and the clock offset of the heartbeats. The rows of both PCs are joined offline (lab tool):
 * true positions at matched times, visible delay, divergence. Off unless asked for. */
static FILE *g_meter;
static char g_meter_path[260];
static volatile int g_meter_req;   /* 1 open g_meter_path, 2 close; served on the logic thread */
static uint32_t g_meter_rows, g_meter_flush;
static void meter_serve(void)
{
    if (!g_meter_req) return;
    int req = g_meter_req;
    g_meter_req = 0;
    if (g_meter) fclose(g_meter), g_meter = NULL;
    if (req == 1) {
        g_meter = fopen(g_meter_path, "w");
        g_meter_rows = 0;
        if (g_meter) fputs("ms,role,ox,oy,oz,oyaw,olx,oly,orx,px,py,pz,pyaw,res,tx,ty,tz,rt,nt,nrx,off,clk_off,clk_rtt,st_rx,st_dup,st_old,st_gap,pad_rx,pad_lost,pad_late,link,mode,tp,tp_hard,tp_soft,tp_jump,tp_resume,tp_flag,soft,nudges,nudge_dist,hold\n", g_meter);
        r1_log("puppet: meter %s -> %s", g_meter ? "on" : "FAILED to open", g_meter_path);
    } else
        r1_log("puppet: meter off (%u rows)", g_meter_rows);
}

static void ensure_init(void)
{
    if (g_inited) return;
    p1_tx_defaults(&g_txc);
    p1_rx_defaults(&g_rxc);
    p1_corr_defaults(&g_cc);
    g_inited = 1;
}

static int sink_push(void *u, const cp_pad_rec *rec, uint32_t seq, uint32_t ts)
{
    (void)u;
    return capture_push_remote((int)g_sink_pad, (const r1_input_t *)rec, seq, ts);
}

/* fix024 (report #1, variant A: keyboard / mouse players over the network) ------------------------------------------------------------------------------------
 * A camera manager's yaw: atan2(forward x, forward z) of eye (+0x90) -> target (+0xB0) (the frame the human's stick is read against). */
static int cam_yaw_of(unsigned mgr, float *yaw)
{
    if (!mgr) return 0;
    float fx = rdf(mgr + 0xB0) - rdf(mgr + 0x90), fz = rdf(mgr + 0xB8) - rdf(mgr + 0x98);
    if (fx * fx + fz * fz < 1.0f) return 0;
    *yaw = atan2f(fx, fz);
    return 1;
}
/* the receiver: the camera manager the puppet's stick is read against: the one that follows it (+0x74 = its target unit), else the manager of its unit slot
 * (f24kbm1 2026-11-20: in a network game no manager targets the puppet: 3531 of 3531 world records found none; manager 1 is the second slot's and is not
 * updated there, so its pose is the one its stick is read against); none = no world move this pass */
static unsigned g_pup_for_cam;
static int g_pup_slot = 1, g_cam_force = -1;
static uint32_t g_cam_found, g_cam_slot, g_cam_missing, g_frame_learn;
/* f24kbm2 (2026-11-20): with manager 0 / 1 / automatic the puppet walked 132-180 deg off the guest's way; the five legs fit ONE fixed world frame (mean error
 * 13 deg) that is neither manager's yaw. So the frame is learned from the puppet's own walk (p1_frame_update, every pass it walked along a command);
 * the first camera found only seeds it. g_frame_mode 1 = learned (default), 0 = the camera as found (LAB `net pad set frame 0`). */
/* rel028c: the real frame of a human's stick is HIS OWN HEADING (live: guest heading 126 deg, stick forward moved him along (sin, cos) of 126 deg; the copy of a pad sender walked the same
 * way after the same turn). The learned fixed frame of fix024 only held while nothing turned the puppet (the lab mouse never turned the guest), so frame mode 2 (default) = the puppet's
 * own heading, the learned frame (1) and the camera as found (0) stay for A / B. */
static int g_frame_mode = 2, g_frame_have;
static float g_frame_est;
static int g_face_loop = 1;   /* LAB `net pad set faceloop 0|1`: the heading loop toward the sender's facing yaw (world-frame / keyboard-mouse senders) */
static uint32_t g_face_turns, g_face_passes, g_face_snaps;
static float g_face_err;
static int unit_qyaw(unsigned unit, float *deg)   /* the unit quaternion's yaw in degrees (+0x50: x y z w; 2 * atan2(y, w)); 0 = the quaternion is not a plain yaw */
{
    if (!unit) return 0;
    float q1 = rdf(unit + 0x54), q3 = rdf(unit + 0x5C), n = q1 * q1 + q3 * q3;
    if (!(n > 0.64f && n < 1.36f)) return 0;
    *deg = 2.0f * atan2f(q1, q3) * 57.29578f;
    if (*deg > 180.0f) *deg -= 360.0f;
    if (*deg < -180.0f) *deg += 360.0f;
    return 1;
}
static int cam_lookup(float *yaw);
static int sink_cam_yaw(void *u, float *yaw)
{
    (void)u;
    if (g_frame_mode == 2) {
        float d;
        if (unit_qyaw(g_pup_for_cam, &d)) { *yaw = d * 0.01745329252f; return 1; }
    }
    if (g_frame_mode && g_frame_have) { *yaw = g_frame_est; return 1; }
    if (!cam_lookup(yaw)) return 0;
    if (g_frame_mode) g_frame_est = *yaw, g_frame_have = 1;
    return 1;
}
static int cam_lookup(float *yaw)
{
    unsigned root = rd32(CAMROOT_PTR);
    if (root && g_cam_force >= 0) {
        unsigned mgr = rd32(root + 0xCE0 + 4u * (unsigned)g_cam_force);
        if (mgr && cam_yaw_of(mgr, yaw)) { g_cam_slot++; return 1; }
    }
    if (root && g_pup_for_cam && g_cam_force < 0) {
        for (int k = 0; k < 2; k++) {
            unsigned mgr = rd32(root + 0xCE0 + 4u * (unsigned)k);
            if (mgr && rd32(mgr + 0x74) == g_pup_for_cam && cam_yaw_of(mgr, yaw)) { g_cam_found++; return 1; }
        }
        if (g_pup_slot == 0 || g_pup_slot == 1) {
            unsigned mgr = rd32(root + 0xCE0 + 4u * (unsigned)g_pup_slot);
            if (mgr && cam_yaw_of(mgr, yaw)) { g_cam_slot++; return 1; }
        }
    }
    g_cam_missing++;
    return 0;
}
/* the sender: a keyboard / mouse player (the engine's keyboard mode, sGamePad +0x874) sends what his human DOES: the world move (the position change of the pass,
 * full length while it moves), aim (+0x1151), the shot pulse (+0x1590 bit 0, held 150 ms so that one numbered record carries it), run (+0x1150 -> left stick click). */
static uint32_t g_cp_reload, g_cp_knife, g_cp_wchg, g_cp_sub;   /* the copy's own state starts (receiver side) */
static uint32_t g_kb_ry;   /* 0.3.0: records that carried the sender's vertical aim */
static uint32_t g_kb_records, g_kb_shots, g_kb_reload, g_kb_knife, g_kb_wchg, g_kb_sub, g_kb_face, g_kb_gen;
static int g_kb_actions = 1, g_kb_facing = 0;   /* LAB `net pad set kbact|kbface 0|1`: the action pulses / the aim facing vector (mouse look; OFF by default: unproven, and R1 failed twice with it on) of a keyboard / mouse sender */
/* fix024 (owner: the partner's copy must PLAY the keyboard / mouse player's motions): the sender's upper-body state tells what he does. The classes are the stock Upper:: states
 * (vtables, vtables-rev1.txt); the copy's own state machine runs from the record's buttons exactly as for a gamepad sender, so a PULSE of the matching button starts the same state
 * there: reload = X (0x4000), the knife = RT without LT (scheme 0 melee, engine-map 8d), weapon change = D-pad left (two guns toggle), the sub weapon = RB.
 * The records are optional extras of the same CP_PAD records (buttons / lt / rt fields): a 0.2.3 peer reads them as the pad buttons they are. */
#define UPPER_VT_CHANGEWEAPON 0x1064F84u
#define UPPER_VT_RELOAD       0x1064FB4u
#define UPPER_VT_KNIFE        0x1064FE4u
#define UPPER_VT_SUBATTACK    0x1065014u
enum { KA_RELOAD, KA_KNIFE, KA_WCHG, KA_SUB, KA_N };
static int kbm_record(unsigned own, uint32_t now, cp_pad_rec *out)
{
    static float prev[3];
    static unsigned prev_unit, prev_vt;
    static uint32_t shot_until, act_until[KA_N];
    unsigned gpad = rd32(R1_GAMEPAD_PTR);
    if (!gpad || !rd32(gpad + 0x874) || !own) { prev_unit = 0; prev_vt = 0; return 0; }
    float cur[3] = {rdf(own + 0x40), rdf(own + 0x44), rdf(own + 0x48)};
    int moving = 0;
    memset(out, 0, sizeof *out);
    if (prev_unit == own) {
        float dx = cur[0] - prev[0], dz = cur[2] - prev[2], d = sqrtf(dx * dx + dz * dz);
        if (d > 0.3f && d < 60.0f) out->lx = (int16_t)lrintf(dx / d * 32767.0f), out->ly = (int16_t)lrintf(dz / d * 32767.0f), moving = 1;   /* (a jump of 60+ units is a teleport, not a walk) */
    }
    memcpy(prev, cur, sizeof cur), prev_unit = own;
    int aim = rd8(own + 0x1151) != 0;
    if (aim) {
        out->lt = 255;
        /* 0.3.0 (owner: the partner's vertical aim): his human's processed right stick Y (unit +0x1144: the mouse's Y included, after the engine's own dead zone and curve) goes as ry; the
         * puppet's own pad path turns it back into the same value and pitches the aim pose (a gamepad sender's replay always did) */
        float ry = rdf(own + 0x1144);
        if (isfinite(ry)) out->ry = p1_ry_from_rot(ry), g_kb_ry += out->ry != 0;
    }
    {   /* rel028c (A2): a keyboard / mouse player scanning with the Genesis is in GenesisAimState; the copy of a pad sender gets there with LB (scheme 0) and showed plain AimState here */
        unsigned gst = rd32(own + 0xF80);
        char gcn[64];
        if (gst && classes_object_name(gst, gcn, sizeof gcn) && strstr(gcn, "GenesisAimState")) {
            out->buttons |= XINPUT_GAMEPAD_LEFT_SHOULDER;
            out->lt = 255;
            g_kb_gen++;
        }
    }
    if (aim && !moving && g_kb_facing) {   /* mouse look: the human turns on the spot while aiming; the aim state turns the copy toward its stick (half deflection) */
        float yaw = rdf(own + 0x1180);
        out->lx = (int16_t)lrintf(sinf(yaw) * 20000.0f), out->ly = (int16_t)lrintf(cosf(yaw) * 20000.0f);
        g_kb_face++;
    }
    if (rd32(own + 0x1590) & 1u) {
        if ((int32_t)(shot_until - now) <= 0) g_kb_shots++;
        shot_until = now + 150u;
    }
    if ((int32_t)(shot_until - now) > 0) out->rt = 255;
    if (rd8(own + 0x1150)) out->buttons |= XINPUT_GAMEPAD_LEFT_THUMB;
    if (g_kb_actions) {
        unsigned st = rd32(own + 0xF80), vt = st ? rd32(st) : 0;
        if (vt != prev_vt) {   /* a rising edge of the sender's state: one 150 ms pulse of the matching button */
            if (vt == UPPER_VT_RELOAD) act_until[KA_RELOAD] = now + 150u, g_kb_reload++;
            else if (vt == UPPER_VT_KNIFE) act_until[KA_KNIFE] = now + 150u, g_kb_knife++;
            else if (vt == UPPER_VT_CHANGEWEAPON) act_until[KA_WCHG] = now + 150u, g_kb_wchg++;
            else if (vt == UPPER_VT_SUBATTACK) act_until[KA_SUB] = now + 150u, g_kb_sub++;
            prev_vt = vt;
        }
        if ((int32_t)(act_until[KA_RELOAD] - now) > 0) out->buttons |= XINPUT_GAMEPAD_X;
        if ((int32_t)(act_until[KA_WCHG] - now) > 0) out->buttons |= XINPUT_GAMEPAD_DPAD_LEFT;
        if ((int32_t)(act_until[KA_SUB] - now) > 0) out->buttons |= XINPUT_GAMEPAD_RIGHT_SHOULDER;
        if ((int32_t)(act_until[KA_KNIFE] - now) > 0) out->lt = 0, out->rt = 255;   /* melee = RT while LT is NOT held */
    }
    g_kb_records++;
    return 1;
}

static int unit_get(void *u, float pos[3], float *yaw)
{
    unsigned unit = unit_by_slot((unsigned)(size_t)u);
    if (!unit) return 0;
    pos[0] = rdf(unit + 0x40), pos[1] = rdf(unit + 0x44), pos[2] = rdf(unit + 0x48), *yaw = rdf(unit + 0x1180);
    return 1;
}

/* the console `tp` of probe.c (LIVE stage 6c): the move object's teleport byte, the position, +0x4C = 0, the refresh call, all in this one logic-thread pass; plus the heading */
static int unit_tp(void *u, const float pos[3], float yaw)
{
    unsigned unit = unit_by_slot((unsigned)(size_t)u), mo = unit ? rd32(unit + 0xE88) : 0;
    if (!unit || !mo) return 0;
    wr8(mo + 0x2B4, 1);
    wrf(unit + 0x40, pos[0]), wrf(unit + 0x44, pos[1]), wrf(unit + 0x48, pos[2]);
    wr32(unit + 0x4C, 0);
    ((unsigned(TC *)(unsigned, unsigned, unsigned))FN_REFRESH)(unit, rd32(unit + 0xF08), 1);
    wrf(unit + 0x1180, yaw);
    p1_trail_reset(&g_trail);   /* rel037: the history ends here */
    g_tp_this_pass = 1;
    snprintf(g_last_tp, sizeof g_last_tp, "unit %08x to (%.1f, %.1f, %.1f) yaw %.2f at %lu", unit, pos[0], pos[1], pos[2], yaw, (unsigned long)GetTickCount());
    r1_log("puppet: teleport %s", g_last_tp);
    return 1;
}

static int unit_past(void *u, int ms_ago, float xz[2])
{
    (void)u;
    return p1_trail_at(&g_trail, g_trail_now - (uint32_t)ms_ago, xz);
}

/* rel037: one small shift of the puppet toward the sender's sample (at most a few units a pass). The move object's teleport byte makes the engine accept the position (live rel036: a plain write
 * was pulled back). A shift that would bring the puppet closer than 60 units to this PC's own human is left out: the two capsules must not push each other. */
static void unit_nudge(void *u, float dx, float dz)
{
    unsigned slot = (unsigned)(size_t)u, unit = unit_by_slot(slot), own = unit_by_slot(1u - slot);
    if (!unit) return;
    /* only a standing or walking puppet is shifted (lower state 2..6: the waits, MoveState, AboutFaceState; the manager is unit+0xE80, the index at +0x3C). In every other state (a ladder or a climb,
     * a dodge, a hit reaction, get up, a pickup, the mirror's hold) or in an enemy's grip (+0xE34) the engine moves or holds him, and he is left to the stock correction, as before 0.3.7 */
    unsigned mg = rd32(unit + 0xE80);
    int ix = mg ? (int)rd32(mg + 0x3C) : -1;
    if (ix < 2 || ix > 6 || rd32(unit + 0xE34)) {
        g_glide_state++;
        return;
    }
    float x = rdf(unit + 0x40), z = rdf(unit + 0x48), nx = x + dx, nz = z + dz;
    if (own) {
        float ox = rdf(own + 0x40), oz = rdf(own + 0x48), d0 = sqrtf((x - ox) * (x - ox) + (z - oz) * (z - oz)), d1 = sqrtf((nx - ox) * (nx - ox) + (nz - oz) * (nz - oz));
        if (d1 < 60.0f && d1 < d0 && fabsf(rdf(own + 0x44) - rdf(unit + 0x44)) < 100.0f) {
            g_glide_blocked++;
            return;
        }
    }
    wrf(unit + 0x40, nx), wrf(unit + 0x48, nz);
    if (g_glide_mode) {
        unsigned mo = rd32(unit + 0xE88);
        if (mo) wr8(mo + 0x2B4, 1);
    }
    p1_trail_shift(&g_trail, dx, dz);
    g_glide_passes++, g_glide_dist += sqrtf(dx * dx + dz * dz);
}

/* a full-screen GUI that the engine draws in every viewport (same test as split.c): 1 = pause / game over, 2 = item / map menu */
static int g_gui_src;   /* what made gui_running() answer last: 0 none, 2 / 3 = cockpit manager k (game over / pause), 100 = the item / map menu manager */
static unsigned g_gui_flags;
static unsigned g_gui_stuck;   /* bit i: source i has its running bits set and has never been seen clear (live N100: the game over manager of the new-game opening reads 000f4c02 all the time): ignored */

/* The stock test (same as split.c): a full-screen GUI manager RUNS when its unit flags have all the bits of a mask (0xC00 for the game over / pause managers 2 and 3, 0x4800 for the item menu
 * manager); at rest they are clear (pause 0x60B2 -> 0x6CB2 when it opens). Live (N100, new game, ~60 s after the start) the manager 2 reads 000f4c02 during completely free play, so the bare
 * bit test is a false positive there. A source therefore counts as running only after it was SEEN with the bits clear (armed) and then set: a real pause / game over / item menu is always a
 * rising edge after a clear state. A pointer change (new level, units recreated) disarms it again. 1 = pause / game over, 2 = item / map menu, 0 = none. */
/* rel028c (item B): sIDCockpit ([0x1169120]) keeps its state at +0x24: 2 = play, and the states 3..8 are the menus that PAUSE the world (FUN_0084A130 / FUN_0084A380 resume the world when
 * one of them is left: `state - 3 < 6`). Live (n28c3, guest on the main PC, network): the item menu (BACK) = 8, play = 2. The old manager-flag test below never saw that menu on that PC
 * (live: `gui_running()=0` with the menu open), so the partner's puppet of the menu's owner went on obeying his pad records (menu cursor sticks). This state is exact for every menu. */
int puppet_cockpit_menu(void)
{
    unsigned c = rd32(0x1169120u), s = c ? rd32(c + 0x24) : 0;
    return s >= 3 && s <= 8;
}
static int gui_running(void)
{
    static unsigned last_ptr[3];
    static int armed[3];
    unsigned ck = rd32(COCKPIT_PTR), objs[3] = {0, 0, 0}, masks[3] = {0xC00, 0xC00, 0x4800};
    if (ck) {
        objs[0] = rd32(ck + 0x28 + 4 * 2), objs[1] = rd32(ck + 0x28 + 4 * 3), objs[2] = rd32(ck + 0x3C);
    }
    int res = 0;
    g_gui_src = 0, g_gui_flags = 0, g_gui_stuck = 0;
    if (puppet_cockpit_menu()) {
        g_gui_src = 101, g_gui_flags = rd32(rd32(0x1169120u) + 0x24);
        res = 1;
    }
    for (int i = 0; i < 3; i++) {
        if (objs[i] != last_ptr[i]) last_ptr[i] = objs[i], armed[i] = 0;
        if (!objs[i]) continue;
        unsigned fl = rd32(objs[i] + 0xC);
        if ((fl & masks[i]) != masks[i]) {
            armed[i] = 1;
            continue;
        }
        if (!armed[i]) {
            g_gui_stuck |= 1u << i;
            continue;
        }
        if (!res) {
            res = i == 2 ? 2 : 1;
            g_gui_src = i == 2 ? 100 : i + 2, g_gui_flags = fl;
        }
    }
    return res;
}

/* diagnostics for `net pad status`: the unit flags of every cockpit manager 0..7, the item menu manager, and the message boxes of the singleton [0x1182CA4] (+0xFC main, +0x100 sub; the
 * prompt / hint window of the first minutes is one of these); the stock pause test above only looks at managers 2, 3 and the item menu */
static void gui_dump(char *out, size_t size)
{
    unsigned ck = rd32(COCKPIT_PTR);
    size_t n = 0;
    out[0] = 0;
    for (unsigned k = 0; ck && k < 8 && n < size; k++) {
        unsigned g = rd32(ck + 0x28 + 4 * k);
        n += (size_t)snprintf(out + n, size - n, "%s%u:%08x", k ? " " : "", k, g ? rd32(g + 0xC) : 0);
    }
    unsigned sub = ck ? rd32(ck + 0x3C) : 0, mb = rd32(0x1182CA4u);
    unsigned mm = mb ? rd32(mb + 0xFC) : 0, ms = mb ? rd32(mb + 0x100) : 0;
    if (n < size) snprintf(out + n, size - n, " item:%08x msgbox main:%08x sub:%08x", sub ? rd32(sub + 0xC) : 0, mm ? rd32(mm + 0xC) : 0, ms ? rd32(ms + 0xC) : 0);
}

/* scene flags of THIS PC: loading (no gameplay cameras), cutscene (viewport 0 shows another camera), pause / menus */
static uint16_t scene_flags(unsigned own_unit)
{
    uint16_t f = 0;
    unsigned root = rd32(CAMROOT_PTR), mgr0 = root ? rd32(root + 0xCE0) : 0;
    if (!root || !mgr0 || !own_unit) f |= CP_SF_LOADING;
    else if (!solo1_cam_gameplay(rd32(root + 0x30 + 4), mgr0)) f |= CP_SF_CUTSCENE;   /* ep1-solo: manager 1 in viewport 0 while this PC watches is gameplay */
    if (gui_running() && !g_ignorepause) f |= CP_SF_PAUSED;
    return f;
}

static int snapshot(unsigned unit, p1_snapshot *s)
{
    memset(s, 0, sizeof *s);
    if (!unit) return 0;
    s->valid = 1;
    s->pos[0] = rdf(unit + 0x40), s->pos[1] = rdf(unit + 0x44), s->pos[2] = rdf(unit + 0x48), s->yaw = rdf(unit + 0x1180);
    s->hp = rdf(unit + 0xE38), s->hpmax = rdf(unit + 0xE40);
    unsigned mach = unit + 0xF6C, inner = rd32(mach + 4);
    s->upper_id = inner ? rd32(inner + 0x18) : 0;
    s->mode = rd32(unit + 0xF08), s->pstate = rd32(unit + 0xF3C), s->ctrl = rd32(unit + 0xF44), s->unit_flags = rd32(unit + 0xE1C);
    unsigned pack = rd32(unit + 0xFE8);
    s->weapon = pack ? (int)rd8(pack + 0xD4) : 0xF;
    s->aiming = (int)rd8(unit + 0x1151);
    {   /* rel028c: the real facing and the barrel pitch for the partner's heading loop */
        float d;
        if (unit_qyaw(unit, &d)) {
            s->face_valid = 1, s->face_yaw = d;
            unsigned wp = pack && rd32(pack + 0xD4) < 12 ? rd32(pack + 4 + 4 * rd32(pack + 0xD4)) : 0;
            float by = wp ? rdf(wp + 0xC4) : 0.0f;
            s->pitch = s->aiming && by > -1.0f && by < 1.0f ? asinf(by) * 57.29578f : 0.0f;
        }
    }
    return 1;
}

/* kbskip keeps only the partner's pad (capture.c / kbskip1.h): this PC's keyboard still drives its own slot, so it is safe in network play too (a keyboard / mouse player would otherwise wipe
 * the partner's pad in every frame of keyboard mode: any mouse move sets the mode, only a held bit on pad 0 clears it) */
static void kbskip_bind(void)
{
    capture_set_kbskip_pads(1u << g_sink_pad);
    capture_set_kbskip(g_kbskip != 0);
}

/* Why user 0 must stay connected (static, sPad_PollPad 0x9C0670 / sPad_ScanPad 0x9C04B0): the game scans for a free XInput user for Pad[k] once a second, but a Pad with kind 0 is scanned
 * only when every LOWER Pad already has a kind (PollPad: `if kind(Pad[j]) == 0 return` for j < k), and a Pad whose user stops answering XInputGetState is released at once (FUN_009befe0,
 * kind -> 0). capture_set_source(0, CAP_NATIVE) switches the synthetic pad of user 0 OFF: on a PC without a real pad (the N100) Pad[0] then lives only while a console `padhold 0` runs, and
 * Pad[1] never gets its turn (live: Pad[0] kind 4, Pad[1] kind 0 although pad slot 1 reported "remote, accepted"). stage 3 / 6b had `pad 0 0` + `pad 1 0` (both synthetic or both real). */
static void bind_roles(int role)
{
    capture_bind(role, 0);
    capture_bind(1 - role, 1);
    capture_set_source(0, CAP_NATIVE);
    kbskip_bind();
    XINPUT_GAMEPAD real0;
    int pad0 = testmode_pad_peek(0, &real0);   /* before our own neutral pad: a real gamepad on user 0 (or none: keyboard / mouse player) */
    if (g_keep0 == 1 || (g_keep0 < 0 && (g_solo || !pad0))) {   /* automatic: solo, or a PC without a gamepad on user 0 (else Pad[1] is never assigned: scan order) */
        static const r1_input_t zero;
        testmode_pad_set(0, 1, &zero);   /* user 0 stays connected and neutral (a console padhold 0 still works: it falls back to this) */
        g_keep0_on = 1;
    }
    capture_set_source((int)g_sink_pad, CAP_REMOTE);
    capture_set_remote_timeout(1000);   /* longer than the neutral timeout of puppet1 (400 ms) and its keepalive refresh */
    g_roles_bound = 1, g_bound_role = role;
    r1_log("puppet: roles bound: this PC plays unit slot %d on pad 0, the partner (slot %d) is driven by pad slot %u (remote records)", role, 1 - role, g_sink_pad);
}

static void release_roles(void)
{
    if (!g_roles_bound) return;
    if (g_keep0_on) {
        static const r1_input_t zero;
        testmode_pad_set(0, 0, &zero);
        g_keep0_on = 0;
    }
    g_rearm_on = 0;
    capture_set_kbskip(0);
    capture_set_source((int)g_sink_pad, CAP_NATIVE);
    capture_set_remote_timeout(0);
    capture_unbind(-1);
    g_roles_bound = 0, g_bound_role = -1;
    r1_log("puppet: roles released");
}

static void start_epoch(unsigned epoch)
{
    /* rel037: the first epoch after a time without roles (a new session, the partner back): the partner numbers his pad records from 0 again, and a new session starts at epoch 1 again, so the
     * receiver would count every one of them as late and his puppet would get no input at all */
    if (g_epoch_seen == 0xFFFFFFFFu && !g_solo) p1_rx_restart(&g_rx);
    g_epoch_seen = epoch;
    p1_tx_restart(&g_tx);
    g_have_prev = 0;
}

/* one row of the meter: positions read at the start of this pass (before any correction of ours), the sample given to the correction and the counters after it */
static void meter_row(cs_t *cs, int role, int rp, const float *own, float oyaw, const cp_pad_rec *pad, const float *pup, float pyaw, int res, const cp_state *samp)
{
    cp_state nw;
    uint32_t nrx = 0;
    int32_t off = 0, coff = 0;
    int crtt = -1;
    cs_player_info pi;
    uint32_t prx = 0;
    memset(&nw, 0, sizeof nw), memset(&pi, 0, sizeof pi);
    if (rp >= 0) cs_remote_newest(cs, rp, &nw, &nrx, &off), cs_clock_offset(cs, rp, &coff, &crtt), cs_player(cs, rp, &pi);
    cs_pad_stats(cs, NULL, &prx, NULL);
    fprintf(g_meter, "%u,%d,%.2f,%.2f,%.2f,%.2f,%d,%d,%d,%.2f,%.2f,%.2f,%.2f,%d,%.2f,%.2f,%.2f,%u,%u,%u,%d,%d,%d,%u,%u,%u,%u,%u,%u,%u,%d,%d,%u,%u,%u,%u,%u,%u,%u,%u,%.2f,%u\n", cs_now(cs), role, own[0], own[1], own[2], oyaw,
            (int)pad->lx, (int)pad->ly, (int)pad->rx, pup[0], pup[1], pup[2], pyaw, res, samp->pos[0], samp->pos[1], samp->pos[2], samp->t_ms, nw.t_ms, nrx, (int)off, (int)coff, crtt, pi.rx, pi.dup, pi.old, pi.gap, prx, g_rx.st.lost, g_rx.st.late,
            g_rx.link, g_rx.mode, g_rx.st.tp_total, g_rx.st.tp_hard, g_rx.st.tp_soft, g_rx.st.tp_jump, g_rx.st.tp_resume, g_rx.st.tp_flag, g_rx.st.soft_ticks, g_glide_passes, (double)g_glide_dist, (unsigned)g_rx.hold_flags);
    if (++g_meter_rows - g_meter_flush >= 60) g_meter_flush = g_meter_rows, fflush(g_meter);
}

void puppet_frame(void)
{
    if (!g_on) {
        if (g_roles_bound) release_roles();
        return;
    }
    ensure_init();
    meter_serve();
    g_frames++;
    DWORD now = GetTickCount();
    float m_own[3] = {0, 0, 0}, m_pup[3] = {0, 0, 0}, m_oyaw = 0, m_pyaw = 0;
    int m_res = 0;
    cp_state m_samp;
    cp_pad_rec m_pad;
    memset(&m_samp, 0, sizeof m_samp), memset(&m_pad, 0, sizeof m_pad);
    lk_t *lk = net1_link_peek();
    cs_t *cs = lk && !g_solo ? lk_session(lk) : NULL;
    int role = 0;
    unsigned epoch = 1;
    int playing = 0;
    if (g_solo) {
        playing = 1;
    } else if (cs && cs_active(cs)) {
        lk_info in;
        lk_get_info(lk, &in);
        role = in.role < 0 ? 0 : in.role;
        epoch = cs_epoch(cs);
        /* lobby-must (S3): the partner has left (the host's link waits again, the session stays "started"): the roles are given back, so the partner's unit gets
         * its saved control type, kind and upper-body mode again (on the host: 2 = the AI companion it was created as) */
        playing = cs_phase(cs) == CP_PHASE_PLAYING && in.started && cs_remote_pid(cs) >= 0;
    }
    if (!playing) {
        if (g_roles_bound) release_roles();
        g_epoch_seen = 0xFFFFFFFFu;
        return;
    }
    if (!g_roles_bound || g_bound_role != role) bind_roles(role);
    if (epoch != g_epoch_seen) start_epoch(epoch);
    /* round 2: automatic keep0 follows a gamepad plugged in (or out) after the bind: the neutral stand-in on user 0 must not mask the player's own pad.
     * Once a second, two equal answers in a row before a change. */
    {
        static DWORD last_check;
        static int votes;
        if (g_keep0 < 0 && now - last_check >= 1000) {
            last_check = now;
            int want = p1_keep0_want(g_keep0, g_solo, testmode_pad_real_present(0));
            if (want != g_keep0_on && ++votes >= 2) {
                static const r1_input_t zero;
                testmode_pad_set(0, want, &zero);
                g_keep0_on = want, votes = 0;
                r1_log("puppet: %s", want ? "no gamepad on user 0 any more: the neutral stand-in keeps user 0 connected again"
                                          : "a gamepad appeared on user 0: the neutral stand-in is off, the player's own pad drives user 0");
            } else if (want == g_keep0_on)
                votes = 0;
        }
    }

    unsigned own = unit_by_slot((unsigned)role), pup = unit_by_slot((unsigned)(1 - role));
    g_pup_for_cam = pup, g_pup_slot = 1 - role;
    if (g_meter) {
        if (own) m_own[0] = rdf(own + 0x40), m_own[1] = rdf(own + 0x44), m_own[2] = rdf(own + 0x48), m_oyaw = rdf(own + 0x1180);
        if (pup) m_pup[0] = rdf(pup + 0x40), m_pup[1] = rdf(pup + 0x44), m_pup[2] = rdf(pup + 0x48), m_pyaw = rdf(pup + 0x1180);
    }
    uint16_t flags = scene_flags(own);
    if (downed1_own_down()) flags |= CP_SF_DOWN;   /* the own human lies (downed rule, network mode): the partner holds his puppet of him (no pad drive, no position correction) */
    {   /* ep1-solo E11: the own human is held by an enemy (+0xE34 of the grab states): the partner holds his puppet of him (the break-free waggle is no walk) */
        static gr1_t gr;
        int was = gr.held, cap0 = gr.caps;
        if (gr1_step(&gr, own, own ? rd32(own + GR1_OFF_HELD) : 0, now, GR1_CAP_MS)) flags |= CP_SF_HELD;
        if (gr.held != was || gr.caps != (unsigned)cap0)
            r1_log("puppet: the own human (unit %08x) is %s", own, gr.held ? "HELD by an enemy (+0xE34 set): the partner holds his puppet of him" : gr.caps != (unsigned)cap0 ? "still marked held after the cap: the held flag is dropped" : "free again");
    }
    g_scene_flags = flags, g_scene_tick = now;
    trace_pass(own, pup, now);

    /* ---- the puppet unit's position every pass: a move that is not ours (script / engine put-back) is counted and remembered; `net pad watch` logs the pass lines ---- */
    {
        float cur[3] = {0, 0, 0};
        if (pup) cur[0] = rdf(pup + 0x40), cur[1] = rdf(pup + 0x44), cur[2] = rdf(pup + 0x48);
        if (pup && g_pos_have && !g_tp_this_pass) {
            float dx = cur[0] - g_pos_prev[0], dy = cur[1] - g_pos_prev[1], dz = cur[2] - g_pos_prev[2], d = sqrtf(dx * dx + dz * dz);
            if (d > 30.0f || fabsf(dy) > 60.0f) {   /* walking is ~2 units per pass; 30 is a jump */
                g_foreign_n++, g_foreign_frame = g_frames, g_foreign_ms = now, g_foreign_d = d;
                memcpy(g_foreign_from, g_pos_prev, sizeof g_pos_prev), memcpy(g_foreign_to, cur, sizeof cur);
                r1_log("puppet: FOREIGN move of the puppet unit %08x: (%.1f, %.1f, %.1f) -> (%.1f, %.1f, %.1f), %.1f units in one pass (pass %u) - not our teleport (our tp count %u)", pup, g_pos_prev[0],
                       g_pos_prev[1], g_pos_prev[2], cur[0], cur[1], cur[2], d, g_frames, g_rx.st.tp_total);
            }
        }
        {   /* fix024: what the copy's own upper-body state machine started (rising edges of the Reload / Knife / ChangeWeapon / SubAttack state): the proof that the motions arrive */
            static unsigned cp_prev_vt, cp_prev_unit;
            unsigned stp = pup ? rd32(pup + 0xF80) : 0, vtp = stp ? rd32(stp) : 0;
            if (pup != cp_prev_unit) cp_prev_unit = pup, cp_prev_vt = vtp;
            else if (vtp != cp_prev_vt) {
                if (vtp == UPPER_VT_RELOAD) g_cp_reload++;
                else if (vtp == UPPER_VT_KNIFE) g_cp_knife++;
                else if (vtp == UPPER_VT_CHANGEWEAPON) g_cp_wchg++;
                else if (vtp == UPPER_VT_SUBATTACK) g_cp_sub++;
                cp_prev_vt = vtp;
            }
        }
        if (pup && g_unlock) {
            unsigned f3c = rd32(pup + 0xF3C);
            if (f3c & 0x100000u) wr32(pup + 0xF3C, f3c & ~0x100000u), g_unlock_n++;
        }
        if (pup && (int32_t)(g_watch_until - now) > 0) {
            float dx = g_pos_have ? cur[0] - g_pos_prev[0] : 0, dz = g_pos_have ? cur[2] - g_pos_prev[2] : 0;
            g_watch_pass++;
            if (dx != 0 || dz != 0 || g_tp_this_pass || g_watch_pass % 30 == 0)
                r1_log("puppet-watch: pass %u t+%lu pos (%.2f, %.2f, %.2f) d(%.2f, %.2f)%s mode %x flags %08x F3C %08x%s F44 %08x stick(%.2f, %.2f) aim %u ctl %u", g_frames, (unsigned long)(now - g_watch_start), cur[0], cur[1], cur[2],
                       dx, dz, g_tp_this_pass ? " OUR-TP" : "", rd32(pup + 0xF08), rd32(pup + 0xE1C), rd32(pup + 0xF3C), (rd32(pup + 0xF3C) & 0x100000u) ? " INPUT-BAN" : "", rd32(pup + 0xF44), rdf(pup + 0x1138), rdf(pup + 0x113C), rd8(pup + 0x1151), rd32(rd32(rd32(pup + 0xE80) + 0x38) + 0x34));
        }
        if (pup && g_pos_have && !g_tp_this_pass && g_frame_mode == 1 && g_frame_have && g_rx.frame == CP_PAD_FRAME_WORLD) {   /* fix024: learn the stick frame */
            float e0 = g_frame_est;
            g_frame_est = p1_frame_update(g_frame_est, g_rx.last_wx, g_rx.last_wz, cur[0] - g_pos_prev[0], cur[2] - g_pos_prev[2], 0.08f, 1.0f);
            if (g_frame_est != e0) g_frame_learn++;
        }
        if (!pup) g_frame_have = 0;   /* a new puppet unit (level change): seed again */
        if (pup) memcpy(g_pos_prev, cur, sizeof cur), g_pos_have = 1;
        else g_pos_have = 0;
        g_tp_this_pass = 0;
        g_watch_unit_seen = pup;
    }

    /* ---- send: the local pad (what the game would read from XInput user 0) and the character's STATE ---- */
    if (cs) {
        cp_pad_rec cur;
        memset(&cur, 0, sizeof cur);
        if (kbm_record(own, now, &cur)) p1_tx_set_frame(&g_tx, CP_PAD_FRAME_WORLD);   /* fix024: keyboard / mouse */
        else {
            p1_tx_set_frame(&g_tx, CP_PAD_FRAME_PAD);   /* a gamepad: the record and the packet exactly as before */
            if (!testmode_pad_peek(0, &cur)) memset(&cur, 0, sizeof cur);
        }
        cp_pad pk;
        m_pad = cur;
        if (p1_tx_step(&g_tx, now, &cur, (uint16_t)(flags & CP_PAD_FLAGS_MASK), &pk)) cs_send_pad(cs, &pk);
        p1_snapshot sn;
        if (snapshot(own, &sn) && !(flags & CP_SF_LOADING)) {
            cp_state st;
            if (p1_state_fill(&st, &sn, flags, cur.rt, g_have_prev ? g_prev_pos : NULL) && cs_submit_state(cs, &st)) g_state_sent++;
            memcpy(g_prev_pos, sn.pos, sizeof g_prev_pos), g_have_prev = 1;
        }
    }

    /* ---- `net pad rearm`: the synthetic pad of slot 1 goes away for 2.5 s (the game releases Pad[1]) and comes back (the game scans again and assigns it) ---- */
    if (g_rearm_on && (int32_t)(now - g_rearm_until) >= 0) {
        g_rearm_on = 0;
        capture_set_source((int)g_sink_pad, CAP_REMOTE);
        r1_log("puppet: rearm: pad slot %u is remote again", g_sink_pad);
    }

    /* ---- `net pad auto`: one injected record per pass, as a partner pad at 60 Hz would give ---- */
    if (g_auto_on) {
        if ((int32_t)(g_auto_until - now) > 0) inject_flags_and_rec(&g_auto_rec), g_auto_count++;
        else g_auto_on = 0;
    }

    /* ---- receive ---- */
    if (cs) {
        cp_pad pk;
        int rp = cs_remote_pid(cs);
        while (cs_recv_pad(cs, &pk)) {
            if ((int)pk.pid != rp || (int)(g_stall_until - now) > 0) continue;
            p1_rx_packet(&g_rx, now, &pk, epoch);
        }
        cp_state rs;
        int r = rp >= 0 ? cs_remote_sample(cs, rp, cs_now(cs), &rs) : CS_SAMPLE_NONE;
        float fy = 0;
        m_res = r;
        if (r != CS_SAMPLE_NONE) m_samp = rs;
        if (r == CS_SAMPLE_INTERP || r == CS_SAMPLE_EXTRAP) {
            p1_rx_state(&g_rx, now, 1, rs.pos, rs.yaw, rs.flags, rs.t_ms, rs.epoch);
            p1_rx_face(&g_rx, p1_face_from_state(&rs, &fy), fy);
        } else {
            p1_rx_state(&g_rx, now, 0, NULL, 0, 0, 0, epoch);
            p1_rx_face(&g_rx, 0, 0);
        }
    } else if (g_solo) {
        /* the state target of a solo run is whatever `net pad state` set (p1_rx_state keeps it); its age is refreshed so that it does not go stale */
        if (g_rx.tgt.valid) p1_rx_state(&g_rx, now, 1, g_rx.tgt.pos, g_rx.tgt.yaw, g_inject_state_flags, g_rx.tgt.t_ms, epoch);
    }
    /* ep1-solo: a puppet the story switched off here (1-3 solo part) belongs to the story like in a cutscene: no pad replay, no correction; one teleport when he is back */
    int pup_off = pup && solo1_unit_off(pup);
    if (pup_off != g_pup_off_seen) {
        g_pup_off_seen = pup_off;
        r1_log("puppet: the partner's puppet unit %08x is %s", pup, pup_off ? "switched off by the story here: held (no pad replay, no position correction)" : "back in play: the pad replay and the correction run again");
    }
    p1_rx_tick(&g_rx, now, epoch, s1_puppet_hold((uint16_t)(flags & (CP_SF_LOADING | CP_SF_PAUSED | CP_SF_CUTSCENE)), pup_off, CP_SF_CUTSCENE));
    p1_unit_ops ops = {(void *)(size_t)(1 - role), unit_get, unit_tp, unit_past, unit_nudge};
    g_trail_now = cs ? cs_now(cs) : now;
    if (pup && !pup_off && g_rx.mode == P1_MODE_RUN && !g_rx.hold_flags && pup == g_trail_unit)
        p1_trail_push(&g_trail, g_trail_now, rdf(pup + 0x40), rdf(pup + 0x48));
    else   /* the engine drives the puppet (cutscene, hold, story) or it is another unit: what it did before says nothing about the pad records */
        p1_trail_reset(&g_trail), g_trail_unit = pup;
    if (pup) p1_correct(&g_rx, now, &g_cc, &ops, &g_last_corr);
    {   /* rel028c: the heading loop of a world-frame (keyboard / mouse) sender: the puppet's own right stick toward the sender's facing yaw */
        float cur = 0, e = 0;
        int16_t cmd = 0;
        if (g_face_loop && g_rx.face_valid && g_rx.mode == P1_MODE_RUN && g_rx.link == P1_LINK_LIVE && pup && !pup_off && unit_qyaw(pup, &cur)) {
            int padf = g_rx.frame != CP_PAD_FRAME_WORLD;   /* rel029a (item 10): the loop also runs for a gamepad sender (wider dead band, only while his right stick is neutral: puppet1.c push_rec) */
            cmd = p1_heading_cmd_dead(cur, g_rx.face_yaw, padf ? P1_HEAD_PAD_DEAD : P1_HEAD_DEAD, &e), g_face_err = e, g_face_passes++;
            /* the snap: a heading that the loop cannot bring back (a state that does not read the stick) or a teleport (the story / a zone put the partner somewhere else, facing another way) is written
             * into the puppet's quaternion at once (a plain yaw quaternion, written the way the lab `wf` does: it stays, live 2026-12-02) */
            static DWORD big_since, turn_seen;
            if (g_rx.have_latest && abs((int)g_rx.latest.rx) >= P1_HEAD_PAD_NEUTRAL) turn_seen = now ? now : 1u;   /* the sender's own turn is in progress: his STATE facing lags behind it, no snap */
            if (fabsf(e) > P1_HEAD_SNAP_DEG && (!turn_seen || (int32_t)(now - turn_seen) > 1500)) {
                if (!big_since) big_since = now ? now : 1u;   /* (not `now | 1`: that is up to 1 ms ahead of now and the unsigned age wrapped to 4 billion: every pass snapped, live r29p9) */
            } else big_since = 0;
            int turning = turn_seen && (int32_t)(now - turn_seen) <= 1500;
            /* a teleport snaps only when it is a real jump (the position correction teleports small drifts too: live r29p7, a sliding spot made 7 teleports in a second and every one snapped the heading back to a
             * STATE facing that lagged behind the sender's turn) and the sender is not turning */
            int tp_snap = g_tp_this_pass && g_last_corr.err_xz > 150.0f && fabsf(e) > 20.0f && !turning;
            if (tp_snap || (big_since && (int32_t)(now - big_since) > (int32_t)P1_HEAD_SNAP_MS)) {
                float h = g_rx.face_yaw * 0.01745329252f * 0.5f;
                DWORD bs_age = big_since ? (DWORD)(now - big_since) : 0, ts_age = turn_seen ? (DWORD)(now - turn_seen) : 0;
                wrf(pup + 0x50, 0.0f), wrf(pup + 0x54, sinf(h)), wrf(pup + 0x58, 0.0f), wrf(pup + 0x5C, cosf(h));
                g_face_snaps++, big_since = 0, cmd = 0;
                if (g_face_snaps <= 12) r1_log("puppet: heading snap %u: the partner's puppet %08x turned from %.1f to %.1f degrees (%s; error above the limit for %lu ms, the sender's last turn %lu ms ago, his stick rx %d, pass %lu, corr err %.0f)", g_face_snaps, pup, (double)cur, (double)g_rx.face_yaw,
                                               tp_snap ? "after a teleport" : "the stick loop did not bring it back", (unsigned long)bs_age, (unsigned long)ts_age, (int)g_rx.latest.rx, (unsigned long)now, (double)g_last_corr.err_xz);
            }
        }
        if (cmd) g_face_turns++;
        g_rx.rot_rx = cmd;
    }
    if (g_meter && cs) meter_row(cs, role, cs_remote_pid(cs), m_own, m_oyaw, &m_pad, m_pup, m_pyaw, m_res, &m_samp);
    if (now - g_last_log > 10000 && g_rx.st.packets) {
        g_last_log = now;
        char b[600];
        p1_rx_status(&g_rx, b, sizeof b);
        r1_log("puppet: %s", b);
    }
}

/* this PC's own scene flags (CP_SF_LOADING / CUTSCENE / PAUSED / DOWN) of the last pass with the roles bound: 1 = fresh. downed1: the revive takes the raw pad's A only in play
 * (a pause / item menu / cutscene uses A for itself) */
int puppet_scene_now(unsigned *flags)
{
    if (!g_on || !g_roles_bound || GetTickCount() - g_scene_tick > 500u) return 0;
    *flags = g_scene_flags;
    return 1;
}

/* rel037: 1 = a network game, the roles are bound, this PC's human is the second one (slot 1: the guest, or a host who plays the partner) and he is in plain play: no load / cutscene / pause / menu /
 * scene, not lying down, not held by an enemy. capture.c then lifts the story's "the partner waits" lock from him as it does for the second human of the split screen: without it the guest could not
 * walk from the moment the story told the partner to wait, while his copy on the host could. */
int puppet_net_own_free(void)
{
    if (!g_on || g_solo || !g_roles_bound || g_bound_role != 1 || GetTickCount() - g_scene_tick > 500u) return 0;
    if (g_scene_flags & (CP_SF_LOADING | CP_SF_CUTSCENE | CP_SF_PAUSED | CP_SF_DOWN | CP_SF_HELD)) return 0;
    return !split_scene_now();
}

/* the partner's newest flags (CP_SF_*: the pad packet's while the link is live, else a fresh STATE sample's): 1 = valid. For the downed rule (a lost DOWN / DONE is repaired from them). */
int puppet_partner_flags(unsigned *flags)
{
    if (!g_on || !g_inited) return 0;
    if (g_rx.link == P1_LINK_LIVE) {
        *flags = g_rx.pkt_flags;
        return 1;
    }
    return 0;
}

void puppet_install(void)
{
    char v[8];
    /* lobby-must: ON by default (the product of duo10: the partner's human is driven by his pad records in every network game); it does nothing without a
     * started network session, so the split screen and the solo game are untouched. REV1_PUPPET=0 switches it off (lab A/B). */
    if (!(r1_env("REV1_PUPPET", v, sizeof v) && v[0] == '0')) {
        ensure_init();
        p1_rx_init(&g_rx, &g_rxc, (p1_sink){sink_push, NULL, sink_cam_yaw});
        p1_tx_init(&g_tx, &g_txc);
        g_on = 1;
        if (r1_env("REV1_GLIDE", v, sizeof v) && (v[0] == '0' || v[0] == '1')) g_cc.glide = v[0] == '1';
        r1_log("puppet: smooth correction %s (REV1_GLIDE=0/1)", g_cc.glide ? "ON" : "OFF");
        r1_log("puppet: on (default; REV1_PUPPET=0 switches it off): it binds the roles when a network session plays");
    } else
        r1_log("puppet: off (REV1_PUPPET=0)");
    lt_add_frame_cb(puppet_frame);
}

static void inject_flags_and_rec(const cp_pad_rec *rec)
{
    ensure_init();
    unsigned epoch = g_solo ? 1 : 0;
    lk_t *lk = net1_link_peek();
    if (!g_solo && lk && lk_session(lk)) epoch = cs_epoch(lk_session(lk));
    cp_pad pk;
    memset(&pk, 0, sizeof pk);
    pk.pid = 1, pk.epoch = (uint8_t)epoch, pk.flags = g_inject_flags, pk.seq = ++g_inject_seq, pk.t_ms = GetTickCount(), pk.count = 1, pk.rec[0] = *rec;
    p1_rx_packet(&g_rx, GetTickCount(), &pk, epoch);
}

void puppet_cmd(const char *arg, char *out, int size)
{
    char sub[16] = "", rest[160] = "";
    sscanf(arg ? arg : "", "%15s %159[^\r\n]", sub, rest);
    ensure_init();
    if (!sub[0] || !strcmp(sub, "status")) {
        char a[500], b[300];
        p1_rx_status(&g_rx, a, sizeof a);
        p1_tx_status(&g_tx, b, sizeof b);
        char c[700] = "";
        if (g_last_corr.action) snprintf(c, sizeof c, " | last correction: action %d reason %d err %.1f/%.1f", g_last_corr.action, g_last_corr.reason, g_last_corr.err_xz, g_last_corr.err_y);
        {
            size_t n0 = strlen(c);
            snprintf(c + n0, sizeof c - n0, " | glide %s mode %d: passes %u moved %.0f units (%u left out at this PC's own human, %u in other states)", g_cc.glide ? "on" : "off", g_glide_mode, g_glide_passes, (double)g_glide_dist, g_glide_blocked, g_glide_state);
        }
        {   /* fix024: the keyboard / mouse sender and the puppet camera of world-frame records */
            size_t n = strlen(c);
            snprintf(c + n, sizeof c - n, " | kbm: records %u shots %u reload %u knife %u wchg %u sub %u face %u (act %d face %d), the copy started reload %u knife %u wchg %u sub %u, puppet camera found %u by slot %u missing %u (camsrc %d), frame %s %.0f deg (learn steps %u)", g_kb_records, g_kb_shots, g_kb_reload, g_kb_knife, g_kb_wchg, g_kb_sub, g_kb_face, g_kb_actions, g_kb_facing, g_cp_reload, g_cp_knife, g_cp_wchg, g_cp_sub, g_cam_found, g_cam_slot, g_cam_missing, g_cam_force,
                     g_frame_mode == 2 ? "heading" : g_frame_mode ? "learned" : "camera", g_frame_have ? (double)(g_frame_est * 57.29578f) : 0.0, g_frame_learn);
            n = strlen(c);
            snprintf(c + n, sizeof c - n, " | facing loop %s: partner's facing %s %.1f deg, passes %u turning %u snaps %u, last error %.1f deg, command %d", g_face_loop ? "on" : "off", g_rx.face_valid ? "valid" : "none", (double)g_rx.face_yaw,
                     g_face_passes, g_face_turns, g_face_snaps, (double)g_face_err, (int)g_rx.rot_rx);
            n = strlen(c);
            snprintf(c + n, sizeof c - n, " | kbm Genesis passes sent as LB: %u, vertical aim (ry) sent %u", g_kb_gen, g_kb_ry);
        }
        char gd[300], pd[320] = "";
        {
            unsigned gpad = rd32(R1_GAMEPAD_PTR);   /* Pad[k] = sGamePad+0x3C+0x2CC*k: +4 active, +5 assigned, +7 kind (0 unassigned, 2 DirectInput, 4 XInput), +0xC scan flags, +0x10 XInput user */
            for (unsigned k = 0; gpad && k < 2; k++) {
                unsigned pb = gpad + 0x3C + 0x2CC * k;
                size_t n = strlen(pd);
                snprintf(pd + n, sizeof pd - n, "%sPad[%u] kind %u active %u assigned %u user %u scan %x", k ? "; " : "", k, rd8(pb + 7), rd8(pb + 4), rd8(pb + 5), rd32(pb + 0x10), rd32(pb + 0xC));
            }
        }
        char fo[260] = "";
        if (g_foreign_n)
            snprintf(fo, sizeof fo, "; last: (%.1f, %.1f, %.1f) -> (%.1f, %.1f, %.1f) = %.1f units in one pass, pass %u (now %u), %lu ms ago: the ENGINE / a script moved the unit, not the puppet correction", g_foreign_from[0],
                     g_foreign_from[1], g_foreign_from[2], g_foreign_to[0], g_foreign_to[1], g_foreign_to[2], g_foreign_d, g_foreign_frame, g_frames, (unsigned long)(GetTickCount() - g_foreign_ms));
        char ch[600] = "";
        {   /* the chain capture -> Pad[k] raw -> PadData[k] -> the unit: where does the stick stop? */
            unsigned gpad = rd32(R1_GAMEPAD_PTR), pu = unit_by_slot((unsigned)(1 - (g_bound_role < 0 ? 0 : g_bound_role)));
            size_t n = 0;
            if (gpad) {
                n += (size_t)snprintf(ch + n, sizeof ch - n, "sGamePad: process %u current slot %u keyboard mode %u enabled %u", rd8(gpad + 0x20), rd32(gpad + 0x870), rd32(gpad + 0x874), rd8(gpad + 0x882));
                for (unsigned k = 0; k < 2 && n < sizeof ch; k++) {
                    unsigned pb = gpad + 0x3C + 0x2CC * k, pdp = gpad + 0x628 + 0x90 * k;
                    n += (size_t)snprintf(ch + n, sizeof ch - n, "; Pad[%u] raw held %x LX %d LY %d -> PadData[%u] kind %u stick (%.2f, %.2f) right (%.2f, %.2f)", k, rd32(pb + 0x15C), (int)rd32(pb + 0x17C), (int)rd32(pb + 0x180), k, rd32(pdp + 0x10),
                                          rdf(pdp + 0x28), rdf(pdp + 0x2C), rdf(pdp + 0x30), rdf(pdp + 0x34));
                }
            }
            if (pu && n < sizeof ch)
                snprintf(ch + n, sizeof ch - n, "; puppet unit %08x reads stick (%.2f, %.2f) F3C %08x%s F44 %08x ctl %u mode %u (unlock %s, cleared %u times)", pu, rdf(pu + 0x1138), rdf(pu + 0x113C), rd32(pu + 0xF3C),
                         (rd32(pu + 0xF3C) & 0x100000u) ? " = INPUT BAN (bit 20: updatePad zeroes every stick of this unit)" : "", rd32(pu + 0xF44), rd32(rd32(rd32(pu + 0xE80) + 0x38) + 0x34), rd32(pu + 0xF08),
                         g_unlock ? "ON" : "off", g_unlock_n);
        }
        char xi[400] = "", kb[900] = "";
        for (int u = 0; u < 2; u++) {
            unsigned calls = 0, okc = 0, bt = 0, pk = 0, nz = 0;
            int lx = 0, ly = 0;
            testmode_xinput_user(u, &calls, &okc, &bt, &lx, &ly, &pk, &nz);
            size_t n = strlen(xi);
            snprintf(xi + n, sizeof xi - n, "%suser %d: %u polls by the game, %u answered, last state buttons %04x LX %d LY %d packet %u, polls with input %u", u ? "; " : "", u, calls, okc, bt, lx, ly, pk, nz);
        }
        {
            unsigned gpad = rd32(R1_GAMEPAD_PTR), kbo = rd32(0x11E0558u), mo = rd32(0x11E057Cu);
            int n = snprintf(kb, sizeof kb, "keyboard mode %u (previous %u) | keyboard object +0x120 %08x +0x1A0 %08x | mouse object +0x2C %u +0x30 %u +0x34 %u +0x38 %u +0x48 %u | kbskip %d (hook state %d): ",
                             gpad ? rd32(gpad + 0x874) : 0, gpad ? rd32(gpad + 0x878) : 0, kbo ? rd32(kbo + 0x120) : 0, kbo ? rd32(kbo + 0x1A0) : 0, mo ? rd32(mo + 0x2C) : 0, mo ? rd32(mo + 0x30) : 0,
                             mo ? rd32(mo + 0x34) : 0, mo ? rd32(mo + 0x38) : 0, mo ? rd32(mo + 0x48) : 0, g_kbskip, capture_kbskip_state());
            if (n > 0 && (size_t)n < sizeof kb)
                capture_kbskip_text(kb + n, (int)(sizeof kb - (size_t)n));
        }
        int gv = gui_running();
        gui_dump(gd, sizeof gd);
        snprintf(out, (size_t)size, "puppet %s%s, roles %s, frames %u, STATE sent %u | this PC gui_running()=%d (source %s, flags %08x; sources with the bits set from the start and never seen clear, ignored: mask %x), ignorepause %d%s | managers %s | XInput as the game polls it: %s | %s | input chain: %s | game pads: %s (keep user 0: %s%s, rearm %s) | foreign moves of the puppet unit (not our teleport): %u%s | auto %s (%u injected) | %s | %s%s%s%s", g_on ? "ON" : "off",
                 g_solo ? " (solo)" : "", g_roles_bound ? "bound" : "free", g_frames, g_state_sent, gv, g_gui_src == 0 ? "none" : g_gui_src == 100 ? "item menu manager" : g_gui_src == 2 ? "cockpit manager 2 (game over)" : "cockpit manager 3 (pause)",
                 g_gui_flags, g_gui_stuck, g_ignorepause, gv && g_ignorepause ? " (the flag is ignored)" : "", gd, xi, kb, ch, pd, g_keep0 < 0 ? "auto" : g_keep0 ? "on" : "off", g_keep0_on ? " (neutral pad on user 0 active)" : "", g_rearm_on ? "RUNNING" : "off", g_foreign_n, fo, g_auto_on ? "RUNNING" : "off", g_auto_count, a, b, c, g_last_tp[0] ? " | last tp: " : "", g_last_tp);
    } else if (!strcmp(sub, "on")) {
        g_solo = !strcmp(rest, "solo");
        p1_rx_init(&g_rx, &g_rxc, (p1_sink){sink_push, NULL, sink_cam_yaw});
        p1_tx_init(&g_tx, &g_txc);
        g_epoch_seen = 0xFFFFFFFFu, g_on = 1;
        snprintf(out, (size_t)size, "puppet ON%s: the partner's pad records drive the second human (pad slot %u), %s", g_solo ? " (solo: records from `net pad inject`)" : "", g_sink_pad,
                 g_solo ? "no session needed" : "starts when the session is PLAYING");
    } else if (!strcmp(sub, "off")) {
        g_on = 0;
        g_solo = 0;
        snprintf(out, (size_t)size, "puppet off (roles are given back at the next pass)");
    } else if (!strcmp(sub, "inject")) {
        char bt[16] = "0";
        int lt = 0, rt = 0, lx = 0, ly = 0, rx = 0, ry = 0;
        sscanf(rest, "%15s %d %d %d %d %d %d", bt, &lt, &rt, &lx, &ly, &rx, &ry);
        cp_pad_rec r = {(uint16_t)strtoul(bt, NULL, 16), (uint8_t)lt, (uint8_t)rt, (int16_t)lx, (int16_t)ly, (int16_t)rx, (int16_t)ry};
        if (!g_on) p1_rx_init(&g_rx, &g_rxc, (p1_sink){sink_push, NULL, sink_cam_yaw});
        inject_flags_and_rec(&r);
        snprintf(out, (size_t)size, "packet %u injected: buttons %04x lt %d rt %d L(%d,%d) R(%d,%d)%s", g_inject_seq, r.buttons, r.lt, r.rt, r.lx, r.ly, r.rx, r.ry, g_on ? "" : " (puppet is off: only counted)");
    } else if (!strcmp(sub, "state")) {
        float x = 0, y = 0, z = 0, yaw = 0;
        char fl[16] = "0";
        int n = sscanf(rest, "%f %f %f %f %15s", &x, &y, &z, &yaw, fl);
        if (n < 3) {
            snprintf(out, (size_t)size, "usage: net pad state <x> <y> <z> [yaw] [hex flags]");
            return;
        }
        float p[3] = {x, y, z};
        g_inject_state_flags = (uint16_t)strtoul(fl, NULL, 16);
        lk_t *lk = net1_link_peek();
        cs_t *cs = lk ? lk_session(lk) : NULL;
        p1_rx_state(&g_rx, GetTickCount(), 1, p, yaw, g_inject_state_flags, GetTickCount(), g_solo || !cs ? 1 : cs_epoch(cs));
        snprintf(out, (size_t)size, "partner STATE sample (%.1f, %.1f, %.1f) yaw %.2f flags %04x%s", x, y, z, yaw, g_inject_state_flags, g_solo ? " (solo: kept fresh every pass)" : " (a real session overwrites it with the next sample)");
    } else if (!strcmp(sub, "hold")) {
        g_inject_flags = (uint16_t)strtoul(rest, NULL, 16);
        cp_pad_rec z;
        memset(&z, 0, sizeof z);
        if (g_rx.have_latest) z = g_rx.latest;
        inject_flags_and_rec(&z);
        snprintf(out, (size_t)size, "partner flags now %04x (2048 pause, 512 cutscene, 256 loading, 64 dead, 128 down)", g_inject_flags);
    } else if (!strcmp(sub, "auto")) {
        int ms = 0, lt = 0, rt = 0, lx = 0, ly = 0, rx = 0, ry = 0;
        char bt[16] = "0";
        if (sscanf(rest, "%d %15s %d %d %d %d %d %d", &ms, bt, &lt, &rt, &lx, &ly, &rx, &ry) < 1) {
            snprintf(out, (size_t)size, "usage: net pad auto <ms> <hex buttons> <lt> <rt> <lx> <ly> <rx> <ry>   (auto 0 stops)");
            return;
        }
        if (ms <= 0) {
            g_auto_on = 0;
            snprintf(out, (size_t)size, "auto injection stopped (%u records were injected)", g_auto_count);
            return;
        }
        if (ms > 600000) ms = 600000;
        if (!g_on) p1_rx_init(&g_rx, &g_rxc, (p1_sink){sink_push, NULL, sink_cam_yaw});
        g_auto_rec = (cp_pad_rec){(uint16_t)strtoul(bt, NULL, 16), (uint8_t)lt, (uint8_t)rt, (int16_t)lx, (int16_t)ly, (int16_t)rx, (int16_t)ry};
        g_auto_count = 0;
        g_auto_until = GetTickCount() + (uint32_t)ms;
        g_auto_on = 1;
        snprintf(out, (size_t)size, "injecting buttons %04x lt %d rt %d L(%d,%d) R(%d,%d) in every frame pass for %d ms%s", g_auto_rec.buttons, lt, rt, lx, ly, rx, ry, ms, g_on ? "" : " (the puppet is off: `net pad on solo` first)");
    } else if (!strcmp(sub, "watch")) {
        int ms = atoi(rest);
        if (ms <= 0) {
            g_watch_until = 0;
            snprintf(out, (size_t)size, "watch off");
            return;
        }
        if (ms > 120000) ms = 120000;
        g_watch_start = GetTickCount(), g_watch_until = g_watch_start + (uint32_t)ms, g_watch_pass = 0;
        snprintf(out, (size_t)size, "watch: every pass in which the puppet unit (slot %d) moves, and one pass in 30, is logged as `puppet-watch:` (position, step, mode, flags, the stick the unit reads at +0x1138, aim, control type) for %d ms; OUR-TP marks the "
                 "puppet's own teleport. Needs `net pad on` (solo) and the unit in the scene", 1 - (g_bound_role < 0 ? 0 : g_bound_role), ms);
    } else if (!strcmp(sub, "kbreset")) {
        /* force pad mode: leave keyboard mode and give the pads their device kind back (the engine does this only on pad 0 activity, once; FUN_00888FD0 / FUN_00888510) */
        unsigned gpad = rd32(R1_GAMEPAD_PTR);
        if (!gpad) {
            snprintf(out, (size_t)size, "net pad kbreset: no sGamePad yet");
            return;
        }
        char b[200] = "";
        wr32(gpad + 0x874, 0);
        wr32(gpad + 0x878, 0);
        for (unsigned k = 0; k < 2; k++) {
            unsigned pdp = gpad + 0x628 + 0x90 * k, kind = rd32(pdp + 0x10), prev = rd32(pdp + 0x14);
            size_t n = strlen(b);
            if (kind == 6) {
                unsigned nk = (prev == 6) ? 0 : prev;
                wr32(pdp + 0x10, nk);
                snprintf(b + n, sizeof b - n, " PadData[%u] kind 6 -> %u;", k, nk);
            } else
                snprintf(b + n, sizeof b - n, " PadData[%u] kind %u kept;", k, kind);
        }
        snprintf(out, (size_t)size, "keyboard mode cleared (sGamePad+0x874/0x878 = 0);%s any keyboard / mouse activity sets it again at once: use `net pad set kbskip 1` to make it irrelevant", b);
    } else if (!strcmp(sub, "rearm")) {
        if (!g_roles_bound) {
            snprintf(out, (size_t)size, "net pad rearm: the roles are not bound yet (net pad on, and PLAYING / solo)");
            return;
        }
        capture_set_source((int)g_sink_pad, CAP_NATIVE);
        g_rearm_until = GetTickCount() + 2500, g_rearm_on = 1;
        snprintf(out, (size_t)size, "pad slot %u is native (disconnected) for 2.5 s, then remote again; the game releases Pad[%u] and assigns it anew within ~1-2 s (net pad status: game pads)", g_sink_pad, g_sink_pad);
    } else if (!strcmp(sub, "glide")) {   /* rel036: the soft correction glide in one short line (the status line is cut by the console) */
        snprintf(out, (size_t)size, "glide %s mode %d tau %.0f ms speed %.0f u/s dead %.0f align %d ms | passes %u, moved %.1f units, left out %u, state %u | rx %s %s, last correction action %d err %.1f | position samples %u mean %.1f max %.1f, soft ticks %u, tp %u (resume %u flag %u jump %u hard %u soft-timeout %u)",
                 g_cc.glide ? "ON" : "off", g_glide_mode, (double)g_cc.glide_tau_ms, (double)g_cc.glide_speed, (double)g_cc.glide_dead, g_cc.align_ms, g_glide_passes, (double)g_glide_dist, g_glide_blocked, g_glide_state,
                 p1_link_name(g_rx.link), p1_mode_name(g_rx.mode), g_last_corr.action, (double)g_last_corr.err_xz, g_rx.st.corr_samples, g_rx.st.corr_samples ? (double)(g_rx.st.err_sum / (float)g_rx.st.corr_samples) : 0.0,
                 (double)g_rx.st.err_max, g_rx.st.soft_ticks, g_rx.st.tp_total, g_rx.st.tp_resume, g_rx.st.tp_flag, g_rx.st.tp_jump, g_rx.st.tp_hard, g_rx.st.tp_soft);
    } else if (!strcmp(sub, "meter")) {   /* rel037 LAB */
        if (!rest[0] || !strcmp(rest, "status"))
            snprintf(out, (size_t)size, "meter %s, %u rows%s%s", g_meter ? "on" : "off", g_meter_rows, g_meter ? " -> " : "", g_meter ? g_meter_path : "");
        else if (!strcmp(rest, "off"))
            g_meter_req = 2, snprintf(out, (size_t)size, "meter off (%u rows)", g_meter_rows);
        else
            snprintf(g_meter_path, sizeof g_meter_path, "%s", rest), g_meter_req = 1, snprintf(out, (size_t)size, "meter -> %s", g_meter_path);
    } else if (!strcmp(sub, "snap")) {   /* rel028c LAB: the own human and the puppet in one line each */
        unsigned ro = g_bound_role < 0 ? 0 : (unsigned)g_bound_role, own = unit_by_slot(ro), pup = unit_by_slot(1 - ro);
        char a[900] = "-", b[900] = "-";
        if (own) trace_unit(a, sizeof a, own);
        if (pup) trace_unit(b, sizeof b, pup);
        snprintf(out, (size_t)size, "SNAP OWN %s || PUP %s", a, b);
    } else if (!strcmp(sub, "trace")) {   /* rel028c LAB: net pad trace <ms>: log every change of upper / lower state / motion ids of both humans */
        int ms = atoi(rest);
        g_trace_until = GetTickCount() + (uint32_t)(ms > 0 ? ms : 0);
        g_trace_sig[0][0] = g_trace_sig[1][0] = 0;
        snprintf(out, (size_t)size, "ptrace for %d ms", ms);
    } else if (!strcmp(sub, "aimlog")) {   /* 0.3.0 LAB: net pad aimlog <ms> */
        int ms = atoi(rest);
        g_aimlog_until = GetTickCount() + (uint32_t)(ms > 0 ? ms : 0);
        snprintf(out, (size_t)size, "aimlog for %d ms (every 100 ms: both humans' rot Y / aim point Y / barrel pitch / aim pose frame)", ms);
    } else if (!strcmp(sub, "stall")) {
        int ms = atoi(rest);
        g_stall_until = GetTickCount() + (uint32_t)(ms > 0 ? ms : 0);
        snprintf(out, (size_t)size, "incoming pad packets are dropped for %d ms", ms);
    } else if (!strcmp(sub, "set")) {
        char k[16] = "";
        int v = 0;
        if (sscanf(rest, "%15s %d", k, &v) != 2) {
            snprintf(out, (size_t)size, "usage: net pad set keepalive|eps|redundancy|soft|hard|jump|glide|glidemode|glidetau|glidespeed|glidedead|align|neutral|ignorepause|keep0|kbskip|unlock|camsrc|frame|kbact|kbface <n>");
            return;
        }
        if (!strcmp(k, "keepalive")) g_txc.keepalive_ms = v, g_tx.cfg.keepalive_ms = v;
        else if (!strcmp(k, "eps")) g_txc.stick_eps = v, g_tx.cfg.stick_eps = v;
        else if (!strcmp(k, "redundancy")) g_txc.redundancy = v < 1 ? 1 : v > CP_PAD_MAX_REC ? CP_PAD_MAX_REC : v, g_tx.cfg.redundancy = g_txc.redundancy;
        else if (!strcmp(k, "soft")) g_cc.soft_xz = (float)v;
        else if (!strcmp(k, "hard")) g_cc.hard_xz = (float)v;
        else if (!strcmp(k, "jump")) g_cc.jump_xz = (float)v;
        else if (!strcmp(k, "glide")) g_cc.glide = v != 0;   /* rel036 LAB: the soft band's glide (1 on, 0 = the old advice only) */
        else if (!strcmp(k, "glidemode")) g_glide_mode = v != 0;
        else if (!strcmp(k, "glidetau")) g_cc.glide_tau_ms = (float)v;
        else if (!strcmp(k, "glidespeed")) g_cc.glide_speed = (float)v;
        else if (!strcmp(k, "glidedead")) g_cc.glide_dead = (float)v;
        else if (!strcmp(k, "align")) g_cc.align_ms = v < 0 ? 0 : v > 500 ? 500 : v;
        else if (!strcmp(k, "neutral")) g_rxc.neutral_ms = v, g_rx.cfg.neutral_ms = v;
        else if (!strcmp(k, "ignorepause")) g_ignorepause = v != 0;
        else if (!strcmp(k, "kbact")) g_kb_actions = v != 0;   /* fix024 LAB: the reload / knife / weapon pulses of a keyboard / mouse sender */
        else if (!strcmp(k, "kbface")) g_kb_facing = v != 0;   /* fix024 LAB: the aim facing vector of a keyboard / mouse sender */
        else if (!strcmp(k, "camsrc")) g_cam_force = v < -1 ? -1 : v > 1 ? 1 : v, g_frame_have = 0;   /* fix024 LAB: the puppet's stick camera = manager v (0 / 1), -1 = automatic */
        else if (!strcmp(k, "frame")) g_frame_mode = v < 0 ? 0 : v > 2 ? 2 : v, g_frame_have = 0;   /* fix024 LAB: 2 = the puppet's own heading (rel028c default), 1 = the learned frame, 0 = the camera as found */
        else if (!strcmp(k, "faceloop")) g_face_loop = v != 0;   /* rel028c LAB: the heading loop toward the sender's facing (default on) */
        else if (!strcmp(k, "kbskip")) {
            g_kbskip = v < 0 ? -1 : v != 0;
            if (g_roles_bound) kbskip_bind();   /* effective at once */
        }
        else if (!strcmp(k, "unlock")) g_unlock = v != 0;   /* TEST ONLY */
        else if (!strcmp(k, "keep0")) g_keep0 = v < 0 ? -1 : v != 0;   /* -1 auto (solo only), 0 never, 1 always; takes effect at the next bind (net pad off / on) */
        else {
            snprintf(out, (size_t)size, "net pad set: unknown key '%s'", k);
            return;
        }
        snprintf(out, (size_t)size, "%s = %d", k, v);
    } else
        snprintf(out, (size_t)size, "net pad on [solo] | off | status | inject <hex buttons> <lt> <rt> <lx> <ly> <rx> <ry> | state <x> <y> <z> [yaw] [flags] | hold <hex flags> | auto <ms> <hex> <lt> <rt> <lx> <ly> <rx> <ry> | rearm | kbreset | watch <ms> | stall <ms> | set <key> <n>");
}
