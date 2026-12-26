/*
 * puppet1.h - the logic of the remote human ("puppet") of the Revelations 1 network co-op (B5). Pure C, no Windows, no game memory, no session: the proxy (net1.c glue) feeds it
 * packets and samples and gives it the three interfaces it needs (a sink for the pad records = capture_push_remote, unit field access, a clock), the offline tests
 * (tests/test_puppet1.c) feed it simulated lossy links. See notes\net-puppet-re.md (variant A) and notes\net-puppet-impl.md.
 *
 * Idea: the other PC's human is a second human (kind 1) of THIS game, driven by the sender's pad record through capture_push_remote. The sender dedups its pad (a record is numbered
 * only when the pad changed), sends the newest record plus up to three older ones in every CP_PAD packet (loss cover without retransmission) and repeats the newest one as a keepalive.
 * The receiver applies each record once, in order (late / repeated ones are counted and dropped), neutralises the pad while the link stalls or the sender is in a state where its input
 * must not move the puppet (pause, loading, dead, cutscene), and corrects the POSITION against the STATE samples with a teleport (the engine is not deterministic, the pad alone drifts).
 *
 * Threading: everything here runs on the game's logic thread (net1_frame); the network thread only fills the session's pad ring.
 */
#ifndef PUPPET1_H
#define PUPPET1_H

#include <stddef.h>
#include <stdint.h>

#include "coop_proto.h"

/* ================================================================== sender: dedup, numbering, redundancy, keepalive */
typedef struct {
    int keepalive_ms;       /* an unchanged pad is repeated this often (default 50 = 20 Hz: the receiver's neutral timeout is 400 ms) */
    int min_interval_ms;    /* a changed pad starts a new record at most this often (default 15: 60 Hz) */
    int stick_eps;          /* a stick that moved less than this (0..32767) from the last NUMBERED record is the same record (default 192, 0.6 %); buttons and triggers are exact */
    int redundancy;         /* records per packet, 1..CP_PAD_MAX_REC (default 3: two losses in a row are covered) */
} p1_tx_cfg;

typedef struct {
    p1_tx_cfg cfg;
    int n;                                  /* numbered records kept (newest first), at most CP_PAD_MAX_REC */
    uint16_t seq;                           /* sequence number of hist[0] */
    struct { cp_pad_rec r; uint32_t t; } hist[CP_PAD_MAX_REC];
    int have_send;
    uint32_t last_send;
    uint16_t last_flags;
    uint32_t records, packets, keepalives;  /* statistics */
    uint8_t frame;                          /* fix024: CP_PAD_FRAME_* of the records (p1_tx_set_frame) */
} p1_tx;

void p1_tx_defaults(p1_tx_cfg *c);
void p1_tx_init(p1_tx *t, const p1_tx_cfg *c);    /* c NULL = defaults */
void p1_tx_restart(p1_tx *t);                     /* a new level instance: the history and the sequence start again (the receiver resets with the epoch) */
/* One call per logic frame with the sender's pad now. Returns 1 when `out` must be sent (pid and epoch are filled by cs_send_pad). */
int p1_tx_step(p1_tx *t, uint32_t now_ms, const cp_pad_rec *cur, uint16_t flags, cp_pad *out);
/* fix024: the frame of the next records (a gamepad: CP_PAD_FRAME_PAD; a keyboard / mouse player: CP_PAD_FRAME_WORLD). A change starts the history again, so one packet
 * never mixes records of two frames. */
void p1_tx_set_frame(p1_tx *t, uint8_t frame);

/* fix024: the stick <-> world conversion of the world frame. cam_yaw = atan2(forward x, forward z) of the camera that the stick is read against (eye -> target);
 * stick up (+ly) moves along the camera's forward, stick right (+lx) along its right (P1_RIGHT_X / P1_RIGHT_Z below, checked live). Lengths are kept (0..32767). */
void p1_world_from_stick(int lx, int ly, float cam_yaw, float *wx, float *wz);
void p1_stick_from_world(float wx, float wz, float cam_yaw, int16_t *lx, int16_t *ly);
/* fix024: the frame the puppet's stick is really read in is learned from the puppet's own motion (f24kbm2 2026-11-20: a fixed frame ~132 deg off both
 * camera managers' yaws). w = the world direction last commanded, d = the puppet's position change of the pass. Returns the new frame yaw: est moves by
 * gain * (angle(d) - angle(w)) when the puppet really walked (|d| >= min_step) along a commanded move; otherwise est is returned unchanged. */
float p1_frame_update(float est, float wx, float wz, float dx, float dz, float gain, float min_step);

/* ================================================================== receiver */
#define P1_HOLD_MASK (CP_SF_DEAD | CP_SF_DOWN | CP_SF_LOADING | CP_SF_CUTSCENE | CP_SF_PAUSED | CP_SF_HELD)   /* HELD (ep1-solo E11): the sender's human is held by an enemy (grab1.h) */

typedef struct {
    int neutral_ms;         /* no packet for this long: neutral pad (default 400) */
    int deadman_ms;         /* no packet for this long: the partner is lost, the puppet stands until packets return (default 10000, the engine's own type 3 dead-man) */
    int hold_repeat_ms;     /* while held neutral, the neutral record is repeated this often (default 500) */
    int state_stale_ms;     /* a STATE sample older than this is not used for the position (default 600) */
} p1_rx_cfg;

enum { P1_LINK_IDLE = 0, P1_LINK_LIVE = 1, P1_LINK_STALLED = 2, P1_LINK_LOST = 3 };
enum { P1_MODE_RUN = 0, P1_MODE_NEUTRAL = 1 /* pad forced neutral, position still corrected */, P1_MODE_SILENT = 2 /* cutscene: the local engine drives the puppet; one neutral record on entry, then nothing is written */ };

/* where the records go: capture_push_remote(slot, rec, seq, ts) in the game. seq is the receiver's OWN output counter (strictly rising), so neutral records and
 * resumed records never collide with the sender's numbering. Returns 1 when accepted. */
typedef struct {
    int (*push)(void *user, const cp_pad_rec *rec, uint32_t seq, uint32_t ts_ms);
    void *user;
    int (*cam_yaw)(void *user, float *yaw);   /* fix024: the yaw of the camera the PUPPET's stick is read against (world-frame records); NULL / 0 = unknown: neutral move */
} p1_sink;

#define P1_PENDING 16

typedef struct {
    float pos[3], yaw;
    uint16_t flags;
    uint8_t epoch;
    int valid;
    uint32_t t_ms;          /* sender stamp of the sample (used to see a teleport flag once) */
} p1_target;

typedef struct {
    p1_rx_cfg cfg;
    p1_sink sink;
    /* sequence state */
    int have_seq, have_epoch;
    uint8_t epoch;
    uint32_t ext_hi;        /* highest extended sequence number seen */
    uint32_t applied_hi;    /* highest extended sequence number applied or dropped by a hold */
    uint32_t out_seq;       /* output counter for the sink */
    struct { cp_pad_rec r; uint32_t seq, t; } pend[P1_PENDING];
    int npend;
    cp_pad_rec latest;      /* newest record seen (resumed when a hold ends) */
    uint8_t frame;          /* fix024: CP_PAD_FRAME_* of the newest packet (every push converts a world-frame record with the camera of that moment) */
    float last_wx, last_wz; /* fix024: the world move of the newest world-frame record pushed (0, 0 = none / not moving) */
    int16_t rot_rx;         /* rel028c: the heading command (right stick X) of the closed loop toward the sender's facing yaw; written into every world-frame record (0 = none) */
    int face_valid;         /* rel028c: the sender's STATE carried a facing yaw (an older sender sends none) */
    float face_yaw;         /* its facing, degrees (the unit quaternion's yaw: 0 = +z, +90 = +x) */
    int have_latest;
    /* link / hold */
    uint32_t last_rx;       /* local time of the last accepted packet */
    int have_rx;
    uint32_t last_new;      /* rel037: local time of the last packet that brought a new record */
    uint32_t last_new_t;    /* rel037: ... and that packet's sender time */
    int alive;              /* a packet arrived since the last tick (a keepalive refreshes the sink: the capture module's own timeout must not zero a held stick) */
    uint16_t pkt_flags;     /* flags of the newest packet */
    uint16_t state_flags;   /* flags of the newest STATE sample */
    uint32_t state_rx;      /* local time of the newest STATE sample */
    int link, mode;
    int held_seen;          /* a hold or a lost link was seen since the pad last ran: the return needs a teleport */
    uint16_t hold_flags;    /* the hold bits that decide now */
    uint32_t neutral_at;
    int need_tp;            /* a teleport to the sender's position is due as soon as a fresh sample and the unit exist (after a hold, the partner's return, a new level) */
    /* position target */
    p1_target tgt;
    uint32_t tele_stamp; int have_tele_stamp; int tele_pending;
    uint32_t soft_since; int soft_on;
    uint32_t nudge_t; int nudge_run;     /* rel037: the pass of the last smooth shift (dt of the next) */
    uint32_t last_tp; int have_last_tp;
    /* latency estimate (sender stamp against the local clock, relative to the best case seen) */
    int32_t off_min, off_win_min; uint32_t off_win_start; int have_off;
    float lat_ewma; uint32_t lat_max;
    /* statistics */
    struct {
        uint32_t packets, records, keepalive_or_dup, late, lost, wrong_epoch, pending_overflow, pushed, rejected, neutral_pushes, held_dropped;
        uint32_t stalls, losts, resumes;
        uint32_t tp_total, tp_resume, tp_flag, tp_jump, tp_hard, tp_soft, soft_ticks;
        uint32_t nudges; float nudge_sum;   /* rel037: smooth shifts and the units they moved */
        uint32_t corr_samples; float err_sum, err_max;
        uint32_t pad_heading;   /* rel029a: pad-frame records whose right stick was replaced by the heading loop's command */
        uint32_t world_recs, world_nocam;   /* fix024: world-frame records pushed, of them without a camera (move dropped) */
    } st;
} p1_rx;

void p1_rx_defaults(p1_rx_cfg *c);
void p1_rx_init(p1_rx *r, const p1_rx_cfg *c, p1_sink sink);   /* c NULL = defaults */
/* rel037: the partner or this side entered a session anew: the old sequence numbers and clock offset mean nothing (counters are kept) */
void p1_rx_restart(p1_rx *r);
/* rel037: a packet with a lower number but a LATER sender time than the last one that brought a record, after this long without a new record, is a sender that started its numbering again
 * (a reordered old packet carries an older time) */
#define P1_RESYNC_MS 1000
/* A CP_PAD packet from the partner (already past the session's phase / epoch check). Stores the new records; they are applied by p1_rx_tick. cur_epoch = the session's epoch. */
void p1_rx_packet(p1_rx *r, uint32_t now_ms, const cp_pad *pkt, unsigned cur_epoch);
/* A STATE sample of the partner's character (from cs_remote_sample, or a raw state). valid = 0 clears the target (no sample / stale). */
void p1_rx_state(p1_rx *r, uint32_t now_ms, int valid, const float pos[3], float yaw, uint16_t flags, uint32_t t_ms, unsigned epoch);
/* Once per logic frame after the packets and the sample: link state, hold, applies the pending records through the sink. local_flags = CP_SF_* bits of THIS PC
 * (LOADING while the level loads, PAUSED, CUTSCENE) that also hold the puppet. */
void p1_rx_tick(p1_rx *r, uint32_t now_ms, unsigned cur_epoch, uint16_t local_flags);
/* Re-arm a teleport to the sender's position (e.g. after the roles were bound). */
void p1_rx_want_tp(p1_rx *r);
const char *p1_link_name(int link);
const char *p1_mode_name(int mode);
void p1_rx_status(const p1_rx *r, char *out, size_t size);
void p1_tx_status(const p1_tx *t, char *out, size_t size);

/* ================================================================== position correction (unit field access behind an interface) */
typedef struct {
    void *user;
    int (*get)(void *user, float pos[3], float *yaw);               /* the puppet unit's position (+0x40..) and heading (+0x1180); 0 = the unit does not exist now */
    int (*tp)(void *user, const float pos[3], float yaw);          /* one hard move, as the console `tp` of probe.c (teleport byte, position, +0x4C = 0, 0x6BEF50) plus the heading; 1 = done */
    int (*past)(void *user, int ms_ago, float xz[2]);              /* rel037 (optional): where the puppet was ms_ago; 0 = not known (the current position is used) */
    void (*nudge)(void *user, float dx, float dz);                 /* rel037 (optional): a small smooth shift of the puppet (the history moves with it) */
} p1_unit_ops;

/* rel037: the puppet's recent positions, so that the sender's sample (shown ~100 ms in the past) is compared with where the puppet was at that moment and not with where it is
 * now: the walking distance of the delay is not an error. */
#define P1_TRAIL 64
typedef struct {
    uint32_t t[P1_TRAIL];
    float x[P1_TRAIL], z[P1_TRAIL];
    int n, head;            /* head = newest */
} p1_trail;
void p1_trail_reset(p1_trail *tr);
void p1_trail_push(p1_trail *tr, uint32_t t_ms, float x, float z);
int p1_trail_at(const p1_trail *tr, uint32_t t_ms, float xz[2]);      /* linear between the two entries; newer than the newest = the newest; older than the oldest = 0 */
void p1_trail_shift(p1_trail *tr, float dx, float dz);                /* a correction was applied to the unit: the history moves with it, so it is not measured a second time */

typedef struct {
    float soft_xz;          /* below: nothing (default 40) */
    float hard_xz;          /* from here: teleport (default 200) */
    float hard_y;           /* vertical error that teleports (default 120) */
    float jump_xz;          /* from here: teleport at once, even inside the rate limit (default 500) */
    int soft_ms;            /* an error between soft and hard that lasts this long is teleported (default 1500) */
    int min_tp_ms;          /* at most one teleport per this (default 750), jumps and resumes excepted (250) */
    int glide;              /* 1 = smooth correction (rel037): the error is measured at matched times (ops->past, align_ms) and every error above glide_dead is closed by a small shift (ops->nudge);
                             * REV1_GLIDE=0/1 / `net pad set glide 0|1` (default 1 since rel037). 0 = stock: the error against the current position, teleports only */
    float glide_tau_ms;     /* the time constant of the glide: each pass closes 1 - exp(-dt / tau) of the error (default 400) */
    float glide_speed;      /* the most the glide moves the puppet, units per second (default 150) */
    float glide_dead;       /* an error at or below this is left alone (default 4) */
    int align_ms;           /* how far in the past the puppet is compared with the sample (default 100 = the interpolation delay of the session) */
} p1_corr_cfg;

enum { P1_C_NONE = 0, P1_C_SOFT = 1 /* inside the soft band: the caller may nudge (dir / strength), nothing was written */, P1_C_TP = 2, P1_C_WAIT = 3 /* a correction is wanted but not possible now (no unit / no fresh sample / hold) */ };
enum { P1_R_NONE = 0, P1_R_RESUME = 1, P1_R_FLAG = 2, P1_R_JUMP = 3, P1_R_HARD = 4, P1_R_SOFT_TIMEOUT = 5 };

typedef struct {
    int action, reason;
    float err_xz, err_y;    /* puppet against target (target - puppet in dir) */
    float dir[2];           /* unit vector (x, z) from the puppet to the target */
    float strength;         /* 0..1 inside the soft band */
} p1_corr_result;

void p1_corr_defaults(p1_corr_cfg *c);
/* rel036: how far the puppet moves toward the target this pass (units): time based (dt_ms of the pass, 0..100 counted), exponential with glide_tau_ms, capped by glide_speed, never past the target */
float p1_glide_step(float err_xz, uint32_t dt_ms, const p1_corr_cfg *cfg);
/* Once per logic frame after p1_rx_tick. Axes: x and z are the ground plane, y is up (RE engine). */
int p1_correct(p1_rx *r, uint32_t now_ms, const p1_corr_cfg *cfg, const p1_unit_ops *ops, p1_corr_result *res);

/* ================================================================== STATE of this PC's character */
typedef struct {
    float pos[3], yaw;      /* unit +0x40.. , +0x1180 */
    float hp, hpmax;        /* +0xE38, +0xE40 */
    uint32_t upper_id;      /* upper-body state id (machine [+4]+0x18) */
    uint32_t mode;          /* +0xF08 */
    uint32_t pstate;        /* +0xF3C */
    uint32_t ctrl;          /* +0xF44 */
    uint32_t unit_flags;    /* +0xE1C: bit 0 = dead */
    int weapon;             /* bag slot +0xD4, 0xF = none */
    int aiming;             /* byte +0x1151 */
    int valid;              /* the unit exists */
    int face_valid;         /* rel028c: face_yaw / pitch are set */
    float face_yaw;         /* facing yaw in degrees from the unit quaternion (+0x50: 2 * atan2(y, w)); 0 = +z */
    float pitch;            /* the current weapon's barrel pitch in degrees (0 when unknown) */
} p1_snapshot;

/* rel028c (item A, network look / aim sync): the sender's real facing travels in the STATE fields the pad record used to leave empty (aim = yaw degrees, aimv = (sin, 0, cos),
 * elev = barrel pitch * 100); an older sender leaves them 0 (aimv of length 0 = no facing). The receiver of a keyboard / mouse sender (world-frame records carry no turn) turns
 * its puppet with the puppet's OWN right stick toward that yaw: p1_heading_cmd = the stick (the engine's dead zone is ~24 %, so a command is 0 or at least P1_HEAD_MIN;
 * +rx turns the unit's yaw DOWN, measured live rel028c: +22000 for 1.2 s took -83 degrees). */
#define P1_HEAD_MIN 15000   /* live rel028c: a command of ~10000 turned the puppet by under 1 degree per second (the response is far from linear above the dead zone), 22000 by ~70 */
#define P1_HEAD_MAX 24000
#define P1_HEAD_SLOPE 400.0f
#define P1_HEAD_DEAD 3.0f   /* degrees of error that are left alone */
/* rel029a (item 10): the same loop for a GAMEPAD sender. The replay of his right stick turns the puppet by a different angle than his own human turned (live: 58.6 degrees against 109 for the same
 * padhold), and a heading written by a script (door, teleport) is never replayed at all: while the sender's right stick is neutral the loop's command takes its place, with a wider dead band so that
 * the latency of a turn in progress is not chased. */
#define P1_HEAD_PAD_DEAD 8.0f
#define P1_HEAD_SNAP_DEG 45.0f   /* a gamepad puppet this far off for P1_HEAD_SNAP_MS: the heading is written (puppet_game.c) */
#define P1_HEAD_SNAP_MS 2500
#define P1_HEAD_PAD_NEUTRAL 7000   /* |rx| below this = the sender does not turn (the engine's dead zone is ~24 % = 7864) */
float p1_wrap_deg(float d);
int16_t p1_ry_from_rot(float rot);   /* 0.3.0: the stick Y that gives the processed rot Y `rot` (vertical aim of a keyboard / mouse sender carried as ry of a world-frame record) */
int16_t p1_heading_cmd(float cur_deg, float target_deg, float *err_deg);
int16_t p1_heading_cmd_dead(float cur_deg, float target_deg, float dead_deg, float *err_deg);
void p1_rx_face(p1_rx *r, int valid, float yaw_deg);
int p1_face_from_state(const cp_state *st, float *yaw_deg);   /* 1 = the STATE carries a facing */

/* Fill the STATE of this PC's character: Rev1 reading of the fields (coop_proto.h). scene_flags = CP_SF_* of the PC (cutscene, pause, loading); rt = right trigger of the
 * local pad (FIRING); prev_pos (may be NULL) lets a jump of more than 500 units set CP_SF_TELEPORT. Returns 0 when there is nothing to send (no unit). */
int p1_state_fill(cp_state *st, const p1_snapshot *s, uint16_t scene_flags, int rt, const float *prev_pos);

/* round 2: keep0 (a neutral stand-in pad on XInput user 0 so that Pad[1] gets its turn): setting -1 automatic / 0 never / 1 always; automatic = solo, or no
 * REAL gamepad on user 0 (re-checked while the roles are bound: a pad plugged in after the bind must not be masked by the stand-in). 1 = the stand-in should be on */
int p1_keep0_want(int setting, int solo, int real_present);

#endif
