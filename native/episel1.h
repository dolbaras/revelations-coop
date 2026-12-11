/*
 * episel1.h - rel034 (issue #3, the tester's idea of 2026-12-07, the owner's go of 2026-12-10): the EPISODE SELECT screen of the Campaign page. Pure C, no Windows and no game
 * dependencies: menu.c (glue) and tests/test_episel1.c use the same code; the drawing is the lobby's (overlay.c draws any l1_view).
 *
 * What it is: a small settings screen opened by the second native row of the Campaign page. Three rows:
 *   Episode    < Off | Episode 1 - Into the Depths | ... | Episode 12 - The Queen Is Dead >   (the game's own names, 13 languages)
 *   Equipment  < default (New Game) | the co-op save (Continue) | a save slot (Load Game) | a cleared save (New Game+) >   (only the stock rows the Campaign page has now)
 *   Start      (Done while the episode is Off)
 * Start does not start anything itself. The glue arms the section id (eps_section) for the start code of the game and presses the STOCK row that belongs to the equipment value; the
 * game's own pages then ask the rest (the save slot of Load Game / New Game+, the equipment carry-over question, the DIFFICULTY page of New Game / New Game+).
 * Only while co-op is on (split screen armed or a network link): the solo save is never written (coopsave1.h). A network guest sees the screen read-only (the host chooses, the
 * guest follows the host's story start).
 */
#ifndef EPISEL1_H
#define EPISEL1_H

#include <stdio.h>
#include <string.h>

#include "lobby1.h"

#define EPS_EPISODES 12
enum { EPS_EQ_NEW = 0, EPS_EQ_CONT, EPS_EQ_LOAD, EPS_EQ_PLUS, EPS_EQ_N };   /* the stock rows New Game, Continue, Load Game, New Game+ */
enum { EPS_ROW_EPISODE = 0, EPS_ROW_EQUIP, EPS_ROW_START, EPS_ROWS };
enum { EPS_REQ_NONE = 0, EPS_REQ_CLOSE, EPS_REQ_START };
enum { EPS_BLOCK_NONE = 0, EPS_BLOCK_COOP, EPS_BLOCK_GUEST };   /* Co-Op Play is off / a network guest */

typedef struct {
    int lang;
    int ep;          /* 0 = Off, 1..12 */
    int eq;          /* EPS_EQ_*, always one of `avail` */
    int sel;         /* the row under the cursor */
    int block;       /* EPS_BLOCK_* */
    int request;     /* EPS_REQ_*, taken once */
    int pads;        /* gamepads connected (the legend shows A / B buttons) */
    unsigned avail;  /* bit mask of EPS_EQ_*: the stock rows of the Campaign page right now (New Game is always there) */
} eps_t;

/* the label id of the stock Campaign row of an equipment value (menu.c CAMP_LABEL_*: New Game 0x10, Continue 0x12, Load Game 0x13, New Game+ 0x11) */
static inline int eps_row_label(int eq)
{
    static const int lab[EPS_EQ_N] = {0x10, 0x12, 0x13, 0x11};
    return eq >= 0 && eq < EPS_EQ_N ? lab[eq] : 0;
}

/* the section the episode starts at: its first part, the scene id 0x91EESS00 (0 for Off / out of range) */
static inline unsigned eps_section(int ep) { return ep >= 1 && ep <= EPS_EPISODES ? 0x91000100u | ((unsigned)ep << 16) : 0u; }

/* "Episode 5 - Secrets Uncovered": the game's own words (stock text of the running language, English built-in) */
static inline void eps_name(char *out, size_t size, int ep)
{
    if (!size) return;
    out[0] = 0;
    if (ep < 1 || ep > EPS_EPISODES) return;
    snprintf(out, size, "%s - %s", l1_stock(L1K_EP01 + ep - 1), l1_stock(L1K_EPT01 + ep - 1));
}

static inline int eps_next_eq(const eps_t *e, int dir)
{
    int q = e->eq;
    for (int i = 0; i < EPS_EQ_N; i++) {
        q = (q + (dir < 0 ? EPS_EQ_N - 1 : 1)) % EPS_EQ_N;
        if (e->avail & (1u << q)) return q;
    }
    return e->eq;
}

/* open: ep / eq = the choice that is armed now (0 / 0 = nothing); avail = the stock rows of the page */
static inline void eps_open(eps_t *e, int lang, unsigned avail, int block, int ep, int eq, int pads)
{
    memset(e, 0, sizeof *e);
    e->lang = lang;
    e->avail = avail | (1u << EPS_EQ_NEW);
    e->block = block;
    e->ep = ep >= 0 && ep <= EPS_EPISODES ? ep : 0;
    e->eq = eq >= 0 && eq < EPS_EQ_N && (e->avail & (1u << eq)) ? eq : EPS_EQ_NEW;
    e->sel = EPS_ROW_EPISODE;
    e->pads = pads;
}

/* the stock rows changed while the screen is open (a page rebuilt): keep the value when it still exists */
static inline void eps_set_avail(eps_t *e, unsigned avail)
{
    e->avail = avail | (1u << EPS_EQ_NEW);
    if (!(e->avail & (1u << e->eq))) e->eq = EPS_EQ_NEW;
}

static inline void eps_press_ok(eps_t *e)
{
    if (e->sel != EPS_ROW_START) {
        e->sel = e->sel + 1;   /* confirm and go on to the next row */
        return;
    }
    if (e->ep == 0) e->request = EPS_REQ_START;   /* "Done": the glue switches an armed episode off and closes */
    else if (e->block == EPS_BLOCK_NONE) e->request = EPS_REQ_START;
    /* blocked: nothing (the status line says why) */
}

static inline void eps_step(eps_t *e, int dir)
{
    if (e->block == EPS_BLOCK_GUEST) return;   /* read-only for a guest */
    if (e->sel == EPS_ROW_EPISODE) e->ep = (e->ep + (dir < 0 ? EPS_EPISODES : 1)) % (EPS_EPISODES + 1);
    else if (e->sel == EPS_ROW_EQUIP && e->ep > 0) e->eq = eps_next_eq(e, dir);
}

static inline void eps_event(eps_t *e, const l1_event *ev)
{
    switch (ev->kind) {
    case L1E_UP: e->sel = (e->sel + EPS_ROWS - 1) % EPS_ROWS; break;
    case L1E_DOWN: e->sel = (e->sel + 1) % EPS_ROWS; break;
    case L1E_LEFT: eps_step(e, -1); break;
    case L1E_RIGHT: eps_step(e, 1); break;
    case L1E_OK: eps_press_ok(e); break;
    case L1E_BACK: e->request = EPS_REQ_CLOSE; break;
    case L1E_HOVER:
        if (ev->row >= 0 && ev->row < EPS_ROWS) e->sel = ev->row;
        break;
    case L1E_CLICK:
        if (ev->row >= 0 && ev->row < EPS_ROWS) {
            e->sel = ev->row;
            if (ev->row == EPS_ROW_START) eps_press_ok(e);
            else eps_step(e, 1);   /* a click on a value cycles it forward */
        }
        break;
    default: break;
    }
}

static inline int eps_take_request(eps_t *e)
{
    int r = e->request;
    e->request = EPS_REQ_NONE;
    return r;
}

static inline void eps_equip_text(const eps_t *e, int eq, char *out, size_t size)
{
    static const int ids[EPS_EQ_N] = {L1T_EPS_EQ_NEW, L1T_EPS_EQ_CONT, L1T_EPS_EQ_LOAD, L1T_EPS_EQ_PLUS};
    char t[256];
    l1_expand(l1_text(ids[eq], e->lang), e->lang, t, sizeof t);
    l1_fmt(out, size, t, l1_stock(L1K_NEWPLUS), NULL);
}

static inline void eps_view(const eps_t *e, l1_view *v)
{
    memset(v, 0, sizeof *v);
    int lang = e->lang;
    snprintf(v->title, sizeof v->title, "%s", l1_text(L1T_EPS_ROW_LABEL, lang));
    snprintf(v->subtitle, sizeof v->subtitle, "%s", l1_text(L1T_EPS_SUBTITLE, lang));
    l1_row *r = v->rows;
    char name[200];
    snprintf(r[EPS_ROW_EPISODE].label, sizeof r[0].label, "%s", l1_text(L1T_EPS_EPISODE, lang));
    if (e->ep == 0) snprintf(name, sizeof name, "%s", l1_text(L1T_EPS_OFF, lang));
    else eps_name(name, sizeof name, e->ep);
    if (e->block == EPS_BLOCK_GUEST) snprintf(r[EPS_ROW_EPISODE].value, sizeof r[0].value, "%s", name);
    else snprintf(r[EPS_ROW_EPISODE].value, sizeof r[0].value, "< %s >", name);
    r[EPS_ROW_EPISODE].kind = e->block == EPS_BLOCK_GUEST ? L1V_INFO : L1V_NORMAL;
    r[EPS_ROW_EPISODE].action = 1;
    snprintf(r[EPS_ROW_EQUIP].label, sizeof r[0].label, "%s", l1_text(L1T_EPS_EQUIP, lang));
    if (e->ep == 0) {
        snprintf(r[EPS_ROW_EQUIP].value, sizeof r[0].value, "-");
        r[EPS_ROW_EQUIP].kind = L1V_GREY;
    } else {
        char q[200];
        eps_equip_text(e, e->eq, q, sizeof q);
        if (e->block == EPS_BLOCK_GUEST) snprintf(r[EPS_ROW_EQUIP].value, sizeof r[0].value, "%s", q);
        else snprintf(r[EPS_ROW_EQUIP].value, sizeof r[0].value, "< %s >", q);
        r[EPS_ROW_EQUIP].kind = e->block == EPS_BLOCK_GUEST ? L1V_INFO : L1V_NORMAL;
    }
    r[EPS_ROW_EQUIP].action = 2;
    snprintf(r[EPS_ROW_START].label, sizeof r[0].label, "%s", l1_text(e->ep == 0 ? L1T_DONE : L1T_EPS_START, lang));
    r[EPS_ROW_START].kind = e->ep > 0 && e->block != EPS_BLOCK_NONE ? L1V_GREY : L1V_NORMAL;
    r[EPS_ROW_START].action = 3;
    v->nrows = EPS_ROWS;
    v->sel = e->sel;
    char t[300];
    if (e->block == EPS_BLOCK_GUEST) snprintf(v->status, sizeof v->status, "%s", l1_text(L1T_EPS_GUEST, lang)), v->status_kind = L1S_WARN;
    else if (e->block == EPS_BLOCK_COOP) snprintf(v->status, sizeof v->status, "%s", l1_text(L1T_EPS_NEED_COOP, lang)), v->status_kind = L1S_WARN;
    else if (e->ep == 0) l1_expand(l1_text(L1T_EPS_ST_OFF, lang), lang, v->status, sizeof v->status), v->status_kind = L1S_INFO;
    else {
        static const int st[EPS_EQ_N] = {L1T_EPS_ST_NEW, L1T_EPS_ST_CONT, L1T_EPS_ST_LOAD, L1T_EPS_ST_PLUS};
        l1_expand(l1_text(st[e->eq], lang), lang, t, sizeof t);
        snprintf(v->status, sizeof v->status, "%s", t);
        v->status_kind = L1S_INFO;
    }
    snprintf(v->hint, sizeof v->hint, "%s", l1_text(L1T_EPS_HINT, lang));
    snprintf(v->leg_ok, sizeof v->leg_ok, "%s", l1_text(L1T_LEG_OK, lang));
    snprintf(v->leg_back, sizeof v->leg_back, "%s", l1_text(L1T_LEG_BACK, lang));
    v->pads = e->pads;
}

#endif
